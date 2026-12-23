/*
 * PEPitCompat — whole-frame parity for the C++ game templates (monster /
 * race) through the physio displays (strip-streaming step 3).
 *
 * The C++ renderers draw dual-mode on gfxChromeRecord3D: the recorded path
 * emits gfx2d ops (sprite blits from the gfx2d slot mirrors, primitives,
 * text with live fork-state snapshots), the legacy path draws on spr as
 * before. With every template recording, the displays no longer branch on
 * the game template — these tests drive the real display functions with a
 * monster/race game and compare the strip-presented panel buffer against
 * the legacy frame replicated on the sprite.
 *
 * A sentinel fill proves the panel came from the recorder's strip present
 * (an empty recorder would fall back to pushing spr, which still holds the
 * sentinel). Racing's road renderer carries per-call state (roadXOffset
 * steps toward the turn saturation), so the long-blow test warms the state
 * up with uncaptured calls until both passes see the same road.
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

struct SprGuard {
  SprGuard() {
    spr.setColorDepth(16);
    spr.createSprite(320, 240, 2);
    spr.frameBuffer(1);
    spr.fillSprite(TFT_BLACK);
    spr.setFreeFont(&Font5x7Fixed);
    spr.setTextColor(TFT_WHITE);
    spr.setTextSize(1);
    // createSprite does not reset the text datum; normalize to the production
    // steady state (drawSystemStats pins TL_DATUM every frame) so a previous
    // test's leftover datum can't shift drawString placement.
    spr.setTextDatum(TL_DATUM);
  }
  ~SprGuard() { spr.deleteSprite(); }
};

struct ChromeFlagGuard {
  ~ChromeFlagGuard() { gfxChromeRecord3D = false; }
};

// A REQUIRE failure mid-frame must not leak the recorder flag/strip mode into
// later tests (same guard as test_lua_game_frame).
struct LuaRecGuard {
  ~LuaRecGuard() {
    luaGfxRecorderEnable(false);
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

void seedMonsterFixtures(const std::filesystem::path& root) {
  seedChromeFixtures(root);
  pepit_test::writeSdFile(root, "games/monsterGame/gameconfig.ini",
                          "[game]\n"
                          "name=Monster Catcher Test\n"
                          "template=monster\n"
                          "prefsNamespace=monster-test\n"
                          "maxMonsterCount=2\n"
                          "monsterCount=1\n"
                          "\n"
                          "[monster_1]\n"
                          "name=Testling\n"
                          "imagePath=gfx/monsters/monster_1\n"
                          "basicMonster=True\n"
                          "safariRarity=1\n"
                          "attackIdentifier=scratch\n"
                          "\n"
                          "[attack_scratch]\n"
                          "animFrames=2\n"
                          "imagePath=gfx/attacks/scratch.bmp\n"
                          "attackFunction=scratch\n"
                          "\n"
                          "[attack_catch_ball]\n"
                          "animFrames=2\n"
                          "imagePath=gfx/attacks/catch_ball.bmp\n"
                          "attackFunction=catch\n"
                          "\n"
                          "[attack_rareCandy]\n"
                          "animFrames=1\n"
                          "imagePath=gfx/attacks/rareCandy.bmp\n"
                          "attackFunction=rareCandy\n");
  // Player/enemy anims: 2 frames of 64 stacked; back: 1 frame; trainer: 4
  // frames of 64 (loadBmpAnim splits the height by the frame count).
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/monsters/monster_1/anim_front.bmp",
                          makeBmp(64, 128, 210, 130, 50));
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/monsters/monster_1/back.bmp",
                          makeBmp(64, 64, 180, 100, 40));
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/trainer/brendan.bmp",
                          makeBmp(64, 256, 70, 170, 70));
  // Attack sprites: keyed blips — black background + colored block.
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/attacks/scratch.bmp",
                          makeBlockBmp(32, 64, 230, 230, 60));
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/attacks/catch_ball.bmp",
                          makeBlockBmp(32, 64, 240, 240, 240));
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/attacks/rareCandy.bmp",
                          makeBlockBmp(32, 32, 240, 120, 240));
  // Safari bushes at the sizes initGames creates the sprites with.
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/safari/Bush1_1.bmp",
                          makeBlockBmp(124, 96, 40, 160, 40));
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/safari/Bush1_2.bmp",
                          makeBlockBmp(104, 75, 40, 160, 40));
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/safari/Bush1_3.bmp",
                          makeBlockBmp(75, 58, 40, 160, 40));
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/safari/Bush1_4.bmp",
                          makeBlockBmp(59, 40, 40, 160, 40));
  pepit_test::writeSdFile(root, "games/monsterGame/gfx/interface/ball_caught_indicator.bmp",
                          makeBlockBmp(7, 7, 255, 80, 80));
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

std::vector<uint16_t> grabSpr() {
  std::vector<uint16_t> ref((size_t)kW * kH);
  REQUIRE(spr.getPointer() != nullptr);
  std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));
  return ref;
}

// Pass B body: sentinel-fill spr, run the production display fn, verify the
// panel came from the recorder strip present. Returns false when the blink
// window flipped between the passes (caller retries).
bool recordedPass(void (*drawFn)(), uint32_t m0, uint32_t m1,
                  const std::vector<uint16_t>& ref, const char* what) {
  if (!blinkWindowOk(m0, m1)) return false;
  int sentinelPixels = 0;
  for (size_t i = 0; i < (size_t)kW * kH; i++) {
    if (sdl_tft_buffer[i] == 0x1234) sentinelPixels++;
  }
  INFO("sentinel pixels: " << sentinelPixels);
  REQUIRE(sentinelPixels == 0);
  compare(ref, std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
          what);
  return true;
}

void beginRecordedPass() {
  spr.fillSprite(0x1234);
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kW * kH * sizeof(uint16_t));
}

// Shared PEP-display HUD replication (drawPEPDisplayLegacy's HUD section).
void legacyPepHud(BlowData* bd) {
  drawProgressBar(&spr, bd->currentlyBlowing ? (100 * (bd->ms - bd->blowStartMs) / bd->targetDurationMs) : 0, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y + 25, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  drawProgressBar(&spr, bd->pressure, 10, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  spr.setTextSize(2);
  spr.setCursor(PRESSURE_BAR_X + 40, PRESSURE_BAR_Y - 14);
  printShaded(&spr, String(bd->blowCount));
  spr.setCursor(PRESSURE_BAR_X + 80, PRESSURE_BAR_Y - 14);
  printShaded(&spr, String(bd->taskNumber) + "/" + String(bd->cycleNumber));
}

}  // namespace

TEST_CASE("drawPEPDisplay recorded frame (monster game, long blows) == legacy direct frame",
          "[cpp-game][monster][pep][parity]") {
  auto root = pepit_test::makeSdRoot("cpp_game_monster");
  seedMonsterFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  String err;
  initGames("/games/monsterGame/", &err);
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
  blowData.ms = 12345;
  blowData.blowEndMs = 12000;  // animTime 345: mid-scratch animation
  blowData.lastBlowStatus = 0;
  blowData.fails = 0;

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Pass A: the legacy frame replicated on the sprite — the game draws
    // direct-on-spr + fork HUD + fork chrome; its pixels are what the legacy
    // present pushes to the panel.
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    String gameErr;
    drawLongBlowGame(&spr, &blowData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    legacyPepHud(&blowData);
    const uint32_t m0 = millis();
    doSystemTasks();
    const std::vector<uint16_t> ref = grabSpr();

    beginRecordedPass();
    drawPEPDisplay();
    const uint32_t m1 = millis();
    compared = recordedPass(drawPEPDisplay, m0, m1, ref,
                            "legacy frame vs recorded strip-present (monster long)");
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawPEPDisplay recorded frame (monster game, short blows) == legacy direct frame",
          "[cpp-game][monster][pep-short][parity]") {
  auto root = pepit_test::makeSdRoot("cpp_game_monster_short");
  seedMonsterFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  String err;
  initGames("/games/monsterGame/", &err);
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
  blowData.blowCount = 1;
  blowData.totalBlowCount = 3;
  blowData.taskNumber = 1;
  blowData.cycleNumber = 1;
  blowData.totalTaskNumber = 2;
  blowData.totalCycleNumber = 2;
  blowData.ms = 12345;
  blowData.blowEndMs = 12045;  // animTime 300: catch-ball windup + trainer frame 3
  blowData.lastBlowStatus = 0;
  blowData.fails = 0;

  // Warm-up: the short-blow game reads player/enemy data that the long-blow
  // game loads in production; one uncaptured long-blow call populates it
  // (enemy basic => the catch default, no MissingNo path).
  {
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    BlowData warm = blowData;
    warm.taskType = PROFILE_TASK_TYPE_LONGBLOWS;
    String gameErr;
    drawLongBlowGame(&spr, &warm, &gameErr);
    REQUIRE(gameErr.isEmpty());
  }

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    String gameErr;
    drawShortBlowGame(&spr, &blowData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    legacyPepHud(&blowData);
    const uint32_t m0 = millis();
    doSystemTasks();
    const std::vector<uint16_t> ref = grabSpr();

    beginRecordedPass();
    drawPEPDisplay();
    const uint32_t m1 = millis();
    compared = recordedPass(drawPEPDisplay, m0, m1, ref,
                            "legacy frame vs recorded strip-present (monster short)");
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawTrampolineDisplay recorded frame (monster game) == legacy direct frame",
          "[cpp-game][monster][trampoline][parity]") {
  auto root = pepit_test::makeSdRoot("cpp_game_monster_tramp");
  seedMonsterFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  String err;
  initGames("/games/monsterGame/", &err);
  REQUIRE(err.isEmpty());
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;

  JumpData savedJumpData = jumpData;
  jumpData = JumpData{};
  jumpData.msLeft = 65000;
  jumpData.totalTime = 120000;
  jumpData.jumpCount = 7;
  jumpData.highscore = 42;
  jumpData.ms = 5000;

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Frame 1: mid-session — bushes loaded + blitted, HUD bar/count/timer.
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    String gameErr;
    drawTrampolineGame(&spr, &jumpData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    drawProgressBar(&spr, (100L * (jumpData.totalTime - jumpData.msLeft)) / jumpData.totalTime, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    spr.setTextSize(2);
    spr.drawString(String(jumpData.jumpCount) + "/" + String(jumpData.highscore), PRESSURE_BAR_X + 20, PRESSURE_BAR_Y - 14);
    spr.setCursor(100, 5);
    spr.setTextSize(3);
    int32_t secondsLeft = _max(0, jumpData.msLeft / 1000);
    spr.print(secondsLeft / 60);
    spr.print(":");
    if ((secondsLeft % 60) < 10) {
      spr.print("0");
    }
    spr.print(secondsLeft % 60);
    const uint32_t m0 = millis();
    doSystemTasks();
    const std::vector<uint16_t> ref = grabSpr();

    beginRecordedPass();
    drawTrampolineDisplay();
    const uint32_t m1 = millis();
    compared = recordedPass(drawTrampolineDisplay, m0, m1, ref,
                            "legacy frame vs recorded strip-present (monster safari)");
    if (!compared) continue;

    // Frame 2: the win frame — safari monster loaded once, then the centered
    // player blit only (msLeft < 0 skips the HUD).
    jumpData.msLeft = -1000;
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    drawTrampolineGame(&spr, &jumpData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    const uint32_t m2 = millis();
    doSystemTasks();
    const std::vector<uint16_t> refWin = grabSpr();

    beginRecordedPass();
    drawTrampolineDisplay();
    const uint32_t m3 = millis();
    compared = recordedPass(drawTrampolineDisplay, m2, m3, refWin,
                            "legacy frame vs recorded strip-present (monster safari win)");
  }
  REQUIRE(compared);

  jumpData = savedJumpData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawPEPDisplay recorded frame (race game, long blows) == legacy direct frame",
          "[cpp-game][race][pep][parity]") {
  auto root = pepit_test::makeSdRoot("cpp_game_race");
  seedRaceFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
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
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    String gameErr;
    for (int i = 0; i < 40; i++) {
      drawLongBlowGame(&spr, &blowData, &gameErr);
      REQUIRE(gameErr.isEmpty());
    }
  }

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    String gameErr;
    drawLongBlowGame(&spr, &blowData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    legacyPepHud(&blowData);
    const uint32_t m0 = millis();
    doSystemTasks();
    const std::vector<uint16_t> ref = grabSpr();

    beginRecordedPass();
    drawPEPDisplay();
    const uint32_t m1 = millis();
    compared = recordedPass(drawPEPDisplay, m0, m1, ref,
                            "legacy frame vs recorded strip-present (race long)");
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawPEPDisplay recorded frame (race game, short blows) == legacy direct frame",
          "[cpp-game][race][pep-short][parity]") {
  auto root = pepit_test::makeSdRoot("cpp_game_race_short");
  seedRaceFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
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
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    String gameErr;
    drawShortBlowGame(&spr, &blowData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    legacyPepHud(&blowData);
    const uint32_t m0 = millis();
    doSystemTasks();
    const std::vector<uint16_t> ref = grabSpr();

    beginRecordedPass();
    drawPEPDisplay();
    const uint32_t m1 = millis();
    compared = recordedPass(drawPEPDisplay, m0, m1, ref,
                            "legacy frame vs recorded strip-present (race pitstop)");
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawTrampolineDisplay recorded frame (race game) == legacy direct frame",
          "[cpp-game][race][trampoline][parity]") {
  auto root = pepit_test::makeSdRoot("cpp_game_race_tramp");
  seedRaceFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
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
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    String gameErr;
    drawTrampolineGame(&spr, &jumpData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    drawProgressBar(&spr, (100L * (jumpData.totalTime - jumpData.msLeft)) / jumpData.totalTime, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    spr.setTextSize(2);
    spr.drawString(String(jumpData.jumpCount) + "/" + String(jumpData.highscore), PRESSURE_BAR_X + 20, PRESSURE_BAR_Y - 14);
    spr.setCursor(100, 5);
    spr.setTextSize(3);
    int32_t secondsLeft = _max(0, jumpData.msLeft / 1000);
    spr.print(secondsLeft / 60);
    spr.print(":");
    if ((secondsLeft % 60) < 10) {
      spr.print("0");
    }
    spr.print(secondsLeft % 60);
    const uint32_t m0 = millis();
    doSystemTasks();
    const std::vector<uint16_t> ref = grabSpr();

    beginRecordedPass();
    drawTrampolineDisplay();
    const uint32_t m1 = millis();
    compared = recordedPass(drawTrampolineDisplay, m0, m1, ref,
                            "legacy frame vs recorded strip-present (race nitro)");
  }
  REQUIRE(compared);

  jumpData = savedJumpData;
  systemConfig.devServer = savedDevServer;
}