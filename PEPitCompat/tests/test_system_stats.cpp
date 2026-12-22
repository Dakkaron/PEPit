/*
 * PEPitCompat — drawSystemStats host-runnability + fork baseline + record-path
 * parity (strip-streaming Phase 4d keystone)
 *
 * drawSystemStats is the shared chrome bar (battery/wifi icons + voltage/clock/FPS
 * text) that doSystemTasks() calls in nearly every loop — the keystone gating the
 * C++ chrome -> recorder migration. Two tests:
 *  1. Baseline: it runs on host (icon-BMP fixtures; the host ADC shim reports
 *     4100 mV => "full" icon, no power_off) and blits its page-independent
 *     chrome.
 *  2. Parity: the fork path (gfxChromeRecord3D off) vs the recorded path (on) —
 *     the recorded ops replayed through gfx2d must match the fork's pixels. The
 *     FPS counter (lastMs static) drifts between calls, so its text region is
 *     masked; the millis-derived blink/page bits are retry-windowed (the two
 *     back-to-back calls must observe the same state).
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
#include "hardware/MyFont.h"
#include "hardware/powerHandler.h"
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

// gfxChromeRecord3D must not leak true into later tests on a REQUIRE failure.
struct ChromeFlagGuard {
  ~ChromeFlagGuard() { gfxChromeRecord3D = false; }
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

  // Host ADC shim => readBatteryVoltageAveraged ~4100 mV => icon index 2 ("full",
  // < 4250), above warning/shutdown so no power_off. Small-or-large millis only
  // changes the page/blink/FPS (not asserted); the icon at (0,0) is always drawn.
  drawSystemStats();  // must not crash on host

  uint16_t* fb = (uint16_t*)spr.getPointer();
  REQUIRE(fb != nullptr);

  int nonBlack = 0;
  for (int y = 0; y < 16; y++)
    for (int x = 0; x < 16; x++)
      if (fb[y * 320 + x] != 0) nonBlack++;
  // Red center block (8x8) survives the 0x0000 key-drop; black background is
  // dropped. Conservative floor guards against edge/mask surprises.
  REQUIRE(nonBlack > 30);
}

TEST_CASE("drawSystemStats record path replays pixel-identical to the fork path",
          "[gfx][systemstats]") {
  auto root = pepit_test::makeSdRoot("system_stats_parity");
  seedStatsFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  // gfx2d text uses the firmware font objects; same one the fork sprite carries.
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;  // pages are battery/clock; the IP page would
                                   // collide with the masked FPS region
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    spr.fillSprite(TFT_BLACK);
    const uint32_t m0 = millis();
    gfxChromeRecord3D = false;
    drawSystemStats();
    std::vector<uint16_t> forkPx((size_t)kStatsW * kStatsH);
    REQUIRE(spr.getPointer() != nullptr);
    std::memcpy(forkPx.data(), spr.getPointer(),
                (size_t)kStatsW * kStatsH * 2);

    gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
    gfxChromeRecord3D = true;
    drawSystemStats();
    gfxChromeRecord3D = false;
    const uint32_t m1 = millis();

    // The blink/page branches read millis() directly; if a 512/1024/4096 ms
    // boundary fell between the two calls the frames legitimately differ —
    // retry instead of flaking.
    if (((m0 >> 9) & 1) != ((m1 >> 9) & 1) || ((m0 >> 10) & 1) != ((m1 >> 10) & 1) ||
        ((m0 >> 12) & 1) != ((m1 >> 12) & 1)) {
      continue;
    }

    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    REQUIRE(rec.cmdCount > 0);
    REQUIRE(rec.dropped == 0);

    std::vector<uint16_t> cap((size_t)kStatsW * kStatsH, 0);
    gfx2d::Target t = gfx2d::makeTarget(cap.data(), (int16_t)kStatsW, (int16_t)kStatsH);
    gfx2d::gfxReplay(rec, t, 3);

    int diffs = 0;
    int firstX = -1, firstY = -1;
    for (int y = 0; y < kStatsH; y++) {
      for (int x = 0; x < kStatsW; x++) {
        if (x >= 60 && x <= 135 && y >= 9 && y <= 20) continue;  // FPS text region
        if (forkPx[(size_t)y * kStatsW + x] != cap[(size_t)y * kStatsW + x]) {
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

  // Fork reference: cursor + printShaded defaults (strength 1, white on black).
  spr.fillSprite(TFT_BLACK);
  spr.setTextSize(1);
  spr.setTextColor(TFT_WHITE);
  spr.setCursor(40, 60);
  printShaded(&spr, String("128/456"));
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

TEST_CASE("charging display frame: recorded strip present == fork sprite pixels",
          "[gfx][charging]") {
  auto root = pepit_test::makeSdRoot("charging_display");
  seedStatsFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Fork reference: the charging loop's fillSprite(BLACK) + drawSystemStats.
    spr.fillSprite(TFT_BLACK);
    gfxChromeRecord3D = false;
    drawSystemStats();
    const uint32_t m0 = millis();
    std::vector<uint16_t> ref((size_t)kStatsW * kStatsH);
    REQUIRE(spr.getPointer() != nullptr);
    std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

    // Recorded: the real production frame function (BG + doSystemTasks +
    // presentRecordedFrame3D into the strip present path).
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kStatsW * kStatsH * sizeof(uint16_t));
    gfxChromeRecord3D = true;
    presentChargingFrame();
    gfxChromeRecord3D = false;
    const uint32_t m1 = millis();

    if (((m0 >> 9) & 1) != ((m1 >> 9) & 1) || ((m0 >> 10) & 1) != ((m1 >> 10) & 1) ||
        ((m0 >> 12) & 1) != ((m1 >> 12) & 1)) {
      continue;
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

  systemConfig.devServer = savedDevServer;
  gfx2d::gfx2dAppRecorderRelease();
}
