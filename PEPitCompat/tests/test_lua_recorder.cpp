/*
 * PEPitCompat — Phase 4a-iii parity gate: the real Lua 2D wrappers.
 *
 * The wrappers record unconditionally (step 4: recorder always-on). Pass A
 * builds the reference frame with direct primitive draws mirroring the script
 * op-for-op (the wrappers no longer expose a direct path); pass B records
 * into the gfx2d app recorder, then blitWorld3DFrame3D runs the real
 * deferred strip loop (UNDER + 3D + OVER per band, spec 4.1) into the host
 * panel buffer. Byte-identical or fail. RenderWorld() mid-script flips the
 * frame-order layer mapping (2D before it = UNDER, after = OVER); the empty
 * world keeps both passes symmetric (3D strips are black).
 */

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <vector>

#include "gfx2d.hpp"
#include "gfx_backend.h"
#include "gameLua.h"
#include "constants.h"
#include "systemconfig.h"
#include "sdl_panel.hpp"
#include "engine3d.hpp"
#include "hardware/gfxHandler.hpp"
#include "hardware/MyFont.h"  // Font5x7Fixed (const => internal linkage per TU)
#include "test_helpers.h"

extern GfxContext* luaFramebuffer;

// TU-local in gameLua.cpp (no header decl): declared here so the blow/jump
// global-feed contract can be pinned by a test.
void updateBlowData(BlowData* blowData);
void updateJumpData(JumpData* jumpData);

namespace {

constexpr int kW = 320;
constexpr int kH = 240;

// Exercises every recorded wrapper: clear, shapes, multi-line text with
// datum/size/color state changes, then RenderWorld() and an OVER-layer HUD.
const char* kScript =
    "FillSprite(0x0000)\n"
    "FillRect(10, 20, 100, 60, 0xF800)\n"
    "DrawRect(120, 10, 80, 50, 0x07E0)\n"
    "DrawCircle(250, 40, 25, 0x001F)\n"
    "FillCircle(60, 150, 20, 0xFFE0)\n"
    "DrawLine(10, 200, 150, 120, 0x001F)\n"
    "DrawFastHLine(160, 200, 100, 0xF81F)\n"
    "DrawFastVLine(280, 100, 80, 0x07FF)\n"
    "SetTextColor(0x001F)\n"
    "SetTextSize(2)\n"
    "SetTextDatum(0)\n"
    "DrawString(\"hello\\nworld\", 20, 205)\n"
    "SetTextColor(0xFFFF)\n"
    "SetTextSize(1)\n"
    "SetTextDatum(4)\n"
    "DrawString(\"MC\", 160, 120)\n"
    "RenderWorld()\n"
    "SetTextColor(0xF800)\n"
    "SetTextDatum(0)\n"
    "DrawString(\"HUD\", 5, 5)\n"
    "FillRect(200, 5, 40, 12, 0x0000)\n"
    "DrawRect(200, 5, 40, 12, 0xFFFF)\n";

// Reference frame: a zero-filled panel-sized pixel vector.
struct RefFrame {
  std::vector<uint16_t> px;
  RefFrame() : px((size_t)kW * kH, 0) {}
};

// The text state the Lua wrappers mutate; set to the production steady
// state so a script run starts deterministic.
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

void compare(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b,
             const char* what) {
  REQUIRE(a.size() == b.size());
  size_t diffs = 0;
  int firstX = -1, firstY = -1;
  uint16_t av = 0, bv = 0;
  for (size_t i = 0; i < a.size(); i++) {
    if (a[i] != b[i]) {
      if (diffs == 0) {
        firstX = (int)(i % kW);
        firstY = (int)(i / kW);
        av = a[i];
        bv = b[i];
      }
      diffs++;
    }
  }
  if (diffs != 0) {
    INFO("first diff at (" << firstX << "," << firstY << "): direct=0x" << std::hex
         << av << " replay=0x" << bv << std::dec);
    INFO(what << " differing pixels: " << diffs << " / " << a.size());
  }
  REQUIRE(diffs == 0);
  SUCCEED(what);
}

}  // namespace

TEST_CASE("lua recorder: direct draw vs band-clipped record/replay parity",
          "[lua][recorder][parity]") {
  initLua();  // registers the wrappers (idempotent)
  luaResetLuaGamePath();
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  // World/viewport are per-game globals; earlier engine3d cases leave them
  // built, which this case's RenderWorld() would composite into its 3D pass.
  resetWorld3D();

  RefFrame A;
  GfxContextGuard g;

  // RenderWorld renders the (empty) world to strips presented to the host
  // SDL buffer — symmetric, frame untouched.

  // Pass A: direct primitive draws mirroring kScript op-for-op. The wrappers
  // record unconditionally now, so the text state changes mirror onto gfxContext
  // exactly as the script's SetTextColor/SetTextSize/SetTextDatum calls do.
  gfx2d::Target tA = gfx2d::makeTarget(A.px.data(), (int16_t)kW, (int16_t)kH);
  gfx2d::fillScreen(tA, 0x0000);
  gfx2d::fillRect(tA, 10, 20, 100, 60, 0xF800);
  gfx2d::drawRect(tA, 120, 10, 80, 50, 0x07E0);
  gfx2d::drawCircle(tA, 250, 40, 25, 0x001F);
  gfx2d::fillCircle(tA, 60, 150, 20, 0xFFE0);
  gfx2d::drawLine(tA, 10, 200, 150, 120, 0x001F);
  gfx2d::drawFastHLine(tA, 160, 200, 100, 0xF81F);
  gfx2d::drawFastVLine(tA, 280, 100, 80, 0x07FF);
  auto drawLive = [&](const char* s, int32_t x, int32_t y) {
    gfx2d::TextStyle st;
    st.color = gfxContext.textcolor;
    st.bgColor = st.color;
    st.size = gfxContext.textsize;
    st.datum = gfxContext.textdatum;
    gfx2d::gfxDrawString(tA, s, x, y, st);
  };
  gfxContext.setTextColor(0x001F);
  gfxContext.setTextSize(2);
  gfxContext.setTextDatum(0);
  {
    const int32_t lineH = gfxContext.fontHeight();
    drawLive("hello", 20, 205);
    drawLive("world", 20, 205 + lineH);
  }
  gfxContext.setTextColor(0xFFFF);
  gfxContext.setTextSize(1);
  gfxContext.setTextDatum(4);
  drawLive("MC", 160, 120);
  // RenderWorld(): the empty world's 3D pass is black in the strip loop.
  gfxContext.setTextColor(0xF800);
  gfxContext.setTextDatum(0);
  drawLive("HUD", 5, 5);
  gfx2d::fillRect(tA, 200, 5, 40, 12, 0x0000);
  gfx2d::drawRect(tA, 200, 5, 40, 12, 0xFFFF);

  // Pass B: record, then replay UNDER per band, OVER per band (the engine3d
  // strip-loop + OVER re-present order).
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  luaFramebuffer = luaDisplay = &gfxContext;
  String err = lua_dostring(kScript, "lua-recorder-passB");
  REQUIRE(err.isEmpty());

  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  REQUIRE(rec.cmdCount > 0);

  // The real deferred path: blit runs the strip loop (UNDER + 3D + OVER per
  // band, spec 4.1) and presents into the host panel buffer.
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  blitWorld3DFrame3D();

  compare(A.px,
          std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
          "direct vs deferred strip composite");

}

TEST_CASE("lua recorder: Print/Println record a TEXT op at the cursor",
          "[lua][recorder]") {
  initLua();
  luaResetLuaGamePath();
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);

  GfxContextGuard g;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  luaFramebuffer = luaDisplay = &gfxContext;

  REQUIRE(lua_dostring("SetCursor(3, 40)\nPrint(\"ab\")\nPrintln(\"cd\")",
                       "lua-recorder-print").isEmpty());

  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  REQUIRE(rec.cmdCount >= 2);
  // Cursor advanced like the fork's write(): x by the string width, Println
  // wraps to the next line.
  REQUIRE(gfxContext.getCursorX() == 0);
  REQUIRE(gfxContext.getCursorY() == 40 + gfxContext.fontHeight());
}

TEST_CASE("lua recorder: sprite blit parity (plain/scaled/xform + offscreen target)",
          "[lua][recorder][sprite]") {
  initLua();
  luaResetLuaGamePath();

  // Fixture BMPs: copy from the dragon gfx dir into the SD root; the script
  // addresses them root-relative (luaResetLuaGamePath keeps luaGamePath empty
  // regardless of case order).
  auto root = pepit_test::makeSdRoot("lua_recorder_sprites");
  for (const char* name : {"flame.bmp", "ground.bmp"}) {
    std::ifstream in(std::string(GFX2D_FIXTURE_DIR) + "/" + name, std::ios::binary);
    REQUIRE(in.is_open());
    std::ofstream out((root / name).string(), std::ios::binary);
    out << in.rdbuf();
  }

  RefFrame A;

  const char* script =
      "FillSprite(0x0000)\n"
      "s = LoadSprite(\"/flame.bmp\", 0, 0xF800)\n"
      "DrawSprite(s, 20, 20)\n"
      "DrawSprite(s, 100, 60, {scaleX=2.0, scaleY=1.5})\n"
      "DrawSprite(s, 200, 100, {angle=0.7, alpha=0.8})\n"
      "t = LoadSprite(\"/ground.bmp\", 0, -1)\n"
      "SetDrawTargetSprite(t)\n"
      "FillRect(0, 0, 16, 16, 0x07E0)\n"
      "DrawFastHLine(0, 8, 16, 0xF800)\n"
      "SetDrawTargetFramebuffer()\n"
      "DrawSprite(t, 40, 180)\n"
      "if s < 0 or t < 0 then error(\"sprite load failed\") end\n";

  // The wrappers record unconditionally: one script run records the screen
  // ops (the offscreen sprite draws stay immediate), then the stream is
  // replayed full-frame as the reference and strip-presented into the host
  // panel buffer at blit time (2D-only frame, no RenderWorld).
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  luaFramebuffer = luaDisplay = &gfxContext;
  REQUIRE(lua_dostring(script, "lua-sprites").isEmpty());
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  REQUIRE(rec.cmdCount > 0);
  gfx2d::Target refTarget = gfx2d::makeTarget(A.px.data(), (int16_t)kW, (int16_t)kH);
  gfx2d::gfxReplay(rec, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  std::memset(sdl_tft_buffer, 0, (size_t)kW * kH * 2);
  blitWorld3DFrame3D();

  // Sanity: both the reference replay and the presented panel must actually
  // contain sprite pixels (a silent handle failure would otherwise "pass" as
  // trivial parity).
  auto nonBlack = [](const uint16_t* fb) {
    int n = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) n += (fb[i] != 0) ? 1 : 0;
    return n;
  };
  REQUIRE(nonBlack(A.px.data()) > 500);
  REQUIRE(nonBlack(sdl_tft_buffer) > 500);

  compare(A.px,
          std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
          "sprite blits: full-frame replay vs strip-present");

}

TEST_CASE("lua recorder: native Mode7/Race op parity (full-frame + band-clipped)",
          "[lua][recorder][native]") {
  initLua();
  luaResetLuaGamePath();

  auto root = pepit_test::makeSdRoot("lua_recorder_native");
  {
    std::ifstream in(std::string(GFX2D_FIXTURE_DIR) + "/flame.bmp", std::ios::binary);
    REQUIRE(in.is_open());
    std::ofstream out((root / "flame.bmp").string(), std::ios::binary);
    out << in.rdbuf();
  }

  RefFrame A, C;

  const char* script =
      "FillSprite(0x0000)\n"
      "s = LoadSprite(\"/flame.bmp\", 0, -1)\n"
      "if s < 0 then error(\"sprite load failed\") end\n"
      "SetRoadColors(0x5AEB, 0x8410, 0xF800, 0xFFFF, 0x94A0, 0xCE80, 0xBDF7,\n"
      "              0xCE59, 0xBDF7, 0xCE59, 0xFFFF, 0x7BEF, 0xFFFF)\n"
      "SetRoadDrawFlags(true, true, true, true, true)\n"
      "SetRoadDimensions(0.5, 0.2, 0.05, 0.3, 0.4, 0.1, 0.6)\n"
      "DrawRaceTunnel(160, 150, 30.0, 13, 159.0, 31.0)\n"
      "DrawRaceOutdoor(160, 215, 40.0, 13, 158.0, 42.0)\n"
      "DrawMode7(s, 0.0, 0.0, 5.0, 0.3, 1.5, 100.0, 120.0, 239.0)\n";

  // The wrappers record unconditionally: one script run records the ops, then
  // the stream is replayed full-frame as the reference, strip-presented into
  // the panel at blit time, and replayed band-clipped per 16px band.
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  luaFramebuffer = luaDisplay = &gfxContext;
  REQUIRE(lua_dostring(script, "native").isEmpty());
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  REQUIRE(rec.cmdCount >= 3);

  gfx2d::Target refTarget = gfx2d::makeTarget(A.px.data(), (int16_t)kW, (int16_t)kH);
  gfx2d::gfxReplay(rec, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  std::memset(sdl_tft_buffer, 0, (size_t)kW * kH * 2);
  blitWorld3DFrame3D();

  // Band-clipped replay (yBase kernel path), reconstructed per band.
  std::vector<uint16_t> strip((size_t)kW * 16);
  gfx2d::Target t = gfx2d::makeTarget(strip.data(), (int16_t)kW, 16);
  for (int y0 = 0; y0 < kH; y0 += 16) {
    gfx2d::gfxReplay(rec, t, 3, y0);
    std::memcpy(C.px.data() + (size_t)y0 * kW, strip.data(), (size_t)kW * 16 * 2);
  }

  auto nonBlack = [](const uint16_t* fb) {
    int n = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) n += (fb[i] != 0) ? 1 : 0;
    return n;
  };
  REQUIRE(nonBlack(A.px.data()) > 500);
  REQUIRE(nonBlack(sdl_tft_buffer) > 500);
  REQUIRE(nonBlack(C.px.data()) > 500);

  compare(A.px,
          std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
          "native ops: full-frame replay vs strip present");
  compare(A.px, C.px,
          "native ops: full-frame replay vs band-clipped replay");

}

// The framework feeds per-frame game data by setting Lua globals; the old
// path built a ~700-char String and lua_dostring'd it EVERY frame (chunk
// compile + parse; blow=1.28ms measured on device). This case pins the
// direct-set contract: exact global names, stable types (bool/number), and
// the delta semantics (MsDelta/IsNewTask/NewRepetition) across frames.
TEST_CASE("lua framework: blow/jump globals are set directly with stable types",
          "[lua][blowdata]") {
  initLua();
  luaResetLuaGamePath();
  // Earlier cases may have fed the blow/jump globals; the first-frame delta
  // assertions below need the process-wide statics pristine.
  luaResetBlowJumpTiming();

  auto globalIsBool = [](const char* n, bool v) {
    lua_getglobal(luaState, n);
    REQUIRE(lua_type(luaState, -1) == LUA_TBOOLEAN);
    REQUIRE(lua_toboolean(luaState, -1) == (v ? 1 : 0));
    lua_pop(luaState, 1);
  };
  auto globalIsNum = [](const char* n, double v) {
    lua_getglobal(luaState, n);
    REQUIRE(lua_type(luaState, -1) == LUA_TNUMBER);
    REQUIRE(lua_tonumber(luaState, -1) == v);
    lua_pop(luaState, 1);
  };

  BlowData bd = {};
  bd.currentlyBlowing = true;
  bd.ms = 1234;
  bd.blowStartMs = 1000;
  bd.blowEndMs = 1100;
  bd.targetDurationMs = 5000;
  bd.totalTimeSpentBreathing = 400;
  bd.taskStartMs = 900;
  bd.breathingScore = 150;
  bd.cycleNumber = 2;
  bd.totalCycleNumber = 3;
  bd.taskNumber = 1;
  bd.totalTaskNumber = 4;
  bd.blowCount = 5;
  bd.totalBlowCount = 6;
  bd.pressure = 12.5f;
  bd.peakPressure = 99;
  bd.minPressure = 10;
  bd.cumulativeError = 7;
  bd.fails = 1;
  bd.taskType = 3;
  bd.lastBlowStatus = 2;

  updateBlowData(&bd);  // first call in the process: new task -> delta 1

  globalIsBool("CurrentlyBlowing", true);
  globalIsNum("Ms", 1234);
  globalIsNum("MsDelta", 1);
  globalIsNum("BlowStartMs", 1000);
  globalIsNum("BlowEndMs", 1100);
  globalIsNum("TargetDurationMs", 5000);
  globalIsNum("CycleNumber", 2);
  globalIsNum("TotalCycleNumber", 3);
  globalIsNum("CurrentRepetition", 5);
  globalIsBool("NewRepetition", true);
  globalIsNum("Repetitions", 6);
  globalIsNum("Pressure", 12.5);
  globalIsNum("PeakPressure", 99);
  globalIsNum("MinPressure", 10);
  globalIsNum("CumulativeError", 7);
  globalIsNum("Fails", 1);
  globalIsNum("TaskType", 3);
  globalIsNum("LastBlowStatus", 2);
  globalIsNum("TotalTimeSpentBreathing", 400);
  globalIsNum("TaskStartMs", 900);
  globalIsNum("CumulatedTaskNumber", 9);
  globalIsNum("TaskNumber", 9);
  globalIsNum("TotalTaskNumber", 4);
  globalIsBool("IsNewTask", true);
  globalIsNum("BreathingScore", 150);
  globalIsBool("LeftHandedMode", systemConfig.leftHandMode);

  bd.ms = 2000;  // same task, next frame
  updateBlowData(&bd);
  globalIsNum("Ms", 2000);
  globalIsNum("MsDelta", 766);
  globalIsBool("IsNewTask", false);
  globalIsBool("NewRepetition", false);

  JumpData jd = {};
  jd.ms = 500;
  jd.cycleNumber = 1;
  jd.totalCycleNumber = 2;
  jd.taskNumber = 0;
  jd.totalTaskNumber = 3;
  jd.jumpCount = 4;
  jd.bonusJumpCount = 1;
  jd.currentlyJumping = true;
  jd.msLeft = -250;
  updateJumpData(&jd);  // new trampoline task -> delta 1, fresh repetitions

  globalIsNum("Ms", 500);
  globalIsNum("MsDelta", 1);
  globalIsNum("CycleNumber", 1);
  globalIsNum("TotalCycleNumber", 2);
  globalIsNum("CumulatedTaskNumber", 3);
  globalIsNum("TaskNumber", 3);
  globalIsNum("TotalTaskNumber", 3);
  globalIsNum("TaskType", PROFILE_TASK_TYPE_TRAMPOLINE);
  globalIsNum("CurrentRepetition", 4);
  globalIsNum("CurrentBonusRepetition", 1);
  globalIsBool("CurrentlyJumping", true);
  globalIsBool("NewRepetition", true);
  globalIsBool("NewBonusRepetition", true);
  globalIsNum("MsLeft", -250);
  globalIsNum("LastJumpMs", 500);
  globalIsBool("LeftHandedMode", systemConfig.leftHandMode);

  jd.ms = 900;  // same counts: no new repetition, LastJumpMs held
  updateJumpData(&jd);
  globalIsNum("MsDelta", 400);
  globalIsBool("NewRepetition", false);
  // Pre-existing quirk preserved: updateJumpData never advances
  // lastBonusRepetition, so NewBonusRepetition stays true once a bonus
  // happened. The string->setglobal replacement is behavior-preserving;
  // fixing the quirk is a separate (game-visible) decision.
  globalIsBool("NewBonusRepetition", true);
  globalIsNum("LastJumpMs", 500);
}
