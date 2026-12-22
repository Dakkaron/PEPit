/*
 * PEPitCompat — Phase 4a-iii parity gate: the real Lua 2D wrappers.
 *
 * Pass A (recorder off) draws through the fork; pass B (recorder on) records
 * into the gfx2d app recorder, then blitWorld3DFrame3D runs the real deferred
 * strip loop (UNDER + 3D + OVER per band, spec 4.1) into the host panel
 * buffer. Byte-identical or fail. RenderWorld() mid-script flips the
 * frame-order layer mapping (2D before it = UNDER, after = OVER); the empty
 * world keeps both passes symmetric (3D strips are black).
 */

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

#include "gfx2d.hpp"
#include "gfx_backend.h"
#include "gameLua.h"
#include "TFT_eSPI.h"
#include "engine3d.hpp"
#include "hardware/gfxHandler.hpp"
#include "hardware/MyFont.h"  // Font5x7Fixed (const => internal linkage per TU)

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

  // Pass A: legacy direct draw.
  luaGfxRecorderEnable(false);
  luaFramebuffer = luaDisplay = &A.spr;
  String err = lua_dostring(kScript, "lua-recorder-passA");
  REQUIRE(err.isEmpty());

  // Pass B: record, then replay UNDER per band, OVER per band (the engine3d
  // strip-loop + OVER re-present order).
  luaGfxRecorderEnable(true);
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  luaFramebuffer = luaDisplay = &B.spr;
  err = lua_dostring(kScript, "lua-recorder-passB");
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

  luaGfxRecorderEnable(false);
  setWorld3DStrip3D(false);
}

TEST_CASE("lua recorder: Print/Println record a TEXT op at the cursor",
          "[lua][recorder]") {
  initLua();
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);

  FrameBuffers B;
  REQUIRE(B.fb != nullptr);
  luaGfxRecorderEnable(true);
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

  luaGfxRecorderEnable(false);
}