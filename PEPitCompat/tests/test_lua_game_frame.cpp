/*
 * PEPitCompat — whole-frame parity for the 3D-coupled physio displays (Lua
 * game path, strip-streaming step 3).
 *
 * The physio displays now branch on the game template: a Lua game renders a
 * recorder-only whole frame (the game's 2D records itself, RenderWorld defers
 * the 3D strip loop, the HUD + chrome record OVER, blitWorld3DFrame3D
 * composites and presents per strip); a C++ template keeps the legacy
 * direct-draw path. These tests drive the real display functions with a Lua
 * game and compare the strip-presented panel buffer against the legacy frame
 * replicated on the sprite (immediate script draws + fork HUD + fork chrome —
 * exactly what the legacy present pushes).
 *
 * The script sets its own text state every frame (the recorder-only chrome
 * mutates no fork state, so inheritance across frames could diverge) and
 * leaves a non-default datum + OVER-layer text behind, which the HUD text
 * ops snapshot — that is what the parity check exercises.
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

extern DISPLAY_T* luaFramebuffer;  // not in gameLua.h; test_lua_recorder does the same

namespace {

constexpr int kW = 320;
constexpr int kH = 240;

// Minimal 24-bit BMP fixture (same format as test_system_stats' icons):
// black background + red center block.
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
      const bool red = (x >= w / 4 && x < w - w / 4 && y >= h / 4 && y < h - h / 4);
      s.push_back(red ? (char)0 : (char)0);     // B
      s.push_back(red ? (char)0 : (char)0);     // G
      s.push_back(red ? (char)255 : (char)0);  // R
    }
    for (int p = w * 3; p < rowBytes; p++) s.push_back((char)0);
  }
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
  }
  ~SprGuard() { spr.deleteSprite(); }
};

struct ChromeFlagGuard {
  ~ChromeFlagGuard() { gfxChromeRecord3D = false; }
};

// A REQUIRE failure mid-frame must not leak the recorder flag/strip mode into
// later tests (luaGfxRecorderEnable early-returns when the flag already
// matches, so a leaked true would skip the next test's attach path).
struct LuaRecGuard {
  ~LuaRecGuard() {
    luaGfxRecorderEnable(false);
    setWorld3DStrip3D(false);
  }
};

// The game script: clears, shapes UNDER RenderWorld, text UNDER, then text
// OVER; it sets its own text state and leaves a non-default datum behind.
const char* kGameScript =
    "FillSprite(0x0000)\n"
    "FillRect(10, 30, 100, 60, 0xF800)\n"
    "DrawRect(120, 30, 80, 50, 0x07E0)\n"
    "DrawCircle(250, 60, 25, 0x001F)\n"
    "FillCircle(60, 150, 20, 0xFFE0)\n"
    "DrawLine(10, 200, 150, 120, 0x001F)\n"
    "SetTextColor(0x001F)\n"
    "SetTextSize(2)\n"
    "SetTextDatum(4)\n"
    "DrawString(\"GAME\", 20, 110)\n"
    "RenderWorld()\n"
    "SetTextColor(0xFFFF)\n"
    "SetTextSize(1)\n"
    "SetTextDatum(4)\n"
    "DrawString(\"post\", 200, 110)\n";

void seedFixtures(const std::filesystem::path& root) {
  const std::string icon = makeIconBmp(16, 16);
  for (const char* p : {"gfx/battery_low.bmp", "gfx/battery_half.bmp",
                        "gfx/battery_full.bmp", "gfx/battery_charging.bmp",
                        "gfx/wifi.bmp", "gfx/nowifi.bmp",
                        "gfx/inhale.bmp", "gfx/exhale.bmp"}) {
    pepit_test::writeSdFile(root, p, icon);
  }
  pepit_test::writeSdFile(root, "games/testgame/gameconfig.ini",
                          "[game]\n"
                          "name=Test Game\n"
                          "template=lua\n"
                          "prefsNamespace=game-test\n"
                          "inhalationPepScriptPath=scripts/pep.lua\n"
                          "trampolineScriptPath=scripts/tramp.lua\n");
  pepit_test::writeSdFile(root, "games/testgame/init.lua", "\n");
  pepit_test::writeSdFile(root, "games/testgame/scripts/pep.lua", kGameScript);
  pepit_test::writeSdFile(root, "games/testgame/scripts/tramp.lua", kGameScript);
}

void compare(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b,
             const char* what) {
  REQUIRE(a.size() == b.size());
  int diffs = 0;
  int firstX = -1, firstY = -1;
  for (int y = 0; y < kH; y++) {
    for (int x = 0; x < kW; x++) {
      if (x >= 60 && x <= 135 && y >= 9 && y <= 20) continue;  // FPS text region
      if (a[(size_t)y * kW + x] != b[(size_t)y * kW + x]) {
        diffs++;
        if (firstX < 0) {
          firstX = x;
          firstY = y;
        }
      }
    }
  }
  INFO(what << ": " << diffs << " diffs, first at (" << firstX << "," << firstY
            << ")");
  REQUIRE(diffs == 0);
}

bool blinkWindowOk(uint32_t m0, uint32_t m1) {
  return ((m0 >> 9) & 1) == ((m1 >> 9) & 1) && ((m0 >> 10) & 1) == ((m1 >> 10) & 1) &&
         ((m0 >> 12) & 1) == ((m1 >> 12) & 1);
}

}  // namespace

TEST_CASE("drawPEPDisplay recorded frame (Lua game) == legacy direct frame",
          "[lua-game][pep][parity]") {
  auto root = pepit_test::makeSdRoot("lua_game_pep");
  seedFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  // Earlier tests may have left luaDisplay bound to a since-destroyed sprite;
  // bind it to the global spr (drawXXXGame_lua only binds when it is null).
  luaDisplay = &spr;
  luaFramebuffer = &spr;
  String err;
  initGames("/games/testgame/", &err);
  REQUIRE(err.isEmpty());
  REQUIRE(isLuaGame());
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;

  // INHALATIONPEP session: icons + Fertig box + the full HUD.
  BlowData savedBlowData = blowData;
  blowData = BlowData{};
  blowData.taskType = PROFILE_TASK_TYPE_INHALATIONPEP;
  blowData.pressure = 50;
  blowData.targetPressure = 100;
  blowData.currentlyBlowing = false;
  blowData.blowCount = 3;
  blowData.totalBlowCount = 3;  // blowCount >= total => Fertig box
  blowData.taskNumber = 1;
  blowData.cycleNumber = 1;
  blowData.totalTaskNumber = 2;
  blowData.totalCycleNumber = 2;
  blowData.negativePressure = true;  // inhale icon

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Pass A: the legacy frame replicated on the sprite — immediate script
    // draws + fork HUD + fork chrome; its pixels are what the legacy present
    // pushes to the panel.
    spr.fillSprite(TFT_BLACK);
    luaGfxRecorderEnable(false);
    String gameErr;
    drawInhalationBlowGame(&spr, &blowData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    drawProgressBar(&spr, blowData.currentlyBlowing ? (100 * (blowData.ms - blowData.blowStartMs) / blowData.targetDurationMs) : 0, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y + 25, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    drawProgressBar(&spr, blowData.pressure, 10, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    spr.setTextSize(2);
    spr.setCursor(PRESSURE_BAR_X + 40, PRESSURE_BAR_Y - 14);
    printShaded(&spr, String(blowData.blowCount));
    spr.setCursor(PRESSURE_BAR_X + 80, PRESSURE_BAR_Y - 14);
    printShaded(&spr, String(blowData.taskNumber) + "/" + String(blowData.cycleNumber));
    {
      TFT_eSprite icon(&tft);
      loadBmp(&icon, "/gfx/inhale.bmp");
      icon.pushToSprite(&spr, PRESSURE_BAR_X + PRESSURE_BAR_WIDTH - 32, PRESSURE_BAR_Y - 32, 0xf81f);
      icon.deleteSprite();
    }
    spr.fillRect(240, 210, 80, 30, TFT_BLUE);
    spr.drawString("Fertig", 255, 220);
    const uint32_t m0 = millis();
    doSystemTasks();
    std::vector<uint16_t> ref((size_t)kW * kH);
    REQUIRE(spr.getPointer() != nullptr);
    std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

    // Pass B: the real production function — Lua template => recorder-only
    // whole frame, strip-presented into the panel buffer. The sentinel proves
    // the panel came from the recorder's strip present: an empty recorder
    // would fall back to pushing spr, which still holds the sentinel.
    spr.fillSprite(0x1234);
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kW * kH * sizeof(uint16_t));
    drawPEPDisplay();
    const uint32_t m1 = millis();

    // The chrome reads millis() directly; a blink/page boundary between the
    // two frames would differ legitimately — retry instead of flaking.
    if (!blinkWindowOk(m0, m1)) continue;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) {
      if (sdl_tft_buffer[i] == 0x1234) sentinelPixels++;
    }
    INFO("sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    compare(ref, std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
            "legacy frame vs recorded strip-present");
    compared = true;
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawTrampolineDisplay recorded frame (Lua game) == legacy direct frame",
          "[lua-game][trampoline][parity]") {
  auto root = pepit_test::makeSdRoot("lua_game_tramp");
  seedFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  luaDisplay = &spr;
  luaFramebuffer = &spr;
  String err;
  initGames("/games/testgame/", &err);
  REQUIRE(err.isEmpty());
  REQUIRE(isLuaGame());
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;

  // 1:05 left of 2:00, mid-session jump count.
  JumpData savedJumpData = jumpData;
  jumpData = JumpData{};
  jumpData.msLeft = 65000;
  jumpData.totalTime = 120000;
  jumpData.jumpCount = 7;
  jumpData.highscore = 42;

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
    std::vector<uint16_t> ref((size_t)kW * kH);
    REQUIRE(spr.getPointer() != nullptr);
    std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

    // Sentinel: an empty recorder would fall back to pushing spr (see the PEP
    // test); the panel must come from the recorder's strip present.
    spr.fillSprite(0x1234);
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kW * kH * sizeof(uint16_t));
    drawTrampolineDisplay();
    const uint32_t m1 = millis();

    if (!blinkWindowOk(m0, m1)) continue;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) {
      if (sdl_tft_buffer[i] == 0x1234) sentinelPixels++;
    }
    INFO("sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    compare(ref, std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
            "legacy frame vs recorded strip-present");
    compared = true;
  }
  REQUIRE(compared);

  jumpData = savedJumpData;
  systemConfig.devServer = savedDevServer;
}