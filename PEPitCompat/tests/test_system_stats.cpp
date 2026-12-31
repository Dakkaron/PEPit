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
#include "sdl_panel.hpp"  // SDL buffer seam (initSDLBuffer/sdl_tft_buffer)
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
      s.push_back((char)0);                     // B
      s.push_back((char)0);                     // G
      s.push_back(red ? (char)255 : (char)0);  // R
    }
    for (int p = w * 3; p < rowBytes; p++) s.push_back((char)0);
  }
  return s;
}

// gfxContext carries the production text state (initGfxHandler's white/size-1/
// TL datum + the free font gfx2d shares); save/restore keeps one test's state
// from leaking into the next.
struct GfxContextGuard {
  GfxContextGuard() : saved(gfxContext) {
    gfxContext.setTextColor(TFT_WHITE);
    gfxContext.setTextSize(1);
    gfxContext.setTextDatum(TL_DATUM);
    gfxContext.setCursor(0, 0);
    gfxContext.setFreeFont(&Font5x7Fixed);
  }
  ~GfxContextGuard() { gfxContext = saved; }
private:
  GfxContext saved;
};

// RAII restore of the globals the tests mutate: a failed REQUIRE throws, so
// a manual restore after the assertions would leak state into later cases.
struct StateGuard {
  StateGuard()
      : devServer(systemConfig.devServer), blow(blowData),
        taskType0(profileData.taskType[0]), task(currentTask) {}
  ~StateGuard() {
    systemConfig.devServer = devServer;
    blowData = blow;
    profileData.taskType[0] = taskType0;
    currentTask = task;
  }
private:
  bool devServer;
  BlowData blow;
  uint8_t taskType0;
  uint32_t task;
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
  GfxContextGuard g;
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
  GfxContextGuard g;
  // gfx2d text uses the firmware font objects; same one the fork sprite carried.
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  StateGuard state;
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
      if (sdl_tft_buffer[i] == 0xCDCD) sentinelPixels++;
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

  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("gfxRecTextShaded at L_BASELINE replays pixel-identical to fork printShaded",
          "[gfx][shaded]") {
  GfxContextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(16 * 1024, 4 * 1024));

  // Reference: gfxDrawStringShaded drawn directly (defaults: strength 1,
  // white on black). The recorded op carries the same params at L_BASELINE —
  // print() draws at the raw cursor ignoring datum, and L_BASELINE nets
  // gfxDrawString's free-font baseline shift to zero (the fork printShaded
  // placement the op mirrors).
  std::vector<uint16_t> ref((size_t)kStatsW * kStatsH, 0);
  {
    gfx2d::Target t = gfx2d::makeTarget(ref.data(), (int16_t)kStatsW, (int16_t)kStatsH);
    gfx2d::TextStyle style;
    style.color = TFT_WHITE;
    style.bgColor = style.color;
    style.size = 1;
    style.datum = L_BASELINE;
    gfx2d::gfxDrawStringShaded(t, "128/456", 40, 60, 1, style, TFT_BLACK);
  }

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
  GfxContextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  StateGuard state;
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
      if (sdl_tft_buffer[i] == 0xCDCD) sentinelPixels++;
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

  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("fullscreen message frame: recorded strip present == reference pixels",
          "[gfx][message]") {
  auto root = pepit_test::makeSdRoot("fullscreen_message");
  seedStatsFixtures(root);
  GfxContextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  StateGuard state;
  systemConfig.devServer = false;
  // Pre-attach so the recorder pool is guaranteed before the frame runs.
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Reference: displayFullscreenMessage's frame — black + chrome (the
    // recorded ops replayed) + the message drawn directly at (1,30) size 2.
    // print() draws at the raw cursor ignoring datum; the recorded L_BASELINE
    // text op must match it pixel-for-pixel.
    std::vector<uint16_t> ref((size_t)kStatsW * kStatsH, 0);
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecorderReset(rec);
    doSystemTasks();
    gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kStatsW, (int16_t)kStatsH);
    gfx2d::gfxReplay(rec, tA, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);
    {
      gfx2d::TextStyle style;
      style.color = TFT_WHITE;
      style.bgColor = style.color;
      style.size = 2;
      style.datum = L_BASELINE;
      gfx2d::gfxDrawString(tA, "Spiel wird geladen", 1, 30, style);
    }
    const uint32_t m0 = millis();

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
      if (sdl_tft_buffer[i] == 0xCDCD) sentinelPixels++;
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

  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("drawManometerModeDisplay record path == fork dial pixels",
          "[gfx][manometer]") {
  auto root = pepit_test::makeSdRoot("manometer_display");
  seedStatsFixtures(root);
  GfxContextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  StateGuard state;
  systemConfig.devServer = false;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  // Dial-branch state: LONGBLOWS task (not trampoline/inhalation), fixed
  // pressure -> deterministic needle; save/restore so later tests are clean.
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
    // Reference: the dial drawing (the same primitives the production frame
    // records) + chrome, drawn/replayed directly.
    std::vector<uint16_t> ref((size_t)kStatsW * kStatsH, 0);
    gfx2d::Target tD = gfx2d::makeTarget(ref.data(), (int16_t)kStatsW, (int16_t)kStatsH);
    gfx2d::drawCircle(tD, SCREEN_WIDTH/2, SCREEN_HEIGHT/2, 100, 0xffff);
    gfx2d::TextStyle tickStyle;
    tickStyle.color = TFT_WHITE;
    tickStyle.bgColor = tickStyle.color;
    tickStyle.size = 2;
    tickStyle.datum = CC_DATUM;
    for (int32_t i=-30; i<=30; i+=1) {
      float angleInRadians = i*0.025*PI - PI*0.5;
      float cosI = cos(angleInRadians);
      float sinI = sin(angleInRadians);
      if (i % 10 == 0) {
        gfx2d::gfxDrawString(tD, String(i).c_str(),
                             (int32_t)(SCREEN_WIDTH/2 + cosI*60), (int32_t)(SCREEN_HEIGHT/2 + sinI*60), tickStyle);
        gfx2d::drawLine(tD, (int32_t)(SCREEN_WIDTH/2 + cosI*100), (int32_t)(SCREEN_HEIGHT/2 + sinI*100),
                        (int32_t)(SCREEN_WIDTH/2 + cosI*80), (int32_t)(SCREEN_HEIGHT/2 + sinI*80), 0xffff);
      } else if (i % 5 == 0) {
        gfx2d::drawLine(tD, (int32_t)(SCREEN_WIDTH/2 + cosI*100), (int32_t)(SCREEN_HEIGHT/2 + sinI*100),
                        (int32_t)(SCREEN_WIDTH/2 + cosI*80), (int32_t)(SCREEN_HEIGHT/2 + sinI*80), 0xffff);
      } else {
        gfx2d::drawLine(tD, (int32_t)(SCREEN_WIDTH/2 + cosI*100), (int32_t)(SCREEN_HEIGHT/2 + sinI*100),
                        (int32_t)(SCREEN_WIDTH/2 + cosI*90), (int32_t)(SCREEN_HEIGHT/2 + sinI*90), 0xffff);
      }
    }
    float dialMbar = manometerDialMbar(blowData);
    float angleInRadians = dialMbar*0.025*PI - PI*0.5;
    float cosI = cos(angleInRadians);
    float sinI = sin(angleInRadians);
    if (cosI>-0.01 && cosI<0.01) {
      cosI = 0.0;
    }
    gfx2d::drawLine(tD, (int32_t)(SCREEN_WIDTH*0.5), (int32_t)(SCREEN_HEIGHT*0.5),
                    (int32_t)(SCREEN_WIDTH*0.5 + cosI*60.0), (int32_t)(SCREEN_HEIGHT*0.5 + sinI*60.0), 0xffff);
    gfx2d::fillRect(tD, 240, 210, 80, 30, TFT_BLUE);
    tickStyle.datum = TL_DATUM;
    gfx2d::gfxDrawString(tD, "Weiter", 255, 220, tickStyle);  // cycle 0 of 2 -> not finished
    const uint32_t m0 = millis();
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecorderReset(rec);
    drawSystemStats();
    gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kStatsW, (int16_t)kStatsH);
    gfx2d::gfxReplay(rec, tA, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

    // Recorded: the real migrated function (records dial UNDER + chrome OVER,
    // strip-presents into the panel buffer).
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

  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("fullscreen multi-line message: recorded lines == fork println transcription",
          "[gfx][message][multiline]") {
  auto root = pepit_test::makeSdRoot("fullscreen_multiline");
  seedStatsFixtures(root);
  GfxContextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  StateGuard state;
  systemConfig.devServer = false;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  // The fork's displayFullscreenMessage does setCursor(1, 30) + println:
  // line 0 at (1, 30); every '\n' resets x to 0 and advances y by
  // textSize * Font5x7Fixed.yAdvance (8). An empty line takes an advance and
  // draws nothing. (gfxDrawString skips '\n' — recording the raw string would
  // collapse the lines.)
  const String message = "Update herunterladen\n\n    45%";
  const uint8_t textSize = 2;
  const int32_t advance = (int32_t)textSize * 8;
  std::vector<uint16_t> ref((size_t)kStatsW * kStatsH, 0);
  gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kStatsW, (int16_t)kStatsH);
  {
    gfx2d::TextStyle st;
    st.color = TFT_WHITE;  // GfxContextGuard's color — displayFullscreenMessage snapshots it
    st.bgColor = st.color;
    st.size = textSize;
    st.datum = L_BASELINE;
    gfx2d::gfxDrawString(tA, "Update herunterladen", 1, 30, st);
    gfx2d::gfxDrawString(tA, "    45%", 0, 30 + 2 * advance, st);
  }

  std::memset(sdl_tft_buffer, 0xCD, (size_t)kStatsW * kStatsH * sizeof(uint16_t));
  displayFullscreenMessage(message, textSize);

  int sentinelPixels = 0;
  for (size_t i = 0; i < (size_t)kStatsW * kStatsH; i++) {
    if (sdl_tft_buffer[i] == 0xCDCD) sentinelPixels++;
  }
  INFO("sentinel pixels: " << sentinelPixels);
  REQUIRE(sentinelPixels == 0);

  // Compare below the chrome band only: single-shot call (no blink retry),
  // and the chrome's clock/FPS text drifts between building the reference and
  // this frame — only the message region below it is gated.
  int diffs = 0;
  int firstX = -1, firstY = -1;
  for (int y = 26; y < kStatsH; y++) {
    for (int x = 0; x < kStatsW; x++) {
      const uint16_t a = ref[(size_t)y * kStatsW + x];
      const uint16_t b = sdl_tft_buffer[(size_t)y * kStatsW + x];
      if (a != b) {
        diffs++;
        if (firstX < 0) { firstX = x; firstY = y; }
      }
    }
  }
  INFO(diffs << " diffs, first at (" << firstX << "," << firstY << ")");
  REQUIRE(diffs == 0);

  // Sanity: both drawn lines hold pixels (a collapsed single-line frame would
  // leave the second line's band empty and overflow line 0).
  int line0 = 0, line2 = 0, between = 0;
  for (int y = 26; y < 30 + advance; y++)
    for (int x = 0; x < kStatsW; x++)
      if (sdl_tft_buffer[(size_t)y * kStatsW + x] != 0x0000) line0++;
  for (int y = 30 + 2 * advance; y < 30 + 2 * advance + textSize * 8 + 2; y++)
    for (int x = 0; x < kStatsW; x++)
      if (sdl_tft_buffer[(size_t)y * kStatsW + x] != 0x0000) line2++;
  for (int y = 30 + advance + 2; y < 30 + 2 * advance - 2; y++)
    for (int x = 0; x < kStatsW; x++)
      if (sdl_tft_buffer[(size_t)y * kStatsW + x] != 0x0000) between++;
  INFO("line0: " << line0 << ", line2: " << line2 << ", between: " << between);
  REQUIRE(line0 > 0);
  REQUIRE(line2 > 0);
  REQUIRE(between == 0);  // the empty middle line draws nothing

  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("drawProgressBar: unclamped overshoot fill + zero-percent drop == reference",
          "[gfx][progressbar]") {
  // drawProgressBarCommon never clamps fillWidth to the bar width: percent >
  // 100 paints past the frame (the fork's sprite fillRect clipped at the
  // sprite, the recorded fillRect clips at the target — same edge), and
  // percent == 0 records a negative-width fill both kernels drop. The deleted
  // double-buffer test gated overshoot against the gap fill; this gates the
  // geometry the recorded ops carry.
  auto root = pepit_test::makeSdRoot("progressbar_overshoot");
  seedStatsFixtures(root);
  GfxContextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(16 * 1024, 4 * 1024));

  // Disarm the time-bar shatter seam: this test gates fill geometry, not shards.
  extern bool gTimeBarShatterArmed;
  gTimeBarShatterArmed = false;

  const int16_t x = 20, y1 = 60, y2 = 120, w = 180, h = 12;
  // Reference: the same unclamped geometry drawn directly (the kernels are
  // golden-pinned; this gates the wiring). percent 150 -> fillWidth 270,
  // color green (greenOffset 0 = time bar: >= 100% is green); percent 0 ->
  // fillWidth 0 -> fill dropped.
  std::vector<uint16_t> ref((size_t)kStatsW * kStatsH, 0);
  gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kStatsW, (int16_t)kStatsH);
  gfx2d::drawRect(tA, x, y1, w, h, TFT_WHITE);
  gfx2d::fillRect(tA, x + 1, y1 + 1, (int32_t)((w * 150) / 100) - 2, h - 2, TFT_GREEN);
  gfx2d::drawRect(tA, x, y2, w, h, TFT_WHITE);
  {
    gfx2d::TextStyle st;
    st.color = TFT_WHITE;
    st.bgColor = st.color;
    st.size = 1;
    st.datum = L_BASELINE;
    gfx2d::gfxDrawStringShaded(tA, "150%", x, y1 - 11, 1, st, TFT_BLACK);
    gfx2d::gfxDrawStringShaded(tA, "0%", x, y2 - 11, 1, st, TFT_BLACK);
  }

  std::memset(sdl_tft_buffer, 0xCD, (size_t)kStatsW * kStatsH * sizeof(uint16_t));
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  drawProgressBar(&gfxContext, 150, 0, x, y1, w, h);
  drawProgressBar(&gfxContext, 0, 0, x, y2, w, h);
  presentRecordedFrame3D();

  int sentinelPixels = 0;
  for (size_t i = 0; i < (size_t)kStatsW * kStatsH; i++) {
    if (sdl_tft_buffer[i] == 0xCDCD) sentinelPixels++;
  }
  INFO("sentinel pixels: " << sentinelPixels);
  REQUIRE(sentinelPixels == 0);

  int diffs = 0;
  int firstX = -1, firstY = -1;
  for (int y = 0; y < kStatsH; y++) {
    for (int xx = 0; xx < kStatsW; xx++) {
      const uint16_t a = ref[(size_t)y * kStatsW + xx];
      const uint16_t b = sdl_tft_buffer[(size_t)y * kStatsW + xx];
      if (a != b) {
        diffs++;
        if (firstX < 0) { firstX = xx; firstY = y; }
      }
    }
  }
  INFO(diffs << " diffs, first at (" << firstX << "," << firstY << ")");
  REQUIRE(diffs == 0);

  // The overshoot really painted past the frame box (x+w = 200): column 250
  // inside bar 1 holds the fill color, not the panel black.
  REQUIRE(sdl_tft_buffer[(size_t)(y1 + 5) * kStatsW + 250] != 0x0000);

  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("drawProgressBar: time-bar shatter fires at the 100% crossing and expires",
          "[gfx][progressbar]") {
  auto root = pepit_test::makeSdRoot("progressbar_shatter");
  seedStatsFixtures(root);
  GfxContextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(16 * 1024, 4 * 1024));

  extern bool gTimeBarShatterArmed;
  extern uint32_t gTimeBarShatterStartMs;
  const int16_t x = 20, y = 60, w = 180, h = 12;
  // Shard zone: outside the frame's right edge, where shards fly and fall.
  const int32_t zx0 = x + w + 1, zx1 = x + w + 45;
  const int32_t zy0 = y - 15, zy1 = y + h + 40;
  auto shardPixels = [&]() {
    int32_t n = 0;
    for (int32_t yy = zy0; yy <= zy1; yy++) {
      for (int32_t xx = zx0; xx <= zx1; xx++) {
        if (sdl_tft_buffer[(size_t)yy * kStatsW + xx] != 0x0000) n++;
      }
    }
    return n;
  };
  auto drawFrame = [&](uint16_t percent) {
    std::memset(sdl_tft_buffer, 0, (size_t)kStatsW * kStatsH * sizeof(uint16_t));
    gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
    drawProgressBar(&gfxContext, percent, 0, x, y, w, h);
    presentRecordedFrame3D();
  };

  gTimeBarShatterArmed = true;
  gTimeBarShatterStartMs = 0;
  drawFrame(50);
  REQUIRE(gTimeBarShatterArmed);
  REQUIRE(gTimeBarShatterStartMs == 0);
  REQUIRE(shardPixels() == 0);

  // 100% (not above): the trigger is >= 100, and at exactly 100 the fill
  // stays inside the frame — any pixel in the shard zone is a shard.
  drawFrame(100);
  REQUIRE(!gTimeBarShatterArmed);
  REQUIRE(gTimeBarShatterStartMs != 0);
  REQUIRE(shardPixels() > 0);

  // Expired shatter: the renderer clears the state and paints nothing.
  gTimeBarShatterStartMs = millis() - 1000;
  drawFrame(100);
  REQUIRE(gTimeBarShatterStartMs == 0);
  REQUIRE(shardPixels() == 0);

  gfx2d::gfx2dAppRecorderRelease();
}
