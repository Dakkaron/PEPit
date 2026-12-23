#include "hardware/touchHandler.h"

#include <Arduino.h>
#include <vector>

#include "hardware/prefsHandler.h"
#include "pins.h"
#include "systemconfig.h"
#include "constants.h"
#include "hardware/gfxHandler.hpp"
#include "hardware/powerHandler.h"
#include "hardware/engine3d.hpp"
#include "gfx2d.hpp"
#include "systemStateHandler.h"


static touch_calibration_t calibration_data[4];
static std::vector<touch_calibration_t> raw_data;

static const int32_t kTouchCalibCircleX[4] = {0, 0, 320, 320};
static const int32_t kTouchCalibCircleY[4] = {240, 0, 0, 240};

XPT2046 touch = XPT2046(SPI, TOUCHSCREEN_CS_PIN, TOUCHSCREEN_IRQ_PIN);

static void writeTouchCalibration() {
  prefs.end();
  prefs.begin("system");
  uint8_t* calibBytes = reinterpret_cast<uint8_t*>(&calibration_data);
  prefs.putBytes("touch", calibBytes, 16);
  prefs.end();
  applyGamePrefsNamespace();
}

// Non-static: the [gfx][calibration] parity test extern-declares and drives
// these seams (mirroring recordRotateScreenFrame).
void recordTouchCalibrationFrame(int32_t point, uint16_t textColor) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  gfx2d::gfxRecCircle(rec, gfx2d::GFX2D_LAYER_OVER, kTouchCalibCircleX[point],
                      kTouchCalibCircleY[point], 10, TFT_WHITE);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Bitte den Kreis antippen", 5, 120,
                    textColor, 2, TL_DATUM);
}

void recordTouchCalibrationDoneFrame(uint16_t textColor) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Kalibrierung", 5, 120,
                    textColor, 2, TL_DATUM);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "abgeschlossen", 5, 160,
                    textColor, 2, TL_DATUM);
}

void runTouchCalibration() {
  const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  const bool savedChromeFlag = gfxChromeRecord3D;
  if (recordedFrame) gfxChromeRecord3D = true;
  struct TouchCalibrationGuard {
    bool savedChrome;
    ~TouchCalibrationGuard() { gfxChromeRecord3D = savedChrome; }
  } touchCalibrationGuard{savedChromeFlag};
  const uint16_t textColor = spr.textcolor;

  for (int32_t point=0;point<4;point++) {
    Serial.println(1);
    if (recordedFrame) {
      recordTouchCalibrationFrame(point, textColor);
      doSystemTasks();
      presentRecordedFrame3D();
    } else {
      // Recorder-pool OOM (dead in practice): frame direct on spr via gfx2d.
      gfx2d::Target sprTarget = gfx2d::makeTarget((uint16_t*)spr.getPointer(), 320, 240);
      gfx2d::fillScreen(sprTarget, TFT_BLACK);
      gfx2d::drawCircle(sprTarget, kTouchCalibCircleX[point], kTouchCalibCircleY[point],
                        10, TFT_WHITE);
      gfx2d::gfxDrawString(sprTarget, "Bitte den Kreis antippen", 5, 120,
                           gfx2d::TextStyle{textColor, textColor, 2, TL_DATUM});
      spr.pushSpriteFast(0,0);
    }

    Serial.println(2);
    Serial.println(3);
    while (!touch.pressed()) {
      vTaskDelay(1); // watchdog
    }
    uint8_t count = 0;
    while (touch.pressed() && count<100) {
      count++;
      uint16_t x = touch.RawX();
      uint16_t y = touch.RawY();
      Serial.print("X: ");
      Serial.print(x);
      Serial.print(", Y: ");
      Serial.println(y);
      raw_data.push_back((touch_calibration_t) {
        .rawX = x,
        .rawY = y
      });
    }
    while (touch.pressed()) {
      vTaskDelay(1); // watchdog
    }

    Serial.println(4);
    uint32_t tmpX = 0;
    uint32_t tmpY = 0;

    for (size_t i = 0; i < raw_data.size(); i++) {
      tmpX += raw_data[i].rawX;
      tmpY += raw_data[i].rawY;
    }
    Serial.println(5);
    calibration_data[point].rawX = tmpX / raw_data.size();
    calibration_data[point].rawY = tmpY / raw_data.size();
    raw_data.clear();
    Serial.println(6);
  }
  Serial.println(7);
  writeTouchCalibration();
  if (recordedFrame) {
    recordTouchCalibrationDoneFrame(textColor);
    doSystemTasks();
    presentRecordedFrame3D();
  } else {
    gfx2d::Target sprTarget = gfx2d::makeTarget((uint16_t*)spr.getPointer(), 320, 240);
    gfx2d::fillScreen(sprTarget, TFT_BLACK);
    gfx2d::gfxDrawString(sprTarget, "Kalibrierung", 5, 120,
                         gfx2d::TextStyle{textColor, textColor, 2, TL_DATUM});
    gfx2d::gfxDrawString(sprTarget, "abgeschlossen", 5, 160,
                         gfx2d::TextStyle{textColor, textColor, 2, TL_DATUM});
    spr.pushSprite(0,0);
  }
  Serial.println("## Calibration result");
  Serial.println(calibration_data[0].rawX);
  Serial.println(calibration_data[0].rawY);
  Serial.println(calibration_data[1].rawX);
  Serial.println(calibration_data[1].rawY);
  Serial.println(calibration_data[2].rawX);
  Serial.println(calibration_data[2].rawY);
  Serial.println(calibration_data[3].rawX);
  Serial.println(calibration_data[3].rawY);
  Serial.println(8);
  delay(3000);
  esp_restart();
}

static void readTouchCalibration() {
  prefs.end();
  uint8_t* calibBytes = reinterpret_cast<uint8_t*>(&calibration_data);
  prefs.begin("system");
  if (prefs.isKey("touch")) {
    prefs.getBytes("touch", calibBytes, 16);  
  } else {
    prefs.end();
    prefs.begin("touch");
    if (prefs.isKey("calib")) {
      prefs.getBytes("calib", calibBytes, 16);
      writeTouchCalibration();
      prefs.begin("touch");
      prefs.remove("calib");
      prefs.end();
    } else {
      runTouchCalibration();
    }
  }
  prefs.end();
  Serial.println("## CALIBRATION");
  Serial.println(calibration_data[0].rawX);
  Serial.println(calibration_data[0].rawY);
  Serial.println(calibration_data[1].rawX);
  Serial.println(calibration_data[1].rawY);
  Serial.println(calibration_data[2].rawX);
  Serial.println(calibration_data[2].rawY);
  Serial.println(calibration_data[3].rawX);
  Serial.println(calibration_data[3].rawY);
  applyGamePrefsNamespace();
}

void initTouch() {
  readTouchCalibration();
  SPI.begin(TOUCHSCREEN_SCLK_PIN, TOUCHSCREEN_MISO_PIN, TOUCHSCREEN_MOSI_PIN);
  touch.begin(240, 320);
  touch.setCal(calibration_data[0].rawX, calibration_data[2].rawX, calibration_data[0].rawY, calibration_data[2].rawY, 240, 320);
  touch.setRotation((SCREEN_ROTATION + 2) % 4);
  touch.setZThreshold(systemConfig.touchScreenZThreshold);
}

bool isTouchInZone(int32_t x, int32_t y, int32_t w, int32_t h) {
  //Serial.println("## Touch in zone");
  if (!touch.pressed()) {
    return false;
  }
  int32_t tx = touch.X();
  int32_t ty = touch.Y();
  //int16_t tz = touch.RawZ();
  /*Serial.print("Touch: ");
  Serial.print(x);
  Serial.print("/");
  Serial.print(y);
  Serial.print("/");
  Serial.print(w);
  Serial.print("/");
  Serial.print(h);
  Serial.print(" -> ");
  Serial.print(tx);
  Serial.print("/");
  Serial.print(ty);
  Serial.print("/");
  Serial.println(tz);*/
  return (tx>=x && tx<x+w && ty>=y && ty<y+h);
}
