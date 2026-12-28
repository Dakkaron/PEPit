#include <Arduino.h>
#define CONFIG_SPIRAM_SUPPORT 1

#include "systemconfig.h"
#include "constants.h"

#include <SD_MMC.h>
#include <FS.h>
#include <SPI.h>
#include <SD.h>
#include <OneButton.h>
#include "esp_log.h"
#include "esp_err.h"
#include "driver/ledc.h"
#include "esp_pm.h"

#include "hardware/gfxHandler.hpp"
#include "hardware/engine3d.hpp"
#include "hardware/pieProbe.hpp"
#include "hardware/panel.hpp"
#include "gfx2d.hpp"
#include "hardware/pressuresensor.h"
#include "hardware/touchHandler.h"
#include "hardware/wifiHandler.h"
#include "hardware/sdHandler.h"
#include "games/games.h"
#include "hardware/serialHandler.h"
#ifndef PEPIT_COMPAT
#include "hardware/devServer.h"
#endif
#include "hardware/powerHandler.h"
#include "physioProtocolHandler.h"
#include "updateHandler.h"
#include "hardware/bluetoothHandler.h"
#include "systemStateHandler.h"
#include "hardware/joystickHandler.h"
#include "hardware/prefsHandler.h"

// [heap-dump] boot-stage heap diagnostics for the 55.03.312-1 internal-RAM OOM
// (BLE_INIT Malloc failed / sdmmc DMA NO_MEM). Remove after root-causing.
#ifndef PEPIT_COMPAT
#include <esp_heap_caps.h>
static void heapDumpBoot(const char* stage) {
  Serial.printf("[heap-dump] %s: int_free=%u int_largest=%u psram_free=%u\n",
                stage,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
#else
static inline void heapDumpBoot(const char* stage) { (void)stage; }
#endif

#define LEDC_TIMER              LEDC_TIMER_0
#define LEDC_MODE               LEDC_LOW_SPEED_MODE
#define LEDC_OUTPUT_IO          BK_LIGHT_PIN // Define the output GPIO
#define LEDC_CHANNEL            LEDC_CHANNEL_0
#define LEDC_DUTY_RES           LEDC_TIMER_13_BIT // Set duty resolution to 13 bits
#define LEDC_DUTY               (4096) // Set duty to 50%. (2 ** 13) * 50% = 4096
#if CONFIG_PM_ENABLE
#define LEDC_CLK_SRC            LEDC_USE_RC_FAST_CLK // choose a clock source that can maintain during light sleep
#define LEDC_FREQUENCY          (400) // Frequency in Hertz. Set frequency at 400 Hz
#else
#define LEDC_CLK_SRC            LEDC_AUTO_CLK
#define LEDC_FREQUENCY          (4000) // Frequency in Hertz. Set frequency at 4 kHz
#endif

static void example_ledc_init(void) {
    // Prepare and then apply the LEDC PWM timer configuration
    ledc_timer_config_t ledc_timer = {
        .speed_mode       = LEDC_MODE,
        .duty_resolution  = LEDC_DUTY_RES,
        .timer_num        = LEDC_TIMER,
        .freq_hz          = LEDC_FREQUENCY,  // Set output frequency at 4 kHz
        .clk_cfg          = LEDC_CLK_SRC,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&ledc_timer));

    // Prepare and then apply the LEDC PWM channel configuration
    ledc_channel_config_t ledc_channel = {
        .gpio_num       = LEDC_OUTPUT_IO,
        .speed_mode     = LEDC_MODE,
        .channel        = LEDC_CHANNEL,
        .timer_sel      = LEDC_TIMER,
        .duty           = 0, // Set duty to 0%
        .hpoint         = 0,
#if CONFIG_PM_ENABLE
        .sleep_mode     = LEDC_SLEEP_MODE_KEEP_ALIVE,
#endif
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ledc_channel));
}

/*
 * value: 0-8191
 */
void setBrightness(uint32_t value) {
  ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_CHANNEL, value));
  // Update duty to apply the new value
  ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_CHANNEL));
  //analogWrite(BK_LIGHT_PIN, value);
  /*if (value == 255) {
    digitalWrite(BK_LIGHT_PIN, 1);
  } else {
    analogWrite(BK_LIGHT_PIN, _max(value, 10));
  }*/
}

static void* splashBmpAlloc(size_t size) {
  return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}

// Non-static: the [gfx][splash] test extern-declares and drives these seams
// (mirroring recordRotateScreenFrame / recordTouchCalibrationFrame).
void recordSplashGreetingFrame() {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Nicht", 10, 10, TFT_WHITE, 2, TL_DATUM);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "blasen!", 10, 25, TFT_WHITE, 2, TL_DATUM);
}

// PSRAM-backed pixels in a NON-owning gfx2d slot: gfxSpriteLoadBmp's calloc
// would take ~150 KB internal RAM this early in boot. Returns the slot, or -1
// on no free slot / load failure (legacy tolerates a missing splash.bmp).
int loadSplashBmpSprite(const char* path) {
  uint16_t* pixels = nullptr;
  int16_t w = 0, h = 0;
  const int16_t slot = gfx2d::gfxSpriteFindFree();
  if (slot < 0) return -1;
  if (!gfx2d::gfxLoadBmpPixels(path, 0, 0x0000, splashBmpAlloc, &pixels, &w, &h)) {
    return -1;
  }
  gfx2d::Sprite& s = gfx2d::gfxSpriteAt(slot);
  s.pixels = pixels;
  s.w = w;
  s.h = h;
  s.key = 0x0000;
  s.hasKey = true;
  return slot;
}

void recordSplashBmpFrame(int slot) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, slot, 0, 0, 0x0000, 1.0f, 0, 0, -1, -1,
                    GFX2D_TRANSP_MASK);
}

void recordSplashVersionFrame(const String& text, uint16_t textColor, int bmpSlot) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  if (bmpSlot >= 0) {
    gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, bmpSlot, 0, 0, 0x0000, 1.0f, 0, 0, -1, -1,
                      GFX2D_TRANSP_MASK);
  }
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, text.c_str(), 320, 2, textColor, 2, TR_DATUM);
}

void recordSplashClearFrame() {
  gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
}

// The USB CDC port enumerates too slowly for early-boot serial output to reach
// the monitor, and setup() blocks in profile/game selection so loop() is not
// reached for a while. Log the reset reason from an independent task ~10 s after
// boot instead of from loop().
static void bootResetReasonLogger(void*) {
  vTaskDelay(10000); // 10 s @ CONFIG_FREERTOS_HZ=1000
  Serial.printf("[power] boot+10s reset reason=%d\n", (int)esp_reset_reason());
  vTaskDelete(NULL);
}

void setup() {
  esp_log_level_set("wifi", ESP_LOG_WARN);
  pinMode(PWR_ON_PIN, OUTPUT);
  digitalWrite(PWR_ON_PIN, HIGH);
  pinMode(BK_LIGHT_PIN, OUTPUT);
  digitalWrite(BK_LIGHT_PIN, LOW);
  example_ledc_init();
  setBrightness(0);

  initializePowerHandler();

  pinMode(M5STACK_JOYSTICK2_POWER_PIN, OUTPUT); // Activate joystick power
  digitalWrite(M5STACK_JOYSTICK2_POWER_PIN, HIGH);

  gpio_deep_sleep_hold_dis();
  gpio_hold_dis(GPIO_NUM_14);
  gpio_deep_sleep_hold_en();
  gpio_hold_en(GPIO_NUM_14); // Make sure PWR_ON_PIN stays active even in deep sleep

  esp_log_level_set("gpio", ESP_LOG_ERROR);

  Serial.print("PEPit Version '");
  Serial.print(VERSION);
  Serial.println("'");
  Serial.print("Initializing peripherals....");

  Serial.setRxBufferSize(10240);
  Serial.setTxBufferSize(1024);
  Serial.begin(115200);
  // tx_timeout_ms=0 → write() drops instantly when the TX ring is full instead of
  // retrying 20×100ms (2s): killing the monitor with the cable still plugged keeps
  // isPlugged() true and stalls the game loop. Normal output fits the 1024B ring;
  // only extreme bursts drop. Monitor connect/reconnect unaffected (writes succeed
  // whenever the ring has space).
  Serial.setTxTimeoutMs(0);
  esp_reset_reason_t resetReason = esp_reset_reason();
  // A pio/esptool flash resets the chip over USB and leaves the ESP32-S3's
  // RTC deep-sleep wake broken (only a power cycle cleared it before). One
  // software reset clears it; esp_restart() returns as ESP_RST_SW (not matched
  // here), so there is no reboot loop. RTC time is stale right after a flash
  // anyway and NTP re-syncs later in setup().
  if (resetReason == ESP_RST_USB) {
    Serial.println("[power] USB-flash reset: one esp_restart to clear deep-sleep state");
    esp_restart();
  }
  heapDumpBoot("boot-start");
  xTaskCreatePinnedToCore(bootResetReasonLogger, "bootreason", 4096, nullptr, 1, nullptr, 0);

#if W3D_PIE_PROBE && defined(ESP32)
  pieProbeRunStaged([](const char* s) { Serial.println(s); });
#endif

  pinMode(PWR_EN_PIN, OUTPUT);
  digitalWrite(PWR_EN_PIN, HIGH);

  getSystemUpdateAvailableStatus(); // Trigger connecting to Wifi
  heapDumpBoot("after-wifi-trigger");
  panelInit();
  panelFillScreen(TFT_BLACK);

  initGfxHandler();
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  heapDumpBoot("after-gfx-recorder");
  forkText.setTextSize(2);
  if (!isSkipSplashScreen()) {
    recordSplashGreetingFrame();
    presentRecordedFrame3D();
  }
  heapDumpBoot("after-splash");
  String errorMessage;
  initPressureSensor(&errorMessage);
  buttonPwr.attachClick(power_off);
  buttonPwr.attachLongPressStop(power_off);
  buttonUsr.attachLongPressStop(runTouchCalibration);
  initTouch();

  checkFailWithMessage(errorMessage);

  randomSeed(analogRead(0));
  
  heapDumpBoot("pre-sd");
  initSD(&errorMessage);
  heapDumpBoot("post-sd");
  checkFailWithMessage(errorMessage);
  
  panelFillScreen(TFT_BLACK);
  int bmpSlot = -1;
  uint16_t* bmpPixels = nullptr;
  if (!isSkipSplashScreen()) {
    bmpSlot = loadSplashBmpSprite("/gfx/splash.bmp");
    if (bmpSlot >= 0) {
      // The sprite stays alive through the version frame: every present
      // overwrites the whole panel, so frame 3 must re-blit the BMP to keep
      // it on screen (strict parity — legacy never cleared it before the
      // final black).
      bmpPixels = gfx2d::gfxSpriteAt(bmpSlot).pixels;
      recordSplashBmpFrame(bmpSlot);
      presentRecordedFrame3D();
    }
  }
  checkForPrefsReset();
  initSystemConfig(&errorMessage);
  checkFailWithMessage(errorMessage);
  configTime(systemConfig.timezoneOffset, 0, "pool.ntp.org", "time.nist.gov");

  if (!isSkipSplashScreen()) {
    // Legacy quirk restores, kept on the live text state: the recorded frame
    // hardcodes TR_DATUM/black, so the pair only has to stay neutral.
    const uint8_t defaultTextDatum = forkText.getTextDatum();
    const uint16_t defaultTextColor = forkText.textcolor;
    forkText.setTextColor(TFT_BLACK);
    forkText.setTextDatum(TR_DATUM);
    // Black-on-black == the legacy invisible version text (pre-existing
    // bug); migrated as-is for parity.
    recordSplashVersionFrame("Version " + String(VERSION), TFT_BLACK, bmpSlot);
    presentRecordedFrame3D();
    if (bmpSlot >= 0) {
      gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(bmpSlot));  // owned == false: clears the record only
      free(bmpPixels);
    }
    forkText.setTextDatum(defaultTextDatum);
    forkText.setTextColor(defaultTextColor);
    Serial.println(F("done"));
    delay(1000);
  }
  
  Serial.print("PEPit Version '");
  Serial.print(VERSION);
  Serial.println("' initialized");

  recordSplashClearFrame();
  presentRecordedFrame3D();
  panelFillScreen(TFT_BLACK);
  checkForAndRunUpdateFromSD(&errorMessage, false);
  checkFailWithMessage(errorMessage);

  Serial.print("Joystick present: ");
  Serial.println(isJoystickPresent());

  Serial.println("Connecting to trampoline...");
  heapDumpBoot("pre-ble");
  connectToTrampoline(false);
  heapDumpBoot("post-ble");
  Serial.println("MARKER DONE");
  setSystemState(STATE_PROFILE_SELECTION);
  #ifdef INIT_MODE
    while (true) {
      handleInitMode();
    }
  #endif
  
  String timeErrorString;
  if (!isNtpTimePossible() && !isTimeAvailable()) {
    Serial.println("No Wifi config available, skipping NTP and directly asking for the time and date");
    uint8_t timeStringBytes[20];
    prefs.end();
    prefs.begin("system");
    prefs.getBytes("lastDateTime", timeStringBytes, 20);
    prefs.end();
    Serial.print("Loaded last Date Time: ");
    Serial.println((const char*)timeStringBytes);
    if (timeStringBytes[0] != '\0') {
      setTimeFromString((const char*)timeStringBytes);
    }
    displayDateTimeSelection();
  }

  uint32_t requiredTaskTypes = runProfileSelection();
  if ((requiredTaskTypes & REQUIRED_TASK_TYPE_TRAMPOLINE) == 0) {
    Serial.print("Disabling Bluetooth...");
    disableBluetooth();
    Serial.println("done");
  }
  setSystemState(STATE_GAME_SELECTION);
  if (!systemConfig.manometerMode) {
    runGameSelection(requiredTaskTypes, true);
  }
  setSystemState(STATE_GAME_RUNNING);
  displayPhysioRotateScreen();
}

void loop() {
  handleSerial();
#ifndef PEPIT_COMPAT
  handleDevServer();
#endif
  handlePhysioTask();
  /*Serial.print("Free heap: ");
  Serial.println(ESP.getFreeHeap());*/
}
