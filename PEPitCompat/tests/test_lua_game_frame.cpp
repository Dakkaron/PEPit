/*
 * PEPitCompat — whole-frame parity for the 3D-coupled physio displays (Lua
 * game path, strip-streaming step 3, Step 5b always-on).
 *
 * A Lua game renders a recorder-only whole frame (the game's 2D records
 * itself — the wrappers are always-on since step 4 — RenderWorld defers the
 * 3D strip loop, the HUD + chrome record OVER, blitWorld3DFrame3D composites
 * and presents per strip). These tests drive the real display functions with
 * a Lua game and compare the strip-presented panel buffer against the same
 * recorded content replayed full-frame on the sprite (plus the raw fork
 * primitives the tests keep as independent references: the PEP inhale icon +
 * Fertig box, the trampoline count label + timer print pieces).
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

extern ForkTextState* luaFramebuffer;  // not in gameLua.h; test_lua_recorder does the same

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

// forkText carries the production text state (initGfxHandler's white/size-1
// datum + the free font); save/restore keeps one test's state from leaking
// into the next.
struct ForkTextGuard {
  ForkTextGuard() : saved(forkText) {
    forkText.setTextColor(TFT_WHITE);
    forkText.setTextSize(1);
    forkText.setTextDatum(TL_DATUM);
    forkText.setCursor(0, 0);
    forkText.setFreeFont(&Font5x7Fixed);
  }
  ~ForkTextGuard() { forkText = saved; }
private:
  ForkTextState saved;
};

// A REQUIRE failure mid-frame must not leak strip mode into later tests.
struct LuaRecGuard {
  ~LuaRecGuard() {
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

// The progression-menu script: stateless (identical frame every run, so the
// fork pass and the recorded pass draw the same content in one shared Lua
// state). It exercises the recorded text path — size/color/datum are set per
// call and snapshotted by gfxRecText — including a centered size>1 string
// (the gfx2d cwidth-scaling centering case) and the primitives. It never calls
// CloseProgressionMenu, so displayProgressionMenu returns true (still running).
const char* kProgMenuScript =
    "SetTextSize(2)\n"
    "DrawString(\"Progression\", 10, 40)\n"
    "FillRect(20, 70, 120, 40, 0xF800)\n"
    "DrawRect(160, 70, 100, 40, 0x07E0)\n"
    "FillCircle(60, 160, 25, 0x001F)\n"
    "DrawCircle(150, 160, 25, 0xFFE0)\n"
    "DrawLine(200, 140, 300, 200, 0x001F)\n"
    "DrawFastHLine(20, 210, 150, 0xFFFF)\n"
    "DrawFastVLine(180, 130, 60, 0xFFFF)\n"
    "SetTextColor(0x001F)\n"
    "SetTextSize(1)\n"
    "SetTextDatum(4)\n"
    "DrawString(\"mid\", 60, 160)\n"
    "SetTextColor(0xFFFF)\n"
    "SetTextSize(2)\n"
    "SetTextDatum(4)\n"
    "DrawString(\"CTR\", 100, 100)\n"
    "SetTextDatum(0)\n"
    "SetTextSize(3)\n"
    "DrawString(\"3\", 250, 45)\n"
    "FillRect(240, 200, 80, 40, 0x001F)\n"
    "SetTextSize(2)\n"
    "DrawString(\"Fertig\", 255, 215)\n";

// The win-screen script: stateless (identical frame every run). It exercises
// the recorded text path including a centered size>1 title (datum 1, the
// gfx2d cwidth-scaling case) and shapes; it never calls CloseWinScreen, so
// displayWinScreen returns true (still running). Content stays at y>=30 so it
// does not overlap the chrome status bar (the parity frame is win-screen +
// chrome with no shared pixels).
const char* kWinScreenScript =
    "SetTextSize(3)\n"
    "SetTextDatum(1)\n"
    "DrawString(\"1. Platz\", 160, 30)\n"
    "SetTextSize(2)\n"
    "SetTextDatum(0)\n"
    "DrawString(\"Preisgeld:\", 10, 200)\n"
    "DrawString(\"50 EUR\", 110, 200)\n"
    "DrawRect(200, 60, 90, 40, 0x07E0)\n"
    "FillRect(240, 200, 80, 40, 0x001F)\n";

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
                          "inhalationScriptPath=scripts/inhal.lua\n"
                          "inhalationPepScriptPath=scripts/pep.lua\n"
                          "trampolineScriptPath=scripts/tramp.lua\n");
  pepit_test::writeSdFile(root, "games/testgame/init.lua", "\n");
  pepit_test::writeSdFile(root, "games/testgame/scripts/pep.lua", kGameScript);
  pepit_test::writeSdFile(root, "games/testgame/scripts/tramp.lua", kGameScript);
  pepit_test::writeSdFile(root, "games/testgame/scripts/inhal.lua", kGameScript);
}

// Progression-menu fixture: a lua-template game whose config points at a
// progression-menu script (the live displayProgressionMenu_lua path).
void seedProgMenuFixtures(const std::filesystem::path& root) {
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
                          "progressionMenuScriptPath=scripts/progressionMenu.lua\n");
  pepit_test::writeSdFile(root, "games/testgame/init.lua", "\n");
  pepit_test::writeSdFile(root, "games/testgame/scripts/progressionMenu.lua",
                          kProgMenuScript);
}

// Win-screen fixture: a lua-template game whose config points at a win-screen
// script (the live displayWinScreen_lua path).
void seedWinScreenFixtures(const std::filesystem::path& root) {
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
                          "winScreenScriptPath=scripts/winScreen.lua\n");
  pepit_test::writeSdFile(root, "games/testgame/init.lua", "\n");
  pepit_test::writeSdFile(root, "games/testgame/scripts/winScreen.lua",
                          kWinScreenScript);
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

TEST_CASE("drawPEPDisplay recorded frame (Lua game) == full-frame replay",
          "[lua-game][pep][parity]") {
  auto root = pepit_test::makeSdRoot("lua_game_pep");
  seedFixtures(root);
  ForkTextGuard g;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  // Earlier tests may have left luaDisplay bound to a since-destroyed sprite;
  // bind it to the fork text state (drawXXXGame_lua only binds when null).
  luaDisplay = &forkText;
  luaFramebuffer = &forkText;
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
    // Pass A: the frame replicated in a vector — the Lua game and the HUD
    // helpers record (always-on), so their ops plus the chrome doSystemTasks
    // records replay full-frame; the raw icon/Fertig references draw over it.
    // Its pixels are what the recorded present must reproduce.
    String gameErr;
    drawInhalationBlowGame(&forkText, &blowData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    gfx2d::Gfx2DRecorder& recA = gfx2d::gfx2dAppRecorder();
    REQUIRE(recA.pool != nullptr);
    REQUIRE(recA.cmdCount > 0);
    drawProgressBar(&forkText, blowData.currentlyBlowing ? (100 * (blowData.ms - blowData.blowStartMs) / blowData.targetDurationMs) : 0, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y + 25, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    drawProgressBar(&forkText, blowData.pressure, 10, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    forkText.setTextSize(2);
    forkText.setCursor(PRESSURE_BAR_X + 40, PRESSURE_BAR_Y - 14);
    printShaded(&forkText, String(blowData.blowCount));
    forkText.setCursor(PRESSURE_BAR_X + 80, PRESSURE_BAR_Y - 14);
    printShaded(&forkText, String(blowData.taskNumber) + "/" + String(blowData.cycleNumber));
    // doSystemTasks below resets the datum; the recorded Fertig op snapshots
    // the script's datum + size 2, so the raw reference must restore them.
    const uint8_t fertigDatum = forkText.getTextDatum();
    const uint32_t m0 = millis();
    doSystemTasks();
    std::vector<uint16_t> ref((size_t)kW * kH, 0);
    gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kW, (int16_t)kH);
    gfx2d::gfxReplay(recA, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);
    {
      // The inhale icon: gfx2d slot mirror of the fork loadBmp + keyed
      // pushToSprite (0xf81f key applied at blit time).
      const int32_t iconSlot = gfx2d::gfxSpriteFindFree();
      REQUIRE(iconSlot >= 0);
      REQUIRE(gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(iconSlot), "/gfx/inhale.bmp", 0, 0x0000));
      gfx2d::gfxBlitSprite(refTarget, gfx2d::gfxSpriteAt(iconSlot),
                           PRESSURE_BAR_X + PRESSURE_BAR_WIDTH - 32, PRESSURE_BAR_Y - 32,
                           0xf81f, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
    }
    {
      gfx2d::TextStyle st;
      st.color = forkText.textcolor;
      st.bgColor = st.color;
      st.size = 2;
      st.datum = fertigDatum;
      gfx2d::fillRect(refTarget, 240, 210, 80, 30, TFT_BLUE);
      gfx2d::gfxDrawString(refTarget, "Fertig", 255, 220, st);
    }

    // Pass B: the real production function — Lua template => recorder-only
    // whole frame, strip-presented into the panel buffer. The sentinel proves
    // the panel came from the recorder's strip present: an empty recorder
    // would present nothing, leaving the sentinel.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kW * kH * sizeof(uint16_t));
    drawPEPDisplay();
    const uint32_t m1 = millis();

    // The chrome reads millis() directly; a blink/page boundary between the
    // two frames would differ legitimately — retry instead of flaking.
    if (!blinkWindowOk(m0, m1)) continue;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    compare(ref, std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
            "full-frame replay vs recorded strip-present");
    compared = true;
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawTrampolineDisplay recorded frame (Lua game) == full-frame replay",
          "[lua-game][trampoline][parity]") {
  auto root = pepit_test::makeSdRoot("lua_game_tramp");
  seedFixtures(root);
  ForkTextGuard g;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  luaDisplay = &forkText;
  luaFramebuffer = &forkText;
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
    // Pass A: the frame replicated in a vector — the Lua game records (the
    // wrappers are always-on), and the progress bar + chrome record too;
    // their ops replay full-frame, then the count label + timer draw as raw
    // primitives (the display records them as single L_BASELINE text ops the
    // print pieces must match).
    String gameErr;
    drawTrampolineGame(&forkText, &jumpData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    gfx2d::Gfx2DRecorder& recA = gfx2d::gfx2dAppRecorder();
    REQUIRE(recA.pool != nullptr);
    REQUIRE(recA.cmdCount > 0);
    // doSystemTasks below resets the datum; the recorded count-label op
    // snapshots the script's datum, so the raw reference must restore it.
    const uint8_t labelDatum = forkText.getTextDatum();
    drawProgressBar(&forkText, (100L * (jumpData.totalTime - jumpData.msLeft)) / jumpData.totalTime, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    const uint32_t m0 = millis();
    doSystemTasks();
    std::vector<uint16_t> ref((size_t)kW * kH, 0);
    gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kW, (int16_t)kH);
    gfx2d::gfxReplay(recA, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);
    {
      gfx2d::TextStyle st;
      st.color = forkText.textcolor;
      st.bgColor = st.color;
      st.size = 2;
      st.datum = labelDatum;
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

    // Sentinel: the panel must come from the recorder's strip present.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kW * kH * sizeof(uint16_t));
    drawTrampolineDisplay();
    const uint32_t m1 = millis();

    if (!blinkWindowOk(m0, m1)) continue;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    compare(ref, std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
            "full-frame replay vs recorded strip-present");
    compared = true;
  }
  REQUIRE(compared);

  jumpData = savedJumpData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("drawInhalationDisplay recorded frame (Lua game) == full-frame replay",
          "[lua-game][inhalation][parity]") {
  // The pure-INHALATION display (not the PEP variant): game + both bars +
  // blowCount printShaded + the task-only cycle branch + chrome. Its glue
  // (op order, state snapshots) differs from drawPEPDisplayRecorded, so it
  // gets its own gate.
  auto root = pepit_test::makeSdRoot("lua_game_inhalation");
  seedFixtures(root);
  ForkTextGuard g;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  luaDisplay = &forkText;
  luaFramebuffer = &forkText;
  String err;
  initGames("/games/testgame/", &err);
  REQUIRE(err.isEmpty());
  REQUIRE(isLuaGame());
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;

  BlowData savedBlowData = blowData;
  blowData = BlowData{};
  blowData.taskType = PROFILE_TASK_TYPE_INHALATION;
  blowData.pressure = 50;
  blowData.targetPressure = 100;
  blowData.currentlyBlowing = false;
  blowData.blowCount = 2;
  blowData.totalBlowCount = 3;
  blowData.taskNumber = 1;
  blowData.totalTaskNumber = 2;   // task-number branch (no cycle suffix)
  blowData.cycleNumber = 1;
  blowData.totalCycleNumber = 1;

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Pass A: the frame replicated in a vector — the Lua game records (the
    // wrappers are always-on), the bars + printShaded pieces + chrome record
    // too; the whole thing replays full-frame as the reference.
    String gameErr;
    drawInhalationGame(&forkText, &blowData, &gameErr);
    REQUIRE(gameErr.isEmpty());
    gfx2d::Gfx2DRecorder& recA = gfx2d::gfx2dAppRecorder();
    REQUIRE(recA.pool != nullptr);
    REQUIRE(recA.cmdCount > 0);
    drawProgressBar(&forkText, 0, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y + 25, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    drawProgressBar(&forkText, blowData.pressure, 10, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    forkText.setTextSize(2);
    forkText.setCursor(PRESSURE_BAR_X + 40, PRESSURE_BAR_Y - 14);
    printShaded(&forkText, String(blowData.blowCount));
    forkText.setCursor(PRESSURE_BAR_X + 80, PRESSURE_BAR_Y - 14);
    printShaded(&forkText, String(blowData.taskNumber));
    const uint32_t m0 = millis();
    doSystemTasks();
    std::vector<uint16_t> ref((size_t)kW * kH, 0);
    gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kW, (int16_t)kH);
    gfx2d::gfxReplay(recA, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

    // Pass B: the real production function — strip-presented into the panel
    // buffer. The sentinel proves the panel came from the recorder.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kW * kH * sizeof(uint16_t));
    drawInhalationDisplay();
    const uint32_t m1 = millis();

    if (!blinkWindowOk(m0, m1)) continue;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    compare(ref, std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
            "full-frame replay vs recorded strip-present");
    compared = true;
  }
  REQUIRE(compared);

  blowData = savedBlowData;
  systemConfig.devServer = savedDevServer;
}

TEST_CASE("displayProgressionMenu recorded frame (Lua game) == full-frame replay",
          "[lua-game][progression][parity]") {
  auto root = pepit_test::makeSdRoot("lua_game_progmenu");
  seedProgMenuFixtures(root);
  ForkTextGuard g;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  // Bind the Lua text state before initGames (the progression-menu dispatcher
  // only binds luaDisplay when it is null, and an earlier test may have left
  // it pointing elsewhere).
  luaDisplay = &forkText;
  luaFramebuffer = &forkText;
  String err;
  initGames("/games/testgame/", &err);
  REQUIRE(err.isEmpty());
  REQUIRE(isLuaGame());
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Pass A: the frame replicated in a vector — the menu frame records (the
    // wrappers are always-on) and doSystemTasks records the chrome over it;
    // the whole thing replays full-frame.
    String menuErr;
    REQUIRE(displayProgressionMenu(&forkText, &menuErr));
    REQUIRE(menuErr.isEmpty());
    gfx2d::Gfx2DRecorder& recA = gfx2d::gfx2dAppRecorder();
    REQUIRE(recA.pool != nullptr);
    REQUIRE(recA.cmdCount > 0);
    const uint32_t m0 = millis();
    doSystemTasks();
    std::vector<uint16_t> ref((size_t)kW * kH, 0);
    gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kW, (int16_t)kH);
    gfx2d::gfxReplay(recA, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

    // Pass B: the recorded frame — displayProgressionMenu_lua resets the
    // recorder per frame (luaFrameStart) and the script records UNDER, chrome
    // records OVER, presentRecordedFrame3D strip-presents into the panel
    // buffer. The 0xCD sentinel proves the panel came from the recorder: an
    // empty recorder makes presentRecordedFrame3D return without writing, so
    // the sentinel would survive.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kW * kH * sizeof(uint16_t));
    REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
    String menuErr2;
    REQUIRE(displayProgressionMenu(&forkText, &menuErr2));
    REQUIRE(menuErr2.isEmpty());
    doSystemTasks();
    presentRecordedFrame3D();
    const uint32_t m1 = millis();

    // The chrome reads millis() directly; a blink/page boundary between the
    // two frames would differ legitimately — retry instead of flaking.
    if (!blinkWindowOk(m0, m1)) continue;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    compare(ref, std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
            "full-frame replay vs recorded strip-present");
    compared = true;
  }
  REQUIRE(compared);

  systemConfig.devServer = savedDevServer;
}

TEST_CASE("displayWinScreen recorded frame (Lua game) == full-frame replay",
          "[lua-game][winscreen][parity]") {
  auto root = pepit_test::makeSdRoot("lua_game_winscreen");
  seedWinScreenFixtures(root);
  ForkTextGuard g;
  LuaRecGuard recGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  luaDisplay = &forkText;
  luaFramebuffer = &forkText;
  String err;
  initGames("/games/testgame/", &err);
  REQUIRE(err.isEmpty());
  REQUIRE(isLuaGame());
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;

  bool compared = false;
  for (int attempt = 0; attempt < 64 && !compared; attempt++) {
    // Pass A: the frame replicated in a vector — the win-screen frame records
    // (the wrappers are always-on) and doSystemTasks records the chrome over
    // it; the whole thing replays full-frame.
    String winErr;
    REQUIRE(displayWinScreen(&forkText, &winErr));
    REQUIRE(winErr.isEmpty());
    gfx2d::Gfx2DRecorder& recA = gfx2d::gfx2dAppRecorder();
    REQUIRE(recA.pool != nullptr);
    REQUIRE(recA.cmdCount > 0);
    const uint32_t m0 = millis();
    doSystemTasks();
    std::vector<uint16_t> ref((size_t)kW * kH, 0);
    gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kW, (int16_t)kH);
    gfx2d::gfxReplay(recA, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

    // Pass B: the recorded frame — displayWinScreen_lua resets the recorder
    // per frame (luaFrameStart), the script records UNDER, chrome records
    // OVER, presentRecordedFrame3D strip-presents into the panel buffer. The
    // 0xCD sentinel proves the recorder fed the panel (an empty recorder
    // makes presentRecordedFrame3D return without writing).
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kW * kH * sizeof(uint16_t));
    REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
    String winErr2;
    REQUIRE(displayWinScreen(&forkText, &winErr2));
    REQUIRE(winErr2.isEmpty());
    doSystemTasks();
    presentRecordedFrame3D();
    const uint32_t m1 = millis();

    // The chrome reads millis() directly; a blink/page boundary between the
    // two frames would differ legitimately — retry instead of flaking.
    if (!blinkWindowOk(m0, m1)) continue;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    compare(ref, std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
            "full-frame replay vs recorded strip-present");
    compared = true;
  }
  REQUIRE(compared);

  systemConfig.devServer = savedDevServer;
}
