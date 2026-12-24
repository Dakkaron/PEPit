/*
 * PEPitCompat — drawSystemStats host-runnability + recorded-frame parity
 * (strip-streaming Phase 4d keystone, Step 5b always-on)
 *
 * drawSystemStats is the shared chrome bar (battery/wifi icons + voltage/clock/FPS
 * text) that doSystemTasks() calls in nearly every loop. With the fork path
 * gone (Step 5b), the recorded path is the only path; the parity tests gate
 * the recorded pipeline itself: the recorded ops replayed full-frame must
 * match what the strip present writes to the panel buffer (band fill, layer
 * compositing, keyed blits). The FPS counter (lastMs static) drifts between
 * calls, so its text region is masked; the millis-derived blink/page bits are
 * retry-windowed (the two back-to-back calls must observe the same state).
 */

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "Arduino.h"
#include "SD_MMC.h"
#include "gfx2d.hpp"
#include "gfxHandler.hpp"
#include "engine3d.hpp"
#include "hardware/MyFont.h"
#include "hardware/powerHandler.h"
#include "systemStateHandler.h"
#include "physioProtocolHandler.h"
#include "systemconfig.h"
#include "test_helpers.h"

namespace {

constexpr int kStatsW = 320;
constexpr int kStatsH = 240;

// Minimal 24-bit BMP (BITMAPINFOHEADER, BI_RGB, bottom-up, rows padded to 4
// bytes) — the same format as the dragon gfx fixtures the fork's loadBmp
// parses. Black background + red center block: the black exercises the 0x0000
// key-drop at blit time (like the real icons), the red must survive.
std::string makeIconBmp(int w, int h) {
  auto put16 = [](std::string& s, uint16_t v) {
    s.push_back((char)(v & 0xFF));
    s.push_back((char)((v >> 8) & 0xFF));
  };
  auto put32 = [](std::string& s, uint32_t v) {
    s.push_back((char)(v & 0xFF));
    s.push_back((char)((v >> 8) & 0xFF));
    s.push_back((char)((v >> 16) & 0xFF));
    s.push_back((char)((v >> 24) & 0xFF));
  };
  const int rowBytes = (w * 3 + 3) & ~3;
  const int imgBytes = rowBytes * h;
  std::string s;
  s.push_back('B');
  s.push_back('M');
  put32(s, 14 + 40 + imgBytes);  // file size
  put16(s, 0);
  put16(s, 0);                   // reserved
  put32(s, 14 + 40);             // pixel-data offset
  put32(s, 40);                  // info header size
  put32(s, (uint32_t)w);
  put32(s, (uint32_t)h);
  put16(s, 1);                   // planes
  put16(s, 24);                  // bpp
  put32(s, 0);                   // compression (BI_RGB)
  put32(s, (uint32_t)imgBytes);
  put32(s, 2835);
  put32(s, 2835);                // ppm
  put32(s, 0);
  put32(s, 0);                   // palette
  for (int y = h - 1; y >= 0; y--) {  // bottom-up
    for (int x = 0; x < w; x++) {
      const bool red = (x >= w / 4 && x < w - w / 4 && y >= h / 4 && y < h - h / 4);
      s.push_back(red ? (char)0 : (char)0);     // B
      s.push_back(red ? (char)0 : (char)0);     // G
      s.push_back(red ? (char)255 : (char)0);  // R
    }
    for (int p = w * 3; p < rowBytes; p++) s.push_back((char)0);
  }
  return s;
}

// drawSystemStats hard-draws on the global `spr`; create it the way
// initGfxHandler does (16bpp double buffer + the free font gfx2d shares).
struct SprGuard {
  SprGuard() {
    spr.setColorDepth(16);
    spr.createSprite(320, 240, 2);
    spr.frameBuffer(1);
    spr.fillSprite(TFT_BLACK);
    spr.setFreeFont(&Font5x7Fixed);
    spr.setTextColor(TFT_WHITE);
    spr.setTextSize(1);
  }
  ~SprGuard() { spr.deleteSprite(); }
};

void seedStatsFixtures(const std::filesystem::path& root) {
  const std::string icon = makeIconBmp(16, 16);
  for (const char* p : {"gfx/battery_low.bmp", "gfx/battery_half.bmp",
                        "gfx/battery_full.bmp", "gfx/battery_charging.bmp",
                        "gfx/wifi.bmp", "gfx/nowifi.bmp"}) {
    pepit_test::writeSdFile(root, p, icon);
  }
}

}  // namespace

TEST_CASE("drawSystemStats runs on host and blits the page-independent battery icon",
          "[gfx][systemstats]") {
  auto root = pepit_test::makeSdRoot("system_stats");
  seedStatsFixtures(root);
  SprGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  // Host ADC shim => readBatteryVoltageAveraged ~4100 mV => icon index 2 ("full",
  // < 4250), above warning/shutdown so no power_off. Small-or-large millis only
  // changes the page/blink/FPS (not asserted); the icon at (0,0) is always drawn.
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  drawSystemStats();  // must not crash on host

  std::vector<uint16_t> cap((size_t)kStatsW * kStatsH, 0);
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  REQUIRE(rec.cmdCount > 0);
  gfx2d::Target t = gfx2d::makeTarget(cap.data(), (int16_t)kStatsW, (int16_t)kStatsH);
  gfx2d::gfxReplay(rec, t, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

  int nonBlack = 0;
  for (int y = 0; y < 16; y++)
    for (int x = 0; x < 16; x++)
      if (cap[(size_t)y * kStatsW + x] != 0) nonBlack++;
  // Red center block (8x8) survives the 0x0000 key-drop; black background is
  // dropped. Conservative floor guards against edge/mask surprises.
  REQUIRE(nonBlack > 30);

  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("drawSystemStats recorded frame: full-frame replay == strip present",
          "[gfx][systemstats]") {
  auto root = pepit_test::makeSdRoot("system_stats_parity");
  seedStatsFixtures(root);
  SprGuard g;
  // gfx2d text uses the firmware font objects; same one the fork sprite carried.
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;  // pages are battery/clock; the IP page would
                                   // collide with the masked FPS region
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Pass A: the recorded chrome ops replayed full-frame (single pass, no
    // band clipping) — the reference for the strip present.
    gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
    const uint32_t m0 = millis();
    drawSystemStats();
    std::vector<uint16_t> ref((size_t)kStatsW * kStatsH, 0);
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    REQUIRE(rec.cmdCount > 0);
    REQUIRE(rec.dropped == 0);
    gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kStatsW, (int16_t)kStatsH);
    gfx2d::gfxReplay(rec, tA, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

    // Pass B: the same frame strip-presented (band fill + replay per 16-px
    // band) into the panel buffer.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kStatsW * kStatsH * sizeof(uint16_t));
    gfx2d::gfxRecorderReset(rec);
    drawSystemStats();
    presentRecordedFrame3D();
    const uint32_t m1 = millis();

    // The blink/page branches read millis() directly; if a 512/1024/4096 ms
    // boundary fell between the two calls the frames legitimately differ —
    // retry instead of flaking.
    if (((m0 >> 9) & 1) != ((m1 >> 9) & 1) || ((m0 >> 10) & 1) != ((m1 >> 10) & 1) ||
        ((m0 >> 12) & 1) != ((m1 >> 12) & 1)) {
      continue;
    }

    // Sentinel: the strip present overwrote every panel pixel (the band fills
    // cover the frame even where no op lands).
    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kStatsW * kStatsH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("attempt " << attempt << ": sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    int diffs = 0;
    int firstX = -1, firstY = -1;
    for (int y = 0; y < kStatsH; y++) {
      for (int x = 0; x < kStatsW; x++) {
        if (x >= 60 && x <= 135 && y >= 9 && y <= 20) continue;  // FPS text region
        if (ref[(size_t)y * kStatsW + x] != sdl_tft_buffer[(size_t)y * kStatsW + x]) {
          diffs++;
          if (firstX < 0) {
            firstX = x;
            firstY = y;
          }
        }
      }
    }
    INFO("attempt " << attempt << ": " << diffs << " diffs, first at (" << firstX
                    << "," << firstY << ")");
    REQUIRE(diffs == 0);
    compared = true;
  }
  REQUIRE(compared);

  systemConfig.devServer = savedDevServer;
  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("gfxRecTextShaded at L_BASELINE replays pixel-identical to fork printShaded",
          "[gfx][shaded]") {
  SprGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(16 * 1024, 4 * 1024));

  // Fork reference: the fork printShaded body verbatim (defaults: strength 1,
  // white on black) — print() draws at the raw cursor, ignoring datum.
  spr.fillSprite(TFT_BLACK);
  spr.setTextSize(1);
  spr.setTextColor(TFT_WHITE);
  spr.setCursor(40, 60);
  spr.setTextColor(TFT_BLACK);
  for (int16_t xOffset = -1; xOffset <= 1; xOffset += 2) {
    for (int16_t yOffset = -1; yOffset <= 1; yOffset += 2) {
      spr.setCursor(40 + xOffset, 60 + yOffset);
      spr.print("128/456");
    }
  }
  spr.setTextColor(TFT_WHITE);
  spr.setCursor(40, 60);
  spr.print("128/456");
  std::vector<uint16_t> ref((size_t)kStatsW * kStatsH);
  REQUIRE(spr.getPointer() != nullptr);
  std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

  // L_BASELINE nets gfxDrawString's free-font baseline shift to zero — the
  // fork print()'s raw-cursor placement (the physio HUD printShaded contract).
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecorderReset(rec);
  REQUIRE(gfx2d::gfxRecTextShaded(rec, gfx2d::GFX2D_LAYER_OVER, "128/456", 40, 60,
                                  1, TFT_WHITE, TFT_BLACK, 1, L_BASELINE));
  std::vector<uint16_t> cap((size_t)kStatsW * kStatsH, 0);
  gfx2d::Target t = gfx2d::makeTarget(cap.data(), (int16_t)kStatsW, (int16_t)kStatsH);
  gfx2d::gfxReplay(rec, t, 3);

  int diffs = 0;
  int firstX = -1, firstY = -1;
  for (int y = 0; y < kStatsH; y++) {
    for (int x = 0; x < kStatsW; x++) {
      if (ref[(size_t)y * kStatsW + x] != cap[(size_t)y * kStatsW + x]) {
        diffs++;
        if (firstX < 0) {
          firstX = x;
          firstY = y;
        }
      }
    }
  }
  INFO(diffs << " diffs, first at (" << firstX << "," << firstY << ")");
  REQUIRE(diffs == 0);

  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("charging display frame: recorded strip present == full-frame replay",
          "[gfx][charging]") {
  auto root = pepit_test::makeSdRoot("charging_display");
  seedStatsFixtures(root);
  SprGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Reference: the charging loop's frame (BG + chrome) replayed full-frame.
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    const uint32_t m0 = millis();
    doSystemTasks();
    std::vector<uint16_t> ref((size_t)kStatsW * kStatsH, 0);
    gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kStatsW, (int16_t)kStatsH);
    gfx2d::gfxReplay(rec, tA, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

    // Recorded: the real production frame function (BG + doSystemTasks +
    // presentRecordedFrame3D into the strip present path).
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kStatsW * kStatsH * sizeof(uint16_t));
    presentChargingFrame();
    const uint32_t m1 = millis();

    if (((m0 >> 9) & 1) != ((m1 >> 9) & 1) || ((m0 >> 10) & 1) != ((m1 >> 10) & 1) ||
        ((m0 >> 12) & 1) != ((m1 >> 12) & 1)) {
      continue;
    }

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kStatsW * kStatsH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("attempt " << attempt << ": sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    int diffs = 0;
    int firstX = -1, firstY = -1;
    for (int y = 0; y < kStatsH; y++) {
      for (int x = 0; x < kStatsW; x++) {
        if (x >= 60 && x <= 135 && y >= 9 && y <= 20) continue;  // FPS text region
        const uint16_t a = ref[(size_t)y * kStatsW + x];
        const uint16_t b = sdl_tft_buffer[(size_t)y * kStatsW + x];
        if (a != b) {
          diffs++;
          if (firstX < 0) {
            firstX = x;
            firstY = y;
          }
        }
      }
    }
    INFO("attempt " << attempt << ": " << diffs << " diffs, first at (" << firstX
                    << "," << firstY << ")");
    REQUIRE(diffs == 0);
    compared = true;
  }
  REQUIRE(compared);

  systemConfig.devServer = savedDevServer;
  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("fullscreen message frame: recorded strip present == reference pixels",
          "[gfx][message]") {
  auto root = pepit_test::makeSdRoot("fullscreen_message");
  seedStatsFixtures(root);
  SprGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;
  // Pre-attach so the recorder pool is guaranteed before the frame runs.
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Reference: displayFullscreenMessage's frame — black + chrome (the
    // recorded ops replayed onto the sprite) + the message via raw println at
    // (1,30) size 2. print() draws at the raw cursor ignoring datum; the
    // recorded L_BASELINE text op must match it pixel-for-pixel.
    spr.fillSprite(TFT_BLACK);
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecorderReset(rec);
    doSystemTasks();
    gfx2d::Target tA = gfx2d::makeTarget((uint16_t*)spr.getPointer(), (int16_t)kStatsW, (int16_t)kStatsH);
    gfx2d::gfxReplay(rec, tA, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);
    spr.setCursor(1, 30);
    spr.setTextSize(2);
    spr.println("Spiel wird geladen");
    const uint32_t m0 = millis();
    std::vector<uint16_t> ref((size_t)kStatsW * kStatsH);
    REQUIRE(spr.getPointer() != nullptr);
    std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

    // Recorded: the real production function (strip-presents into the panel
    // buffer).
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kStatsW * kStatsH * sizeof(uint16_t));
    displayFullscreenMessage("Spiel wird geladen", 2);
    const uint32_t m1 = millis();

    if (((m0 >> 9) & 1) != ((m1 >> 9) & 1) || ((m0 >> 10) & 1) != ((m1 >> 10) & 1) ||
        ((m0 >> 12) & 1) != ((m1 >> 12) & 1)) {
      continue;
    }

    // Sentinel: the strip present overwrote every panel pixel (an empty
    // recorder would leave the 0xCD fill visible).
    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kStatsW * kStatsH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("attempt " << attempt << ": sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    int diffs = 0;
    int firstX = -1, firstY = -1;
    for (int y = 0; y < kStatsH; y++) {
      for (int x = 0; x < kStatsW; x++) {
        if (x >= 60 && x <= 135 && y >= 9 && y <= 20) continue;  // FPS text region
        const uint16_t a = ref[(size_t)y * kStatsW + x];
        const uint16_t b = sdl_tft_buffer[(size_t)y * kStatsW + x];
        if (a != b) {
          diffs++;
          if (firstX < 0) {
            firstX = x;
            firstY = y;
          }
        }
      }
    }
    INFO("attempt " << attempt << ": " << diffs << " diffs, first at (" << firstX
                    << "," << firstY << ")");
    REQUIRE(diffs == 0);
    compared = true;
  }
  REQUIRE(compared);

  systemConfig.devServer = savedDevServer;
  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("drawManometerModeDisplay record path == fork dial pixels",
          "[gfx][manometer]") {
  auto root = pepit_test::makeSdRoot("manometer_display");
  seedStatsFixtures(root);
  SprGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  // Dial-branch state: LONGBLOWS task (not trampoline/inhalation), fixed
  // pressure -> deterministic needle; save/restore so later tests are clean.
  BlowData savedBlowData = blowData;
  uint8_t savedTaskType0 = profileData.taskType[0];
  uint32_t savedCurrentTask = currentTask;
  profileData.taskType[0] = PROFILE_TASK_TYPE_LONGBLOWS;
  currentTask = 0;
  blowData = BlowData{};
  blowData.pressure = 50;
  blowData.targetPressure = 100;
  blowData.taskType = PROFILE_TASK_TYPE_LONGBLOWS;
  blowData.negativePressure = false;
  blowData.cycleNumber = 0;
  blowData.totalCycleNumber = 2;
  blowData.taskNumber = 0;
  blowData.totalTaskNumber = 2;

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Fork reference: the original dial drawing verbatim + chrome.
    spr.setTextColor(TFT_WHITE);
    spr.fillSprite(TFT_BLACK);
    spr.drawCircle(SCREEN_WIDTH/2, SCREEN_HEIGHT/2, 100, 0xffff);
    spr.setTextDatum(CC_DATUM);
    spr.setTextSize(2);
    for (int32_t i=-30; i<=30; i+=1) {
      float angleInRadians = i*0.025*PI - PI*0.5;
      float cosI = cos(angleInRadians);
      float sinI = sin(angleInRadians);
      if (i % 10 == 0) {
        spr.drawString(String(i), SCREEN_WIDTH/2 + cosI*60, SCREEN_HEIGHT/2 + sinI*60);
        spr.drawLine(SCREEN_WIDTH/2 + cosI*100, SCREEN_HEIGHT/2 + sinI*100, SCREEN_WIDTH/2 + cosI*80, SCREEN_HEIGHT/2 + sinI*80, 0xffff);
      } else if (i % 5 == 0) {
        spr.drawLine(SCREEN_WIDTH/2 + cosI*100, SCREEN_HEIGHT/2 + sinI*100, SCREEN_WIDTH/2 + cosI*80, SCREEN_HEIGHT/2 + sinI*80, 0xffff);
      } else {
        spr.drawLine(SCREEN_WIDTH/2 + cosI*100, SCREEN_HEIGHT/2 + sinI*100, SCREEN_WIDTH/2 + cosI*90, SCREEN_HEIGHT/2 + sinI*90, 0xffff);
      }
    }
    float dialMbar = manometerDialMbar(blowData);
    float angleInRadians = dialMbar*0.025*PI - PI*0.5;
    float cosI = cos(angleInRadians);
    float sinI = sin(angleInRadians);
    if (cosI>-0.01 && cosI<0.01) {
      cosI = 0.0;
    }
    spr.drawLine(SCREEN_WIDTH*0.5, SCREEN_HEIGHT*0.5, SCREEN_WIDTH*0.5 + cosI*60.0, SCREEN_HEIGHT*0.5 + sinI*60.0, 0xffff);
    spr.fillRect(240, 210, 80, 30, TFT_BLUE);
    spr.setTextSize(2);
    spr.setTextDatum(TL_DATUM);
    spr.drawString("Weiter", 255, 220);  // cycle 0 of 2 -> not finished
    const uint32_t m0 = millis();
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecorderReset(rec);
    drawSystemStats();
    gfx2d::Target tA = gfx2d::makeTarget((uint16_t*)spr.getPointer(), (int16_t)kStatsW, (int16_t)kStatsH);
    gfx2d::gfxReplay(rec, tA, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);
    std::vector<uint16_t> ref((size_t)kStatsW * kStatsH);
    REQUIRE(spr.getPointer() != nullptr);
    std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

    // Recorded: the real migrated function (records dial UNDER + chrome OVER,
    // strip-presents into the panel buffer).
    spr.setTextColor(TFT_WHITE);  // drawSystemStats above may have moved it
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kStatsW * kStatsH * sizeof(uint16_t));
    drawManometerModeDisplay();
    const uint32_t m1 = millis();

    if (((m0 >> 9) & 1) != ((m1 >> 9) & 1) || ((m0 >> 10) & 1) != ((m1 >> 10) & 1) ||
        ((m0 >> 12) & 1) != ((m1 >> 12) & 1)) {
      continue;  // blink/page boundary between the two calls — retry
    }

    int diffs = 0;
    int firstX = -1, firstY = -1;
    for (int y = 0; y < kStatsH; y++) {
      for (int x = 0; x < kStatsW; x++) {
        if (x >= 60 && x <= 135 && y >= 9 && y <= 20) continue;  // FPS text region
        const uint16_t a = ref[(size_t)y * kStatsW + x];
        const uint16_t b = sdl_tft_buffer[(size_t)y * kStatsW + x];
        if (a != b) {
          diffs++;
          if (firstX < 0) {
            firstX = x;
            firstY = y;
          }
        }
      }
    }
    INFO("attempt " << attempt << ": " << diffs << " diffs, first at (" << firstX
                    << "," << firstY << ")");
    REQUIRE(diffs == 0);
    compared = true;
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  profileData.taskType[0] = savedTaskType0;
  currentTask = savedCurrentTask;
  systemConfig.devServer = savedDevServer;
  gfx2d::gfx2dAppRecorderRelease();
}
