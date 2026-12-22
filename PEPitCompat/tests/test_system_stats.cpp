/*
 * PEPitCompat — drawSystemStats host-runnability + fork baseline
 * (strip-streaming Phase 4d keystone infra)
 *
 * drawSystemStats is the shared chrome bar (battery/wifi icons + voltage/clock/FPS
 * text) that doSystemTasks() calls in nearly every loop — the keystone gating the
 * C++ chrome -> recorder migration. Before migrating it, prove it runs on host
 * (icon-BMP fixtures; the host ADC shim reports 4100 mV => "full" icon, no
 * power_off) and renders its page-independent chrome. The FPS counter (lastMs
 * static) and the page/blink cycle (millis-driven) are non-repeatable, so the
 * baseline anchors on the battery icon at (0,0), which is drawn every call
 * regardless of page. The record-path parity test (next increment) compares fork
 * vs replay under identical conditions on top of this runnability.
 */

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "Arduino.h"
#include "SD_MMC.h"
#include "gfxHandler.hpp"
#include "hardware/MyFont.h"
#include "test_helpers.h"

namespace {

// Minimal solid-color 24-bit BMP (BITMAPINFOHEADER, BI_RGB, bottom-up, rows
// padded to 4 bytes) — the same format as the dragon gfx fixtures the fork's
// loadBmp already parses. A solid non-black stand-in makes the icon region
// deterministically non-black under pushToSprite's 0x0000 mask.
std::string makeSolidBmp(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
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
      s.push_back((char)b);
      s.push_back((char)g);
      s.push_back((char)r);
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
  const std::string icon = makeSolidBmp(16, 16, 255, 0, 0);  // solid red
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
  // Solid red stand-in => the whole 16x16 icon region is drawn (mask 0x0000
  // only drops black). Conservative floor guards against edge/mask surprises.
  REQUIRE(nonBlack > 100);
}