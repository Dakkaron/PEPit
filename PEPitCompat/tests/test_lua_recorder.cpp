/*
 * PEPitCompat — Phase 4a-iii parity gate: the real Lua 2D wrappers.
 *
 * The wrappers record unconditionally (step 4: recorder always-on). Pass A
 * builds the reference frame with direct fork draws mirroring the script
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
#include "TFT_eSPI.h"
#include "engine3d.hpp"
#include "hardware/gfxHandler.hpp"
#include "hardware/MyFont.h"  // Font5x7Fixed (const => internal linkage per TU)
#include "test_helpers.h"
#include <unistd.h>

extern DISPLAY_T* luaFramebuffer;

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

struct FrameBuffers {
  TFT_eSprite spr;
  uint16_t* fb;
  FrameBuffers() : spr(&tft), fb(nullptr) {
    spr.setFreeFont(&Font5x7Fixed);
    spr.setColorDepth(16);
    fb = (uint16_t*)spr.createSprite(kW, kH);
  }
  ~FrameBuffers() { spr.deleteSprite(); }
};

void compare(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b,
             const char* what) {
  REQUIRE(a.size() == b.size());
  for (size_t i = 0; i < a.size(); i++) {
    if (a[i] != b[i]) {
      INFO("first diff at pixel " << i << " (x=" << (i % kW) << ", y=" << (i / kW)
           << "): direct=0x" << std::hex << a[i] << " replay=0x" << b[i] << std::dec);
      REQUIRE(a[i] == b[i]);
    }
  }
  SUCCEED(what);
}

}  // namespace

TEST_CASE("lua recorder: direct draw vs band-clipped record/replay parity",
          "[lua][recorder][parity]") {
  initLua();  // registers the wrappers (idempotent)
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);

  FrameBuffers A, B;
  REQUIRE(A.fb != nullptr);
  REQUIRE(B.fb != nullptr);
  std::memset(A.fb, 0, (size_t)kW * kH * 2);
  std::memset(B.fb, 0, (size_t)kW * kH * 2);

  // Strip mode on for both passes: RenderWorld renders the (empty) world to
  // strips presented to the host SDL buffer — symmetric, frame untouched.
  setWorld3DStrip3D(true);

  // Pass A: direct fork draws. The wrappers record unconditionally now, so
  // this mirrors kScript op-for-op through the fork display calls.
  A.spr.fillScreen(0x0000);
  A.spr.fillRect(10, 20, 100, 60, 0xF800);
  A.spr.drawRect(120, 10, 80, 50, 0x07E0);
  A.spr.drawCircle(250, 40, 25, 0x001F);
  A.spr.fillCircle(60, 150, 20, 0xFFE0);
  A.spr.drawLine(10, 200, 150, 120, 0x001F);
  A.spr.drawFastHLine(160, 200, 100, 0xF81F);
  A.spr.drawFastVLine(280, 100, 80, 0x07FF);
  A.spr.setTextColor(0x001F);
  A.spr.setTextSize(2);
  A.spr.setTextDatum(0);
  {
    const int32_t lineH = A.spr.fontHeight();
    A.spr.drawString("hello", 20, 205);
    A.spr.drawString("world", 20, 205 + lineH);
  }
  A.spr.setTextColor(0xFFFF);
  A.spr.setTextSize(1);
  A.spr.setTextDatum(4);
  A.spr.drawString("MC", 160, 120);
  // RenderWorld(): the empty world's 3D pass is black in the strip loop.
  A.spr.setTextColor(0xF800);
  A.spr.setTextDatum(0);
  A.spr.drawString("HUD", 5, 5);
  A.spr.fillRect(200, 5, 40, 12, 0x0000);
  A.spr.drawRect(200, 5, 40, 12, 0xFFFF);

  // Pass B: record, then replay UNDER per band, OVER per band (the engine3d
  // strip-loop + OVER re-present order).
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  luaFramebuffer = luaDisplay = &B.spr;
  String err = lua_dostring(kScript, "lua-recorder-passB");
  REQUIRE(err.isEmpty());

  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  REQUIRE(rec.cmdCount > 0);

  // The real deferred path: blit runs the strip loop (UNDER + 3D + OVER per
  // band, spec 4.1) and presents into the host panel buffer.
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  blitWorld3DFrame3D(&B.spr);

  compare(std::vector<uint16_t>(A.fb, A.fb + (size_t)kW * kH),
          std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
          "direct vs deferred strip composite");

  setWorld3DStrip3D(false);
}

TEST_CASE("lua recorder: Print/Println record a TEXT op at the cursor",
          "[lua][recorder]") {
  initLua();
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);

  FrameBuffers B;
  REQUIRE(B.fb != nullptr);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  luaFramebuffer = luaDisplay = &B.spr;

  REQUIRE(lua_dostring("SetCursor(3, 40)\nPrint(\"ab\")\nPrintln(\"cd\")",
                       "lua-recorder-print").isEmpty());

  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  REQUIRE(rec.cmdCount >= 2);
  // Cursor advanced like the fork's write(): x by the string width, Println
  // wraps to the next line.
  REQUIRE(B.spr.getCursorX() == 0);
  REQUIRE(B.spr.getCursorY() == 40 + B.spr.fontHeight());
}
TEST_CASE("lua recorder: sprite blit parity (plain/scaled/xform + offscreen target)",
          "[lua][recorder][sprite]") {
  initLua();

  // Fixture BMPs: copy from the dragon gfx dir into the SD root; the script
  // addresses them root-relative (luaGamePath is empty on host).
  auto root = pepit_test::makeSdRoot("lua_recorder_sprites");
  for (const char* name : {"flame.bmp", "ground.bmp"}) {
    std::ifstream in(std::string(GFX2D_FIXTURE_DIR) + "/" + name, std::ios::binary);
    REQUIRE(in.is_open());
    std::ofstream out((root / name).string(), std::ios::binary);
    out << in.rdbuf();
  }

  FrameBuffers A, B;
  REQUIRE(A.fb != nullptr);
  REQUIRE(B.fb != nullptr);
  std::memset(A.fb, 0, (size_t)kW * kH * 2);
  std::memset(B.fb, 0, (size_t)kW * kH * 2);
  setWorld3DStrip3D(true);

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
  luaFramebuffer = luaDisplay = &A.spr;
  REQUIRE(lua_dostring(script, "lua-sprites").isEmpty());
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  REQUIRE(rec.cmdCount > 0);
  gfx2d::Target refTarget = gfx2d::makeTarget(A.fb, (int16_t)kW, (int16_t)kH);
  gfx2d::gfxReplay(rec, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  std::memset(sdl_tft_buffer, 0, (size_t)kW * kH * 2);
  blitWorld3DFrame3D(&B.spr);

  // Sanity: both the reference replay and the presented panel must actually
  // contain sprite pixels (a silent handle failure would otherwise "pass" as
  // trivial parity).
  auto nonBlack = [](const uint16_t* fb) {
    int n = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) n += (fb[i] != 0) ? 1 : 0;
    return n;
  };
  REQUIRE(nonBlack(A.fb) > 500);
  REQUIRE(nonBlack(sdl_tft_buffer) > 500);

  compare(std::vector<uint16_t>(A.fb, A.fb + (size_t)kW * kH),
          std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
          "sprite blits: full-frame replay vs strip-present");

  setWorld3DStrip3D(false);
}

TEST_CASE("lua recorder: native Mode7/Race op parity (full-frame + band-clipped)",
          "[lua][recorder][native]") {
  initLua();

  auto root = pepit_test::makeSdRoot("lua_recorder_native");
  {
    std::ifstream in(std::string(GFX2D_FIXTURE_DIR) + "/flame.bmp", std::ios::binary);
    REQUIRE(in.is_open());
    std::ofstream out((root / "flame.bmp").string(), std::ios::binary);
    out << in.rdbuf();
  }

  FrameBuffers A, B, C;
  REQUIRE(A.fb != nullptr);
  REQUIRE(B.fb != nullptr);
  REQUIRE(C.fb != nullptr);
  for (uint16_t* fb : {A.fb, B.fb, C.fb}) std::memset(fb, 0, (size_t)kW * kH * 2);
  setWorld3DStrip3D(true);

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
  luaFramebuffer = luaDisplay = &A.spr;
  REQUIRE(lua_dostring(script, "native").isEmpty());
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  REQUIRE(rec.cmdCount >= 3);

  gfx2d::Target refTarget = gfx2d::makeTarget(A.fb, (int16_t)kW, (int16_t)kH);
  gfx2d::gfxReplay(rec, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  std::memset(sdl_tft_buffer, 0, (size_t)kW * kH * 2);
  blitWorld3DFrame3D(&B.spr);

  // Band-clipped replay (yBase kernel path), reconstructed per band.
  std::vector<uint16_t> strip((size_t)kW * 16);
  gfx2d::Target t = gfx2d::makeTarget(strip.data(), (int16_t)kW, 16);
  for (int y0 = 0; y0 < kH; y0 += 16) {
    gfx2d::gfxReplay(rec, t, 3, y0);
    std::memcpy(C.fb + (size_t)y0 * kW, strip.data(), (size_t)kW * 16 * 2);
  }

  auto nonBlack = [](const uint16_t* fb) {
    int n = 0;
    for (size_t i = 0; i < (size_t)kW * kH; i++) n += (fb[i] != 0) ? 1 : 0;
    return n;
  };
  REQUIRE(nonBlack(A.fb) > 500);
  REQUIRE(nonBlack(sdl_tft_buffer) > 500);
  REQUIRE(nonBlack(C.fb) > 500);

  compare(std::vector<uint16_t>(A.fb, A.fb + (size_t)kW * kH),
          std::vector<uint16_t>(sdl_tft_buffer, sdl_tft_buffer + (size_t)kW * kH),
          "native ops: full-frame replay vs strip present");
  compare(std::vector<uint16_t>(A.fb, A.fb + (size_t)kW * kH),
          std::vector<uint16_t>(C.fb, C.fb + (size_t)kW * kH),
          "native ops: full-frame replay vs band-clipped replay");

  setWorld3DStrip3D(false);
}
