/*
 * PEPitCompat — whole-frame parity for the C++ game template (race)
 * through the physio displays (strip-streaming step 3, Step 5b always-on).
 *
 * The C++ renderers record gfx2d ops (sprite blits from the gfx2d slot
 * mirrors, primitives, text with live fork-state snapshots); with every
 * template recording, the displays no longer branch on the game template —
 * these tests drive the real display functions with a race game and compare
 * the strip-presented panel buffer against the same recorded ops replayed
 * full-frame (single pass, no band clipping).
 *
 * A sentinel fill proves the panel came from the recorder's strip present
 * (an empty recorder would present nothing). Racing's road renderer carries
 * per-call state (roadXOffset steps toward the turn saturation), so the
 * long-blow test warms the state up with uncaptured calls until both passes
 * see the same road.
 */

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "Arduino.h"
#include "SD_MMC.h"
#include "gfx2d.hpp"
#include "gfx_backend.h"
#include "games/games.h"
#include "games/gameLua.h"
#include "TFT_eSPI.h"
#include "engine3d.hpp"
#include "hardware/gfxHandler.hpp"
#include "hardware/MyFont.h"  // Font5x7Fixed (const => internal linkage per TU)
#include "physioProtocolHandler.h"
#include "systemStateHandler.h"
#include "systemconfig.h"
#include "test_helpers.h"

namespace {

constexpr int kW = 320;
constexpr int kH = 240;

// Solid-color 24-bit BMP fixture (same format as test_system_stats' icons).
std::string makeBmp(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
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
  put32(s, 14 + 40 + imgBytes);
  put16(s, 0);
  put16(s, 0);
  put32(s, 14 + 40);
  put32(s, 40);
  put32(s, (uint32_t)w);
  put32(s, (uint32_t)h);
  put16(s, 1);
  put16(s, 24);
  put32(s, 0);
  put32(s, (uint32_t)imgBytes);
  put32(s, 2835);
  put32(s, 2835);
  put32(s, 0);
  put32(s, 0);
  for (int y = h - 1; y >= 0; y--) {
    for (int x = 0; x < w; x++) {
      s.push_back((char)b);
      s.push_back((char)g);
      s.push_back((char)r);
    }
    for (int p = w * 3; p < rowBytes; p++) s.push_back((char)0);
  }
  return s;
}

// Black background + colored center block: exercises the keyed (transparent)
// blit paths — only the block survives the 0x0000 key.
std::string makeBlockBmp(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
  const int bw = w - w / 4, bh = h - h / 4;
  std::string s = makeBmp(w, h, 0, 0, 0);
  // Patch the center block into the already-built pixel run: rows are stored
  // bottom-up, so recompute the block rows directly.
  const int rowBytes = (w * 3 + 3) & ~3;
  const size_t pixOff = (size_t)(14 + 40);
  for (int y = h - 1; y >= 0; y--) {
    for (int x = 0; x < w; x++) {
      const bool in = (x >= w / 8 && x < w - w / 8 && y >= h / 8 && y < h - h / 8);
      if (!in) continue;
      size_t off = pixOff + (size_t)(h - 1 - y) * rowBytes + (size_t)x * 3;
      s[off] = (char)b;
      s[off + 1] = (char)g;
      s[off + 2] = (char)r;
    }
  }
  (void)bw; (void)bh;
  return s;
}

// forkText carries the production text state (initGfxHandler's white/size-1/
// TL datum + the free font); save/restore keeps one test's state from leaking
// into the next.
struct ForkTextGuard {
  ForkTextGuard() : saved(forkText) {
    forkText.setTextColor(TFT_WHITE);
    forkText.setTextSize(1);
    // drawSystemStats pins TL_DATUM every frame; normalize so a previous
    // test's leftover datum can't shift drawString placement.
    forkText.setTextDatum(TL_DATUM);
    forkText.setCursor(0, 0);
    forkText.setFreeFont(&Font5x7Fixed);
  }
  ~ForkTextGuard() { forkText = saved; }
private:
  ForkTextState saved;
};

// A REQUIRE failure mid-frame must not leak strip mode into later tests
// (same guard as test_lua_game_frame).
struct LuaRecGuard {
  ~LuaRecGuard() {
    setWorld3DStrip3D(false);
  }
};

void seedChromeFixtures(const std::filesystem::path& root) {
  const std::string icon = makeBlockBmp(16, 16, 255, 0, 0);
  for (const char* p : {"gfx/battery_low.bmp", "gfx/battery_half.bmp",
                        "gfx/battery_full.bmp", "gfx/battery_charging.bmp",
                        "gfx/wifi.bmp", "gfx/nowifi.bmp"}) {
    pepit_test::writeSdFile(root, p, icon);
  }
}

void seedRaceFixtures(const std::filesystem::path& root) {
  seedChromeFixtures(root);
  pepit_test::writeSdFile(root, "games/raceGame/gameconfig.ini",
                          "[game]\n"
                          "name=Turbo Racer Test\n"
                          "template=race\n"
                          "prefsNamespace=game-racer-test\n");
  // Player car set (mirrored/flipped variants reuse the same files).
  pepit_test::writeSdFile(root, "games/raceGame/gfx/car0_0_0.bmp", makeBlockBmp(32, 32, 255, 60, 60));
  pepit_test::writeSdFile(root, "games/raceGame/gfx/car0_0_1.bmp", makeBlockBmp(32, 32, 60, 255, 60));
  pepit_test::writeSdFile(root, "games/raceGame/gfx/car0_1_0.bmp", makeBlockBmp(32, 32, 60, 60, 255));
  pepit_test::writeSdFile(root, "games/raceGame/gfx/car0_1_1.bmp", makeBlockBmp(32, 32, 255, 255, 60));
  pepit_test::writeSdFile(root, "games/raceGame/gfx/car0_2_0.bmp", makeBlockBmp(32, 32, 255, 60, 255));
  pepit_test::writeSdFile(root, "games/raceGame/gfx/car0_2_1.bmp", makeBlockBmp(32, 32, 60, 255, 255));
  for (int i = 0; i < 4; i++) {
    const std::string n = std::to_string(i);
    pepit_test::writeSdFile(root, "games/raceGame/gfx/car" + n + "_top.bmp",
                            makeBlockBmp(32, 48, 120, 60 + i * 30, 200));
    pepit_test::writeSdFile(root, "games/raceGame/gfx/car" + n + "_0_0.bmp",
                            makeBlockBmp(32, 32, 200, 120 + i * 10, 40));
    pepit_test::writeSdFile(root, "games/raceGame/gfx/car" + n + "_0.75.bmp",
                            makeBlockBmp(32, 32, 40, 120 + i * 10, 200));
    pepit_test::writeSdFile(root, "games/raceGame/gfx/car" + n + "_0.5.bmp",
                            makeBlockBmp(32, 32, 120 + i * 10, 200, 40));
    pepit_test::writeSdFile(root, "games/raceGame/gfx/car" + n + "_0.25.bmp",
                            makeBlockBmp(32, 32, 200, 40, 120 + i * 10));
  }
  pepit_test::writeSdFile(root, "games/raceGame/gfx/wheel.bmp", makeBlockBmp(24, 24, 250, 250, 250));
  pepit_test::writeSdFile(root, "games/raceGame/gfx/nitroEffect.bmp", makeBmp(32, 160, 255, 160, 0));
  pepit_test::writeSdFile(root, "games/raceGame/gfx/nitroL.bmp", makeBlockBmp(20, 40, 80, 160, 255));
  pepit_test::writeSdFile(root, "games/raceGame/gfx/nitroS.bmp", makeBlockBmp(16, 16, 80, 160, 255));
}

void compare(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b,
             const char* what) {
  REQUIRE(a.size() == b.size());
  int diffs = 0;
  int firstX = -1, firstY = -1;
  uint16_t firstA = 0, firstB = 0;
  for (int y = 0; y < kH; y++) {
    for (int x = 0; x < kW; x++) {
      if (x >= 60 && x <= 135 && y >= 9 && y <= 20) continue;  // FPS text region
      if (a[(size_t)y * kW + x] != b[(size_t)y * kW + x]) {
        diffs++;
        if (firstX < 0) {
          firstX = x;
          firstY = y;
          firstA = a[(size_t)y * kW + x];
          firstB = b[(size_t)y * kW + x];
        }
      }
    }
  }
  std::string regions;  // Catch2 INFO evaluates lazily — keep it alive past the block
  {
    // Region summary: diff counts per 16-row band + x-extent per band.
    for (int band = 0; band < kH / 16; band++) {
      int count = 0, minX = kW, maxX = -1, minY = kH, maxY = -1;
      for (int y = band * 16; y < (band + 1) * 16; y++) {
        for (int x = 0; x < kW; x++) {
          if (a[(size_t)y * kW + x] != b[(size_t)y * kW + x]) {
            count++;
            if (x < minX) minX = x;
            if (x > maxX) maxX = x;
            if (y < minY) minY = y;
            if (y > maxY) maxY = y;
          }
        }
      }
      if (count) {
        char buf[64];
        snprintf(buf, sizeof(buf), " band%d:%d@(x%d-%d,y%d-%d)", band, count, minX, maxX, minY, maxY);
        regions += buf;
      }
    }
  }
  INFO(what << ": " << diffs << " diffs, first at (" << firstX << "," << firstY
            << ") a=0x" << std::hex << firstA << " b=0x" << firstB << std::dec);
  INFO("diff regions:" << regions);
  REQUIRE(diffs == 0);
}

bool blinkWindowOk(uint32_t m0, uint32_t m1) {
  return ((m0 >> 9) & 1) == ((m1 >> 9) & 1) && ((m0 >> 10) & 1) == ((m1 >> 10) & 1) &&
         ((m0 >> 12) & 1) == ((m1 >> 12) & 1);
}

// Pass B body: 0xCD-primer the panel, run the production display fn, verify
// the recorder strip present covered every pixel. Returns false when the
// blink window flipped between the passes (caller retries).
bool recordedPass(void (*drawFn)(), uint32_t m0, uint32_t m1,
                  const std::vector<uint16_t>& ref, const char* what) {
  if (!blinkWindowOk(m0, m1)) return false;
  int sentinelPixels = 0;
  for (size_t i = 0; i < (size_t)kW * kH; i++) {
    if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
  }
  INFO("sentinel pixels: " << sentinelPixels);
  REQUIRE(sentinelPixels == 0);
  compare(ref, std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
          what);
  return true;
}

void beginRecordedPass() {
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kW * kH * sizeof(uint16_t));
}

// Shared PEP-display HUD op sequence (drawPEPDisplayRecorded's HUD section):
// the helpers record their ops into the app recorder.
void recordPepHud(BlowData* bd) {
  drawProgressBar(&forkText, bd->currentlyBlowing ? (100 * (bd->ms - bd->blowStartMs) / bd->targetDurationMs) : 0, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y + 25, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  drawProgressBar(&forkText, bd->pressure, 10, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  forkText.setTextSize(2);
  forkText.setCursor(PRESSURE_BAR_X + 40, PRESSURE_BAR_Y - 14);
  printShaded(&forkText, String(bd->blowCount));
  forkText.setCursor(PRESSURE_BAR_X + 80, PRESSURE_BAR_Y - 14);
  printShaded(&forkText, String(bd->taskNumber) + "/" + String(bd->cycleNumber));
}

// The recorded frame replayed full-frame into ref — the reference for the
// strip present (single pass, no band clipping).
void replayFrameRef(std::vector<uint16_t>& ref) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::Target t = gfx2d::makeTarget(ref.data(), (int16_t)kW, (int16_t)kH);
  gfx2d::gfxReplay(rec, t, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);
}

}  // namespace

TEST_CASE("drawPEPDisplay recorded frame (race game, long blows) == full-frame replay",
          "[cpp-game][race][pep][parity]") {
  auto root = pepit_test::makeSdRoot("cpp_game_race");
  seedRaceFixtures(root);
  ForkTextGuard g;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  String err;
  initGames("/games/raceGame/", &err);
  REQUIRE(err.isEmpty());
  REQUIRE(!isLuaGame());
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;

  BlowData savedBlowData = blowData;
  blowData = BlowData{};
  blowData.taskType = PROFILE_TASK_TYPE_LONGBLOWS;
  blowData.pressure = 50;
  blowData.currentlyBlowing = false;
  blowData.blowCount = 1;
  blowData.totalBlowCount = 3;
  blowData.taskNumber = 1;
  blowData.cycleNumber = 1;
  blowData.totalTaskNumber = 2;
  blowData.totalCycleNumber = 2;
  blowData.ms = 12345;       // ms % 10000 = 2345: no random turn re-roll
  blowData.blowEndMs = 11345; // animTime 1000: enemy car at road row 100
  blowData.lastBlowStatus = NEW_BLOW;
  blowData.fails = 0;

  // The road renderer carries per-call state: roadXOffset steps toward the
  // turn saturation on every drawRace call. Warm it up with uncaptured calls
  // until it saturates, so both passes see the identical road.
  {
    String gameErr;
    for (int i = 0; i < 40; i++) {
      drawLongBlowGame(&forkText, &blowData, &gameErr);
      REQUIRE(gameErr.isEmpty());
    }
  }

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
    String gameErr;
    drawLongBlowGame(&forkText, &blowData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    recordPepHud(&blowData);
    const uint32_t m0 = millis();
    doSystemTasks();
    std::vector<uint16_t> ref((size_t)kW * kH, 0);
    replayFrameRef(ref);

    beginRecordedPass();
    drawPEPDisplay();
    const uint32_t m1 = millis();
    compared = recordedPass(drawPEPDisplay, m0, m1, ref,
                            "full-frame replay vs recorded strip-present (race long)");
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawPEPDisplay recorded frame (race game, short blows) == full-frame replay",
          "[cpp-game][race][pep-short][parity]") {
  auto root = pepit_test::makeSdRoot("cpp_game_race_short");
  seedRaceFixtures(root);
  ForkTextGuard g;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  String err;
  initGames("/games/raceGame/", &err);
  REQUIRE(err.isEmpty());
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;

  BlowData savedBlowData = blowData;
  blowData = BlowData{};
  blowData.taskType = PROFILE_TASK_TYPE_SHORTBLOWS;
  blowData.pressure = 50;
  blowData.currentlyBlowing = false;
  blowData.blowCount = 2;
  blowData.totalBlowCount = 5;
  blowData.taskNumber = 1;
  blowData.cycleNumber = 1;
  blowData.totalTaskNumber = 2;
  blowData.totalCycleNumber = 2;
  blowData.ms = 12345;
  blowData.blowEndMs = 11845;  // animTime 500: pit-stop wheel motion
  blowData.lastBlowStatus = NEW_BLOW;
  blowData.fails = 0;

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
    String gameErr;
    drawShortBlowGame(&forkText, &blowData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    recordPepHud(&blowData);
    const uint32_t m0 = millis();
    doSystemTasks();
    std::vector<uint16_t> ref((size_t)kW * kH, 0);
    replayFrameRef(ref);

    beginRecordedPass();
    drawPEPDisplay();
    const uint32_t m1 = millis();
    compared = recordedPass(drawPEPDisplay, m0, m1, ref,
                            "full-frame replay vs recorded strip-present (race pitstop)");
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawTrampolineDisplay recorded frame (race game) == full-frame replay",
          "[cpp-game][race][trampoline][parity]") {
  auto root = pepit_test::makeSdRoot("cpp_game_race_tramp");
  seedRaceFixtures(root);
  ForkTextGuard g;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  String err;
  initGames("/games/raceGame/", &err);
  REQUIRE(err.isEmpty());
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;

  JumpData savedJumpData = jumpData;
  jumpData = JumpData{};
  jumpData.msLeft = 65000;
  jumpData.totalTime = 120000;
  jumpData.jumpCount = 250;  // 2 earned nitro bottles + the progress bottle
  jumpData.highscore = 42;
  jumpData.ms = 5000;

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
    String gameErr;
    drawTrampolineGame(&forkText, &jumpData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    drawProgressBar(&forkText, (100L * (jumpData.totalTime - jumpData.msLeft)) / jumpData.totalTime, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    const uint32_t m0 = millis();
    doSystemTasks();
    // Replay the recorded game + bar + chrome full-frame, then the count
    // label + timer as direct primitives: the display records them as single
    // L_BASELINE text ops, and the sequential print pieces must match those
    // ops pixel-for-pixel.
    std::vector<uint16_t> ref((size_t)kW * kH, 0);
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kW, (int16_t)kH);
    gfx2d::gfxReplay(rec, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);
    forkText.setTextSize(2);
    {
      gfx2d::TextStyle st;
      st.color = forkText.textcolor;
      st.bgColor = st.color;
      st.size = forkText.textsize;
      st.datum = forkText.textdatum;
      String countLabel = String(jumpData.jumpCount) + "/" + String(jumpData.highscore);
      gfx2d::gfxDrawString(refTarget, countLabel.c_str(),
                           PRESSURE_BAR_X + 20, PRESSURE_BAR_Y - 14, st);
    }
    forkText.setCursor(100, 5);
    forkText.setTextSize(3);
    int32_t secondsLeft = _max(0, jumpData.msLeft / 1000);
    // print() draws at the raw cursor ignoring datum and advances it by each
    // glyph's xAdvance (write()'s GFXFF branch — not textWidth's last-char
    // measure); L_BASELINE pieces at the advancing x mirror that.
    int32_t pieceX = 100;
    auto printPiece = [&](const char* s) {
      gfx2d::TextStyle st;
      st.color = forkText.textcolor;
      st.bgColor = st.color;
      st.size = 3;
      st.datum = L_BASELINE;
      gfx2d::gfxDrawString(refTarget, s, pieceX, 5, st);
      int32_t adv = 0;
      for (const char* p = s; *p; ++p) {
        adv += Font5x7Fixed.glyph[(uint8_t)*p - Font5x7Fixed.first].xAdvance;
      }
      pieceX += adv * 3;
    };
    printPiece(String(secondsLeft / 60).c_str());
    printPiece(":");
    if ((secondsLeft % 60) < 10) {
      printPiece("0");
    }
    printPiece(String(secondsLeft % 60).c_str());

    beginRecordedPass();
    drawTrampolineDisplay();
    const uint32_t m1 = millis();
    compared = recordedPass(drawTrampolineDisplay, m0, m1, ref,
                            "full-frame replay vs recorded strip-present (race nitro)");
  }
  REQUIRE(compared);

  jumpData = savedJumpData;
  systemConfig.devServer = savedDevServer;
}