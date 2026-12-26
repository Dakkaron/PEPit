#include "powerHandler.h"
#include "gfxHandler.hpp"
#include "panel.hpp"
#include "serialHandler.h"
#include "systemStateHandler.h"
#include "pressuresensor.h"
#include <SD_MMC.h>
#include "driver/rtc_io.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "gfx2d.hpp"
#include "engine3d.hpp"
#ifndef PEPIT_COMPAT
#include "soc/rtc_cntl_reg.h"
#include "soc/rtc_io_reg.h"
#endif

#define REGISTER_BUTTON_LISTENERS_AFTER_NUMBER_OF_CHECKS 50

OneButton buttonPwr = OneButton(BUTTON2_PIN, false, false);
OneButton buttonUsr = OneButton(BUTTON1_PIN, false, false);

static RTC_DATA_ATTR bool skipSplashScreen;

static void configurePowerButtonWakeup();

static SemaphoreHandle_t poweroffMutex = xSemaphoreCreateMutex();
static SemaphoreHandle_t resetMutex = xSemaphoreCreateMutex();

static adc_oneshot_unit_handle_t adc1Handle;
static adc_cali_handle_t adcCalibration;

// Battery polling lives in a core 0 task: the ADC conversion busy-waits for
// its result, and drawSystemStats only needs fresh millivolts a few times a
// second, not once per rendered frame on the core that rasterizes the game.
static TaskHandle_t batteryMonitorTaskHandle = nullptr;
static volatile uint32_t cachedBatteryMillivolts = 0; // 0 = not yet seeded

// At power-on the first ADC conversions on this divider can read ~0, and an
// average seeded with 0 at a 500ms cadence would take tens of seconds to
// reach the true voltage - long past the low-battery shutdown timeout. Only
// the first plausible reading may seed the average.
#define BATTERY_MIN_PLAUSIBLE_MILLIVOLTS 1000

static void batteryMonitorTask(void*) {
  float averaged = 0;
  bool seeded = false;
  for (;;) {
    uint32_t millivolts = readBatteryVoltage();
    if (!seeded) {
      if (millivolts < BATTERY_MIN_PLAUSIBLE_MILLIVOLTS) {
        vTaskDelay(100);
        continue;
      }
      averaged = (float)millivolts;
      seeded = true;
    } else {
      averaged = 0.95f*averaged + 0.05f*millivolts;
    }
    cachedBatteryMillivolts = (uint32_t)averaged;
    vTaskDelay(500); // CONFIG_FREERTOS_HZ=1000: 500 ticks = 500 ms
  }
}

static void initializeBatteryAdc() {
    adc_oneshot_unit_init_cfg_t unitConfig{};
    unitConfig.unit_id = ADC_UNIT_1;
    unitConfig.ulp_mode = ADC_ULP_MODE_DISABLE;
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unitConfig, &adc1Handle));

    adc_oneshot_chan_cfg_t channelConfig{};
    channelConfig.atten = ADC_ATTEN_DB_12;
    channelConfig.bitwidth = ADC_BITWIDTH_12;
    ESP_ERROR_CHECK(adc_oneshot_config_channel(
        adc1Handle, ADC_CHANNEL_4, &channelConfig));

    adc_cali_curve_fitting_config_t calibrationConfig{};
    calibrationConfig.unit_id = ADC_UNIT_1;
    calibrationConfig.chan = ADC_CHANNEL_4;
    calibrationConfig.atten = ADC_ATTEN_DB_12;
    calibrationConfig.bitwidth = ADC_BITWIDTH_12;
    ESP_ERROR_CHECK(adc_cali_create_scheme_curve_fitting(
        &calibrationConfig, &adcCalibration));
}

void initializePowerHandler() {
    initializeBatteryAdc();
    if (xTaskCreatePinnedToCore(batteryMonitorTask, "battmon", 4096, nullptr, 1,
                                &batteryMonitorTaskHandle, 0) != pdPASS) {
        batteryMonitorTaskHandle = nullptr; // out of memory: fall back to inline reads
    }
}

/**
 * Returns the battery voltage in millivolts
 */
uint32_t readBatteryVoltage() {
    int raw = 0;
    ESP_ERROR_CHECK(adc_oneshot_read(adc1Handle, ADC_CHANNEL_4, &raw));

    int millivolts = 0;
    ESP_ERROR_CHECK(adc_cali_raw_to_voltage(adcCalibration, raw, &millivolts));
    return static_cast<uint32_t>(millivolts) * 2 + 100;
}

/**
 * Returns the voltage in mV
 */
uint32_t readBatteryVoltageAveraged() {
    // Before the monitor task has a plausible sample, fall back to the old
    // inline averaging rather than reporting the unseeded 0 (which used to
    // trip the low-battery shutdown at boot).
    if (batteryMonitorTaskHandle && cachedBatteryMillivolts) return cachedBatteryMillivolts;
    static float averagedVoltage = readBatteryVoltage();
    averagedVoltage = 0.95*averagedVoltage + 0.05*readBatteryVoltage();
    return (uint32_t)averagedVoltage;
}

bool isSkipSplashScreen() {
    esp_reset_reason_t reason = esp_reset_reason();
    Serial.printf("[power] reset reason=%d\n", reason);
    return skipSplashScreen || reason == ESP_RST_SW || reason == ESP_RST_USB;
}

// An esptool/1200-baud flashing session leaves the USB Serial/JTAG controller
// in a state that breaks the next deep-sleep wake: the chip sleeps but never
// wakes until a physical reset/power cycle. Deinit the console right before
// sleeping so deep sleep starts with the USB peripheral fully powered down.
static void endUsbConsoleBeforeSleep() {
    Serial.flush();
    Serial.end();
}

// Diagnostic: dump the RTC wake-related state right before deep sleep so the
// bad (post-esptool) and good (post-POR) states can be diffed register by
// register. Device-only; the host build (PEPIT_COMPAT) stubs it out.
static void dumpRtcWakeState() {
#ifndef PEPIT_COMPAT
    Serial.println("[rtc-dump] === RTC wake state (pre-deep-sleep) ===");
    Serial.printf("[rtc-dump] reset reason=%d gpio21 level=%d\n",
                  (int)esp_reset_reason(), (int)rtc_gpio_get_level(GPIO_NUM_21));
    Serial.printf("[rtc-dump] DIG_ISO=0x%08lx DIG_PAD_HOLD=0x%08lx\n",
                  (unsigned long)REG_READ(RTC_CNTL_DIG_ISO_REG),
                  (unsigned long)REG_READ(RTC_CNTL_DIG_PAD_HOLD_REG));
    Serial.printf("[rtc-dump] EXT_WAKEUP_CONF=0x%08lx EXT_WAKEUP1=0x%08lx EXT_WAKEUP1_STATUS=0x%08lx\n",
                  (unsigned long)REG_READ(RTC_CNTL_EXT_WAKEUP_CONF_REG),
                  (unsigned long)REG_READ(RTC_CNTL_EXT_WAKEUP1_REG),
                  (unsigned long)REG_READ(RTC_CNTL_EXT_WAKEUP1_STATUS_REG));
    Serial.printf("[rtc-dump] IO_EXT_WAKEUP0=0x%08lx\n",
                  (unsigned long)REG_READ(RTC_IO_EXT_WAKEUP0_REG));
    Serial.printf("[rtc-dump] SLP_TIMER0=0x%08lx SLP_TIMER1=0x%08lx\n",
                  (unsigned long)REG_READ(RTC_CNTL_SLP_TIMER0_REG),
                  (unsigned long)REG_READ(RTC_CNTL_SLP_TIMER1_REG));
    Serial.printf("[rtc-dump] STATE0=0x%08lx OPTION1=0x%08lx SLOW_CLK_CONF=0x%08lx\n",
                  (unsigned long)REG_READ(RTC_CNTL_STATE0_REG),
                  (unsigned long)REG_READ(RTC_CNTL_OPTION1_REG),
                  (unsigned long)REG_READ(RTC_CNTL_SLOW_CLK_CONF_REG));
    Serial.println("[rtc-dump] === end ===");
#else
    (void)0;
#endif
}

void deepSleepReset() {
    if (!xSemaphoreTake(resetMutex, 0)) {
        return;
    }
    Serial.println("[power] deepSleepReset() start");
    skipSplashScreen = true;
    panelSleepIn();
    powerDownPressureSensor(true);
    digitalWrite(M5STACK_JOYSTICK2_POWER_PIN, LOW);
    SD_MMC.end();

    delay(50);

    Serial.printf("[power] rtc level before sleep=%d\n", rtc_gpio_get_level(GPIO_NUM_21));
    configurePowerButtonWakeup();

    delay(100);
    for (uint8_t i = 0; i < 10; ++i) {
        int level = rtc_gpio_get_level(GPIO_NUM_21);
        Serial.printf("[power] settle sample %u level=%d\n", i + 1, level);
        if (level == 0) {
            break;
        }
        delay(10);
    }

    esp_sleep_enable_timer_wakeup(1000); // Set wakeup timer as wakeup source
    Serial.println("[power] entering deep sleep");
    dumpRtcWakeState();
    endUsbConsoleBeforeSleep();
    esp_deep_sleep_start();
}

static void configurePowerButtonWakeup() {
    rtc_gpio_init(GPIO_NUM_21);
    rtc_gpio_set_direction(GPIO_NUM_21, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_dis(GPIO_NUM_21);
    rtc_gpio_pulldown_dis(GPIO_NUM_21);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_enable_ext0_wakeup(GPIO_NUM_21, 1);
}

static bool waitForPowerButtonRelease() {
    Serial.println("[power] waiting for power button release");
    uint32_t startMs = millis();
    uint8_t lowCount = 0;

    while (millis() - startMs < 1500) {
        int level = rtc_gpio_get_level(GPIO_NUM_21);
        if (level == 0) {
            lowCount++;
            if (lowCount >= 3) {
                Serial.printf("[power] button released after %lu ms\n", millis() - startMs);
                return true;
            }
        } else {
            lowCount = 0;
        }
        delay(10);
    }

    Serial.println("[power] button release timeout; proceeding with sleep");
    return false;
}

// One charging-display frame: clear to black, system chrome, strip present.
// gfxRecBG resets the record list, so each frame is a clean slate — the
// recorder-only replacement for fillSprite(BLACK) + doSystemTasks() +
// pushSpriteFast().
void presentChargingFrame() {
    gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    doSystemTasks();
    presentRecordedFrame3D();
}

void power_off() {
    if (!xSemaphoreTake(poweroffMutex, 0)) {
        return;
    }
    Serial.println("[power] power_off() start");
    boolean buttonListenerRegistered = false;
    buttonPwr.attachClick(nullptr);
    buttonPwr.attachLongPressStop(nullptr);
    buttonUsr.attachClick(nullptr);
    buttonUsr.attachLongPressStop(nullptr);

    // This context owns the whole frame until deep sleep: it attaches the
    // recorder (dormant in production outside Lua games) so drawSystemStats
    // records instead of drawing directly.
    gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
    gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    presentRecordedFrame3D();
    int32_t numberOfChecksForButtonStable = 0;

    while (readBatteryVoltage()>4200) { // Charging display
        presentChargingFrame();
        handleSerial();
        vTaskDelay(1); // watchdog
        if (!buttonListenerRegistered) {
            if (rtc_gpio_get_level(GPIO_NUM_21)) {
                numberOfChecksForButtonStable = 0;
            } else {
                numberOfChecksForButtonStable++;
            }
            if (numberOfChecksForButtonStable > REGISTER_BUTTON_LISTENERS_AFTER_NUMBER_OF_CHECKS) {
                buttonListenerRegistered = true;
                buttonPwr.attachClick(deepSleepReset);
                buttonPwr.attachLongPressStop(deepSleepReset);
            }
        }
    }
    delay(50);

    Serial.println("Deep sleep starting");
    panelSleepIn();
    powerDownPressureSensor(true);
    digitalWrite(M5STACK_JOYSTICK2_POWER_PIN, LOW);
    SD_MMC.end();
    delay(100);

    gpio_deep_sleep_hold_dis();
    gpio_hold_dis(GPIO_NUM_14);
    rtc_gpio_hold_dis(GPIO_NUM_21);

    configurePowerButtonWakeup();
    waitForPowerButtonRelease();
    delay(100);
    gpio_hold_en(GPIO_NUM_14);
    gpio_deep_sleep_hold_en();
    Serial.println("[power] about to enter deep sleep");
    dumpRtcWakeState();
    endUsbConsoleBeforeSleep();
    esp_deep_sleep_start();
}