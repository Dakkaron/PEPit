#include <Arduino.h>
#define CONFIG_SPIRAM_SUPPORT 1

#include "systemconfig.h"
#include "constants.h"

#include <SD_MMC.h>
#include <FS.h>
#include <SPI.h>
#include <SD.h>
#include <OneButton.h>
#include <cstring>
#include "esp_log.h"
#include "esp_err.h"
#include "driver/ledc.h"
#include "esp_pm.h"

#include "hardware/gfxHandler.hpp"
#include "panel.hpp"
#include "gfx2d.hpp"
#include "gfx_backend.h"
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

#ifndef PEPIT_COMPAT
#include <esp_heap_caps.h>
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

static uint16_t* splashFrameBegin() {
  const size_t bytes = (size_t)SCREEN_WIDTH * SCREEN_HEIGHT * sizeof(uint16_t);
  uint16_t* buf = (uint16_t*)splashBmpAlloc(bytes);
  if (buf) std::memset(buf, 0, bytes);  // TFT_BLACK == 0x0000
  return buf;
}

static void splashFrameEnd(uint16_t* buf) {
  gfx2d::gfxBackendOverlayRect(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, buf);
  free(buf);
}

static void splashDrawBmp(gfx2d::Target& t, uint16_t* pixels, int16_t w, int16_t h) {
  if (!pixels) return;
  gfx2d::Sprite s{};
  s.pixels = pixels;
  s.w = w;
  s.h = h;
  s.key = 0x0000;
  s.hasKey = true;
  gfx2d::gfxBlitSprite(t, s, 0, 0, 0x0000, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
}

// Non-static: the [gfx][splash] test extern-declares and drives these seams
// (mirroring recordRotateScreenFrame / recordTouchCalibrationFrame).
void drawSplashGreeting() {
  uint16_t* buf = splashFrameBegin();
  if (!buf) return;
  gfx2d::Target t = gfx2d::makeTarget(buf, SCREEN_WIDTH, SCREEN_HEIGHT);
  gfx2d::TextStyle style{};
  style.color = style.bgColor = TFT_WHITE;
  style.size = 2;
  style.datum = TL_DATUM;
  gfx2d::gfxDrawString(t, "Nicht", 10, 10, style);
  gfx2d::gfxDrawString(t, "blasen!", 10, 25, style);
  splashFrameEnd(buf);
}

// gfxSpriteLoadBmp's calloc would take ~150 KB internal RAM this early in
// boot; nullptr on load failure (legacy tolerates a missing splash.bmp).
uint16_t* loadSplashBmp(int16_t* outW, int16_t* outH) {
  uint16_t* pixels = nullptr;
  if (!gfx2d::gfxLoadBmpPixels("/gfx/splash.bmp", 0, 0x0000, splashBmpAlloc,
                               &pixels, outW, outH)) {
    return nullptr;
  }
  return pixels;
}

void drawSplashBmpFrame(uint16_t* pixels, int16_t w, int16_t h) {
  uint16_t* buf = splashFrameBegin();
  if (!buf) return;
  gfx2d::Target t = gfx2d::makeTarget(buf, SCREEN_WIDTH, SCREEN_HEIGHT);
  splashDrawBmp(t, pixels, w, h);
  splashFrameEnd(buf);
}

// Every present replaces the whole panel, so the BMP is re-blitted here to
// stay on screen through the version delay (legacy parity).
void drawSplashVersionFrame(const String& text, uint16_t textColor,
                            uint16_t* bmpPixels, int16_t bmpW, int16_t bmpH) {
  uint16_t* buf = splashFrameBegin();
  if (!buf) return;
  gfx2d::Target t = gfx2d::makeTarget(buf, SCREEN_WIDTH, SCREEN_HEIGHT);
  splashDrawBmp(t, bmpPixels, bmpW, bmpH);
  gfx2d::TextStyle style{};
  style.color = style.bgColor = textColor;
  style.size = 2;
  style.datum = TR_DATUM;
  gfx2d::gfxDrawString(t, text.c_str(), SCREEN_WIDTH, 2, style);
  splashFrameEnd(buf);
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
  // tx_timeout_ms=1 → bounded ~20ms budget (20 retries × 1ms) when the TX ring is full,
  // not 20×100ms (2s): killing the monitor with the cable plugged keeps isPlugged() true
  // and stalls the game. The small wait rescues burst output; normal output fits the
  // 1024B ring. Monitor connect/reconnect unaffected (writes succeed when ring has space).
  // Deliberate trade: over-budget writes truncate (Transport::write ignores the short
  // count) — the firmware never stalls on a slow host; scripts/filemanager.py tolerates
  // truncated responses via read timeouts + retries (block resend on missing ACK,
  // length-checked catl reads).
  Serial.setTxTimeoutMs(1);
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
  xTaskCreatePinnedToCore(bootResetReasonLogger, "bootreason", 4096, nullptr, 1, nullptr, 0);

  pinMode(PWR_EN_PIN, OUTPUT);
  digitalWrite(PWR_EN_PIN, HIGH);

  getSystemUpdateAvailableStatus(); // Trigger connecting to Wifi
  panelInit();
  panelFillScreen(TFT_BLACK);

  initGfxHandler();
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  gfxContext.setTextSize(2);
  if (!isSkipSplashScreen()) {
    drawSplashGreeting();
  }
  String errorMessage;
  initPressureSensor(&errorMessage);
  buttonPwr.attachClick(power_off);
  buttonPwr.attachLongPressStop(power_off);
  buttonUsr.attachLongPressStop(runTouchCalibration);
  initTouch();

  checkFailWithMessage(errorMessage);

  randomSeed(analogRead(0));
  
  initSD(&errorMessage);
  checkFailWithMessage(errorMessage);
  
  uint16_t* bmpPixels = nullptr;
  int16_t bmpW = 0, bmpH = 0;
  if (!isSkipSplashScreen()) {
    bmpPixels = loadSplashBmp(&bmpW, &bmpH);
    if (bmpPixels) {
      drawSplashBmpFrame(bmpPixels, bmpW, bmpH);
    }
  }
  checkForPrefsReset();
  initSystemConfig(&errorMessage);
  checkFailWithMessage(errorMessage);
  configTime(systemConfig.timezoneOffset, 0, "pool.ntp.org", "time.nist.gov");

  if (!isSkipSplashScreen()) {
    // Black-on-black == the legacy invisible version text (pre-existing
    // bug); migrated as-is for parity.
    drawSplashVersionFrame("Version " + String(VERSION), TFT_BLACK, bmpPixels, bmpW, bmpH);
    if (bmpPixels) {
      free(bmpPixels);
    }
    Serial.println(F("done"));
    delay(1000);
  }
  
  Serial.print("PEPit Version '");
  Serial.print(VERSION);
  Serial.println("' initialized");

  panelFillScreen(TFT_BLACK);
  checkForAndRunUpdateFromSD(&errorMessage, false);
  checkFailWithMessage(errorMessage);

  Serial.print("Joystick present: ");
  Serial.println(isJoystickPresent());

  Serial.println("Connecting to trampoline...");
  connectToTrampoline(false);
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
