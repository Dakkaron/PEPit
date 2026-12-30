#ifndef GOLDEN_SCENES_HPP
#define GOLDEN_SCENES_HPP

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include "gfx2d.hpp"  // GFX2D_ALIGN_* / GFX2D_TRANSP_MASK flag values

// Scene ops are interpreted identically by two runners — this is the parity
// gate (spec §7 Phase 1):
//   tests/golden/*.rgb565   frozen frames captured with the display fork
//   tests/test_gfx2d.cpp    renders via gfx2d              -> memcmp
// Scenes start with a white fillScreen so any unwritten pixel is detectable.

enum GfxOpKind : uint8_t {
  OP_FILLScreen = 0,
  OP_FILLRECT,
  OP_DRAWRECT,
  OP_HLINE,
  OP_VLINE,
  OP_LINE,
  OP_CIRCLE,
  OP_FCIRCLE,
  OP_TRIANGLE,
  OP_TEXT,
  OP_BLIT,
  OP_BLIT_SCALED,
  OP_BLIT_XFORM,
  OP_SHADED_TEXT = 13,  // mirrors Gfx2DOp::GFX2D_OP_SHADED_TEXT
};

struct GfxOp {
  uint8_t kind;
  int32_t p[8];
  uint32_t color;
  uint32_t strIdx;  // byte offset into GfxScene::strings
  float alpha;
  uint32_t flags;
  // Per-kind float payload:
  //   OP_BLIT_SCALED: f = {posX, posY, scaleX, scaleY}
  //   OP_BLIT_XFORM:  f = {posX, posY, angleRad, scaleX, scaleY}
  float f[6];
  // OP_SHADED_TEXT: shadow-grid color (main color in `color`);
  // p = {x, y, strength, sizeOverride(0=scene)}.
  uint32_t shadeColor;
};

struct GfxScene {
  const char* name;
  const GfxOp* ops;
  int opCount;
  const char* strings;  // concatenated NUL-terminated strings
  uint16_t textColor;
  uint8_t textSize;
  uint8_t textDatum;
  // BMP fixtures loaded into sprite slots 0..spriteCount-1 before the ops
  // run (SD-root-relative paths; copied from GFX2D_FIXTURE_DIR by the
  // runner). OP_BLIT p[] = {slot, dstX, dstY, maskColor, srcX, srcY,
  // frameW, frameH}; alpha/flags from the op.
  const char* spriteFiles[4];
  int spriteCount;
  // Offscreen immediate path (spec 4.3): primitives drawn directly into
  // sprite slot preSlot BEFORE the main ops (immediate, not recorded).
  const GfxOp* preOps;
  int preCount;
  int preSlot;
};

namespace golden_scenes {

namespace ops {

// Every scene starts white; drawn shapes use saturated, distinct colors.
constexpr GfxOp kBase = {OP_FILLScreen, {0,0,0,0,0,0,0,0}, 0xFFFF, 0, 1.0f, 0};

inline constexpr GfxOp fillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t c) {
  return {OP_FILLRECT, {x, y, w, h, 0, 0, 0, 0}, c, 0, 1.0f, 0};
}
inline constexpr GfxOp drawRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t c) {
  return {OP_DRAWRECT, {x, y, w, h, 0, 0, 0, 0}, c, 0, 1.0f, 0};
}
inline constexpr GfxOp hline(int32_t x, int32_t y, int32_t w, uint32_t c) {
  return {OP_HLINE, {x, y, w, 0, 0, 0, 0, 0}, c, 0, 1.0f, 0};
}
inline constexpr GfxOp vline(int32_t x, int32_t y, int32_t h, uint32_t c) {
  return {OP_VLINE, {x, y, h, 0, 0, 0, 0, 0}, c, 0, 1.0f, 0};
}
inline constexpr GfxOp line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t c) {
  return {OP_LINE, {x0, y0, x1, y1, 0, 0, 0, 0}, c, 0, 1.0f, 0};
}
inline constexpr GfxOp circle(int32_t x, int32_t y, int32_t r, uint32_t c) {
  return {OP_CIRCLE, {x, y, r, 0, 0, 0, 0, 0}, c, 0, 1.0f, 0};
}
inline constexpr GfxOp fcircle(int32_t x, int32_t y, int32_t r, uint32_t c) {
  return {OP_FCIRCLE, {x, y, r, 0, 0, 0, 0, 0}, c, 0, 1.0f, 0};
}
inline constexpr GfxOp triangle(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                                int32_t x2, int32_t y2, uint32_t c) {
  return {OP_TRIANGLE, {x0, y0, x1, y1, x2, y2, 0, 0}, c, 0, 1.0f, 0};
}
inline constexpr GfxOp text(uint32_t strIdx, int32_t x, int32_t y, uint32_t c,
                            int32_t sizeOverride = 0, int32_t datumOverride = -1) {
  return {OP_TEXT, {x, y, sizeOverride, datumOverride, 0, 0, 0, 0}, c, strIdx, 1.0f, 0};
}
// Fork printShaded: shadow grid at +/-strength (step 2) in shadeColor, then
// the main text; print() draws at the raw cursor (L_BASELINE on the gfx2d side).
inline constexpr GfxOp shadedText(uint32_t strIdx, int32_t x, int32_t y, int32_t strength,
                                  uint32_t c, uint32_t shadeC, int32_t sizeOverride = 0) {
  return {OP_SHADED_TEXT, {x, y, strength, sizeOverride, 0, 0, 0, 0}, c, strIdx, 1.0f, 0,
          {0, 0, 0, 0, 0, 0}, shadeC};
}
inline constexpr GfxOp blit(int32_t slot, int32_t dstX, int32_t dstY, int32_t maskColor,
                            float alpha, int32_t srcX = 0, int32_t srcY = 0,
                            int32_t frameW = -1, int32_t frameH = -1, uint32_t flags = 0) {
  return {OP_BLIT, {slot, dstX, dstY, maskColor, srcX, srcY, frameW, frameH},
          0, 0, alpha, flags};
}
inline constexpr GfxOp blitScaled(int32_t slot, float posX, float posY, float scaleX, float scaleY,
                                  int32_t maskColor = -1, int32_t frameW = -1, int32_t frameH = -1,
                                  int32_t frameNr = 0, float alpha = 1.0f, uint32_t flags = 0) {
  return {OP_BLIT_SCALED, {slot, 0, 0, maskColor, frameW, frameH, frameNr, 0},
          0, 0, alpha, flags, {posX, posY, scaleX, scaleY, 0, 0}};
}
inline constexpr GfxOp blitXform(int32_t slot, float posX, float posY, float angleRad,
                                 float scaleX = 1.0f, float scaleY = 1.0f, int32_t maskColor = -1,
                                 int32_t frameW = -1, int32_t frameH = -1, int32_t frameNr = 0,
                                 float alpha = 1.0f, uint32_t flags = 0) {
  return {OP_BLIT_XFORM, {slot, 0, 0, maskColor, frameW, frameH, frameNr, 0},
          0, 0, alpha, flags, {posX, posY, angleRad, scaleX, scaleY, 0}};
}

}  // namespace ops

// ---- scenes ----

inline constexpr GfxOp kFillRectBasic[] = {
  ops::kBase,
  ops::fillRect(10, 10, 50, 30, 0xF800),
  ops::fillRect(100, 20, 80, 60, 0x07E0),
  ops::fillRect(200, 100, 100, 80, 0x001F),
  ops::fillRect(0, 0, 1, 1, 0xF81F),
  ops::fillRect(319, 239, 1, 1, 0x07FF),
  ops::fillRect(0, 239, 320, 1, 0xFFE0),
  ops::fillRect(319, 0, 1, 240, 0x0000),
};

inline constexpr GfxOp kFillRectClip[] = {
  ops::kBase,
  ops::fillRect(-50, -50, 100, 100, 0xF800),   // clipped top-left
  ops::fillRect(280, 200, 100, 100, 0x07E0),   // clipped bottom-right
  ops::fillRect(-400, 100, 500, 20, 0x001F),   // fully off left -> sliver
  ops::fillRect(300, -10, 20, 300, 0xF81F),    // clipped top/bottom
  ops::fillRect(50, 50, 0, 50, 0x07FF),        // zero width
  ops::fillRect(50, 50, 50, 0, 0xFFE0),        // zero height
  ops::fillRect(150, 50, -20, 20, 0xF800),     // negative width -> dropped (fork w < 1)
  ops::fillRect(200, 50, 20, -10, 0x001F),     // negative height -> dropped
  ops::fillRect(-10, -10, 5, 5, 0x0000),       // fully off-screen
  ops::fillRect(320, 100, 10, 10, 0xF800),     // starts at/past right edge
  ops::fillRect(100, 240, 10, 10, 0x07E0),     // starts at/past bottom edge
};

inline constexpr GfxOp kDrawRectBasic[] = {
  ops::kBase,
  ops::drawRect(10, 10, 100, 50, 0xF800),
  ops::drawRect(150, 30, 1, 1, 0x07E0),        // single pixel
  ops::drawRect(200, 60, 2, 2, 0x001F),        // 2x2 (all four sides overlap)
  ops::drawRect(0, 0, 320, 240, 0xF81F),       // full-screen frame
  ops::drawRect(50, 50, 120, 80, 0xFFE0),
  ops::drawRect(250, 150, 60, 40, 0x0000),
};

inline constexpr GfxOp kDrawRectClip[] = {
  ops::kBase,
  ops::drawRect(-20, -20, 60, 60, 0xF800),     // clipped outline
  ops::drawRect(290, 210, 60, 60, 0x07E0),
  ops::drawRect(-100, 100, 150, 30, 0x001F),   // left edge off-screen
  ops::drawRect(100, -5, 80, 250, 0xF81F),     // top/bottom off-screen
  ops::drawRect(350, 100, 20, 20, 0x07FF),     // fully off-screen
};

inline constexpr GfxOp kLinesBasic[] = {
  ops::kBase,
  ops::line(0, 0, 319, 239, 0xF800),           // main diagonal
  ops::line(319, 0, 0, 239, 0x07E0),           // anti-diagonal
  ops::line(160, 0, 160, 239, 0x001F),         // vertical
  ops::line(0, 120, 319, 120, 0xF81F),         // horizontal
  ops::line(50, 50, 51, 51, 0xFFE0),           // single step
  ops::line(100, 100, 100, 100, 0x0000),       // single point
  ops::line(20, 200, 300, 30, 0x07FF),         // shallow
  ops::line(300, 20, 20, 200, 0xF800),         // steep (reverse)
  ops::line(159, 239, 161, 0, 0x07E0),         // near-vertical
  ops::line(0, 119, 319, 121, 0x001F),         // near-horizontal
};

inline constexpr GfxOp kLinesClip[] = {
  ops::kBase,
  ops::line(-100, -100, 400, 350, 0xF800),     // crosses whole screen, both ends off
  ops::line(-50, 120, 50, 120, 0x07E0),        // enters from left
  ops::line(270, 100, 400, 100, 0x001F),       // exits right
  ops::line(160, -80, 160, 50, 0xF81F),        // enters from top
  ops::line(100, 200, 100, 320, 0xFFE0),       // exits bottom
  ops::line(-200, -200, -150, -150, 0x0000),   // fully off-screen
  ops::line(400, 400, 500, 500, 0x07FF),       // fully off-screen (far)
};

inline constexpr GfxOp kHLineVLine[] = {
  ops::kBase,
  ops::hline(0, 0, 320, 0xF800),
  ops::hline(0, 239, 320, 0x07E0),
  ops::vline(0, 0, 240, 0x001F),
  ops::vline(319, 0, 240, 0xF81F),
  ops::hline(100, 50, 0, 0xFFE0),              // zero length
  ops::vline(100, 50, 0, 0x0000),
  ops::hline(-10, 80, 30, 0x07FF),             // clipped left
  ops::hline(300, 90, 50, 0xF800),             // clipped right
  ops::vline(150, -10, 40, 0x07E0),            // clipped top
  ops::vline(151, 220, 40, 0x001F),            // clipped bottom
  ops::hline(50, 120, 220, 0xF81F),
  ops::vline(160, 20, 200, 0xFFE0),
};

inline constexpr GfxOp kCirclesOutline[] = {
  ops::kBase,
  ops::circle(160, 120, 1, 0xF800),
  ops::circle(160, 120, 2, 0x07E0),
  ops::circle(60, 60, 3, 0x001F),
  ops::circle(260, 60, 17, 0xF81F),
  ops::circle(160, 120, 60, 0xFFE0),
  ops::circle(40, 200, 119, 0x0000),           // r = max for 240 height
  ops::circle(0, 0, 50, 0xF800),              // center at corner
  ops::circle(319, 239, 30, 0x07E0),          // center at opposite corner
  ops::circle(160, 120, 0, 0x001F),           // r=0 -> no-op
  ops::circle(160, 120, -5, 0xF81F),          // r<0 -> no-op
  ops::circle(400, 100, 40, 0xFFE0),          // fully off-screen
};

inline constexpr GfxOp kCirclesFill[] = {
  ops::kBase,
  ops::fcircle(160, 120, 1, 0xF800),
  ops::fcircle(160, 120, 2, 0x07E0),
  ops::fcircle(60, 60, 10, 0x001F),
  ops::fcircle(260, 60, 40, 0xF81F),
  ops::fcircle(160, 120, 100, 0xFFE0),
  ops::fcircle(0, 239, 80, 0x0000),           // center at corner
  ops::fcircle(319, 0, 60, 0xF800),
  ops::fcircle(160, 120, 0, 0x07E0),
  ops::fcircle(500, 500, 50, 0x001F),        // fully off-screen
};

inline constexpr GfxOp kTriangles[] = {
  ops::kBase,
  ops::triangle(10, 10, 100, 200, 200, 30, 0xF800),
  ops::triangle(200, 30, 300, 100, 150, 220, 0x07E0),
  ops::triangle(50, 180, 150, 180, 100, 100, 0x001F),   // flat base
  ops::triangle(250, 20, 250, 200, 310, 110, 0xF81F),   // vertical edge
  ops::triangle(0, 0, 319, 239, 0, 239, 0xFFE0),        // half-screen
  ops::triangle(-50, -50, 100, 50, 20, 200, 0x0000),    // clipped
  ops::triangle(280, 150, 400, 200, 350, 300, 0x07FF),  // fully off-screen
  ops::triangle(160, 20, 161, 121, 159, 121, 0xF800),   // thin sliver
};

inline constexpr GfxOp kMixedFrame[] = {
  ops::kBase,
  ops::fillRect(0, 200, 320, 40, 0x001F),             // ground band
  ops::fcircle(80, 100, 50, 0xF800),
  ops::circle(80, 100, 55, 0xFFFF),
  ops::drawRect(180, 40, 120, 90, 0xFFE0),
  ops::fillRect(190, 50, 100, 70, 0x07E0),
  ops::line(0, 0, 319, 239, 0x0000),
  ops::line(319, 0, 0, 239, 0xF81F),
  ops::triangle(240, 150, 310, 190, 250, 230, 0x07FF),
  ops::hline(10, 190, 300, 0x0000),
  ops::vline(160, 5, 190, 0xF800),
  ops::circle(280, 20, 15, 0x07E0),
};

// ---- blit scenes (fixtures: slot 0 = flame_sprite.bmp 32x48,
// slot 1 = wood.bmp 64x64; wood key color 0x5A27 occurs often) ----

inline constexpr GfxOp kBlitBasic[] = {
  ops::kBase,
  ops::blit(0, 10, 10, -1, 1.0f),                // opaque flame
  ops::blit(1, 100, 50, -1, 1.0f),               // opaque wood
  ops::blit(1, 280, 200, -1, 1.0f),              // clipped bottom-right corner
  ops::blit(0, -10, 100, -1, 1.0f),              // clipped left edge
  ops::blit(1, 50, -20, -1, 1.0f),               // clipped top edge
  ops::blit(0, 400, 100, -1, 1.0f),              // fully off-screen right
  ops::blit(0, -100, -100, -1, 1.0f),            // fully off-screen top-left
  ops::blit(1, 160, 120, -1, 1.0f, 0, 0, -1, -1, GFX2D_ALIGN_H_CENTER | GFX2D_ALIGN_V_CENTER),
  ops::blit(1, 310, 50, -1, 1.0f, 0, 0, -1, -1, GFX2D_ALIGN_H_RIGHT),
};

inline constexpr GfxOp kBlitKeyed[] = {
  ops::kBase,
  ops::fillRect(0, 0, 320, 240, 0x07E0),         // green backdrop shows through key holes
  ops::blit(1, 20, 20, 0x5A27, 1.0f),            // keyed wood: 0x5A27 pixels skipped
  ops::blit(1, 150, 20, 0x39E7, 1.0f),           // different key color
  ops::blit(0, 250, 30, 0x0000, 1.0f),           // flame: black background keyed out
};

inline constexpr GfxOp kBlitAlpha[] = {
  ops::kBase,
  ops::fillRect(0, 100, 320, 140, 0xF800),       // red field for blending
  ops::blit(1, 20, 20, -1, 1.0f),                // opaque wood (no blend)
  ops::blit(1, 100, 120, -1, 0.5f),              // half-blended wood over red
  ops::blit(1, 180, 120, -1, 0.25f),             // quarter wood
  ops::blit(0, 250, 120, -1, 0.75f),             // flame mostly opaque
  ops::blit(1, 20, 120, -1, 0.0f),               // alpha 0 -> no-op
  ops::blit(1, 60, 120, -1, -0.5f),              // negative alpha -> no-op
};

inline constexpr GfxOp kBlitSubRect[] = {
  ops::kBase,
  // wood 64x64 treated as a 2x2 grid of 32x32 frames
  ops::blit(1, 10, 10, -1, 1.0f, 0, 0, 32, 32),    // frame 0
  ops::blit(1, 80, 10, -1, 1.0f, 32, 0, 32, 32),   // frame 1
  ops::blit(1, 150, 10, -1, 1.0f, 0, 32, 32, 32),  // frame 2
  ops::blit(1, 220, 10, -1, 1.0f, 32, 32, 32, 32), // frame 3
  ops::blit(1, 10, 80, -1, 1.0f, 16, 16, 40, 40),  // arbitrary sub-rect
  ops::blit(1, 100, 80, -1, 1.0f, 48, 48, 32, 32), // sub-rect clipped by source edge
  ops::blit(1, 200, 80, -1, 1.0f, 60, 60, 10, 10), // tiny corner sub-rect
};

inline constexpr GfxOp kBlitOverlap[] = {
  ops::kBase,
  ops::fillRect(50, 50, 200, 140, 0x001F),       // blue panel under everything
  ops::blit(1, 60, 60, -1, 1.0f),                // wood
  ops::blit(0, 100, 90, 0x0000, 1.0f),           // flame keyed, overlapping wood
  ops::blit(1, 150, 100, -1, 0.6f),              // blended wood over wood+flame
  ops::circle(250, 100, 30, 0xFFE0),             // primitive over blits
  ops::blit(0, 230, 150, -1, 0.5f),              // blended flame over circle
};

// ---- text scenes (Font5x7Fixed; runners load it before ops) ----
// Text op p[] = {x, y, sizeOverride(0=scene), datumOverride(-1=scene)};
// color from op.color; size/datum defaults from the scene.

inline constexpr char kTextStrings[] =
  "Hello World!\0"          // 0
  "PEPit T-HMI\0"           // 13
  "5x7 fixed font\0"        // 25
  "The quick brown fox 0123456789\0"  // 40
  // Offsets below land MID-string on purpose: each datum op draws a different
  // suffix of this one concatenation — not missing separators.
  "datum0datum1datum2datum4datum6datum7datum8datum10\0";  // 71

inline constexpr GfxOp kTextBasic[] = {
  ops::kBase,
  ops::text(0, 10, 10, 0x0000),
  ops::text(13, 100, 60, 0xF800),
  ops::text(25, 180, 120, 0x001F),
  ops::text(40, 10, 200, 0x07E0),
};

inline constexpr GfxOp kTextSizes[] = {
  ops::kBase,
  ops::text(0, 10, 20, 0x0000, 1),
  ops::text(0, 10, 60, 0xF800, 2),
  ops::text(0, 10, 120, 0x001F, 3),
  ops::text(25, 10, 190, 0x07E0, 2),
};

inline constexpr GfxOp kTextDatums[] = {
  ops::kBase,
  ops::text(71, 160, 30, 0x0000, 1, 0),
  ops::text(71 + 6, 160, 60, 0xF800, 1, 1),
  ops::text(71 + 12, 160, 90, 0x001F, 1, 2),
  ops::text(71 + 18, 160, 120, 0x07E0, 1, 4),
  ops::text(71 + 24, 160, 150, 0xF81F, 1, 6),
  ops::text(71 + 30, 160, 180, 0xFFE0, 1, 7),
  ops::text(71 + 36, 160, 210, 0x0000, 1, 8),
  ops::text(71 + 42, 160, 235, 0xF800, 1, 10),
};

inline constexpr GfxOp kTextClip[] = {
  ops::kBase,
  ops::text(0, -20, 10, 0x0000),        // clipped left
  ops::text(13, 290, 40, 0xF800),       // clipped right
  ops::text(25, 100, 232, 0x001F),      // clipped bottom
  ops::text(40, 50, -8, 0x07E0),        // clipped top
  ops::text(0, 400, 100, 0xF81F),       // fully off-screen
  ops::fillRect(120, 100, 80, 40, 0x001F),
  ops::text(25, 130, 110, 0xFFFF),      // white text on blue panel
};

inline constexpr GfxOp kTextOverBlit[] = {
  ops::kBase,
  ops::blit(1, 20, 20, -1, 1.0f),       // wood panel
  ops::text(0, 30, 30, 0x0000),         // text over wood
  ops::fcircle(220, 100, 60, 0x07E0),
  ops::text(13, 160, 90, 0xFFFF),       // white over green circle
  ops::text(25, 100, 150, 0xF800, 2),   // scaled text over white bg
};

// ---- UTF-8 / remaining-datum / size-4..7 / shaded scenes ----
// The fork's drawString + textWidth decode UTF-8 (2-/3-byte sequences; 3-byte
// U+20AC '€' is out of the font range and skips without advancing). The Lua
// wrappers substitute '€' with '¶' (0xB6, a real glyph), and production strings
// carry 'ü' (0xFC) — both pinned here. Datums 3/5/9/11 and sizes 4..7 complete
// the datum switch / size coverage the ASCII scenes leave open.

inline constexpr char kUtf8Strings[] =
  "Zurück\0"        // 0  — 'ü' = 0xC3 0xBC (2-byte, in-range glyph)
  "Grüner Helm\0"   // 8  — TC/MC centering through a UTF-8 textWidth
  "A€B\0"           // 21 — '€' = 0xE2 0x82 0xAC (3-byte, out of range -> skip)
  "50€\0";          // 27

inline constexpr GfxOp kTextUtf8[] = {
  ops::kBase,
  ops::text(0, 10, 10, 0x0000),            // "Zurück" TL size 1
  ops::text(8, 160, 40, 0xF800, 2, 1),     // "Grüner Helm" TC size 2 (UTF-8 cwidth)
  ops::text(21, 10, 80, 0x001F),           // "A€B" — 3-byte skip between glyphs
  ops::text(27, 100, 120, 0x07E0, 3, 4),   // "50€" MC size 3 (UTF-8 width centering)
};

inline constexpr GfxOp kTextSizes47[] = {
  ops::kBase,
  ops::text(0, 10, 15, 0x0000, 4),   // "Zurück" size 4
  ops::text(0, 10, 55, 0xF800, 5),   // size 5
  ops::text(8, 10, 100, 0x001F, 6),  // "Grüner Helm" size 6 (clipped right — fine)
  ops::text(0, 10, 150, 0x07E0, 7),  // size 7 = the setTextSize clamp ceiling
};

inline constexpr GfxOp kTextDatumsRest[] = {
  ops::kBase,
  ops::text(0, 160, 30, 0x0000, 1, 3),    // ML_DATUM
  ops::text(0, 160, 60, 0xF800, 1, 5),    // MR_DATUM
  ops::text(0, 160, 90, 0x001F, 1, 9),    // L_BASELINE (printShaded / HUD contract)
  ops::text(0, 160, 130, 0xFFE0, 2, 11),  // R_BASELINE size 2
  ops::text(13, 20, 180, 0x07E0, 1, 9),   // L_BASELINE near the left edge
};

inline constexpr char kShadedStrings[] =
  "128/456\0"   // 0 — the physio HUD printShaded strings
  "OK\0";       // 8

inline constexpr GfxOp kShadedText[] = {
  ops::kBase,
  ops::shadedText(0, 40, 60, 1, 0xFFFF, 0x0000),         // strength 1, white on black
  ops::shadedText(0, 40, 100, 2, 0xFFFF, 0xF800, 2),     // strength 2, size 2
  ops::shadedText(8, 200, 150, 1, 0x0000, 0xFFFF),       // inverted (black on white)
  ops::shadedText(0, 100, 200, 3, 0x07E0, 0x001F),       // strength 3 (4x4 shadow grid)
};

// ---- scaled / transformed blit scenes ----
// Matrix for the xform scenes follows the game wrapper formula
// {c*scaleX, -s, s, c*scaleY} (runners build it from angleRad).

inline constexpr GfxOp kBlitScaled[] = {
  ops::kBase,
  ops::blitScaled(1, 10, 10, 2.0f, 2.0f),                       // wood 2x
  ops::blitScaled(1, 150, 10, 0.5f, 0.5f),                      // wood half
  ops::blitScaled(1, 200, 10, -1.0f, 1.0f),                     // mirrored x
  ops::blitScaled(1, 200, 100, 1.0f, -1.0f),                    // mirrored y
  ops::blitScaled(1, 20, 120, 1.5f, 2.5f),                      // anisotropic
  ops::blitScaled(0, 150, 120, 3.0f, 3.0f),                     // flame 3x
  ops::blitScaled(1, 315, 60, 1.0f, 1.0f, -1, -1, -1, 1.0f, GFX2D_ALIGN_H_RIGHT),
  ops::blitScaled(0, 100, 235, 2.0f, 2.0f, -1, -1, -1, 1.0f, GFX2D_ALIGN_V_BOTTOM),
  ops::blitScaled(1, 60, 180, 1.0f, 1.0f, -1, -1, -1, 0.5f),    // half-alpha (clips into ground?)
  ops::blitScaled(1, -20, 60, 2.0f, 2.0f),                      // partially off-screen left
};

inline constexpr GfxOp kBlitTransformed[] = {
  ops::kBase,
  ops::blitXform(1, 80, 80, 0.52359877559829887f),              // wood 30 deg
  ops::blitXform(1, 220, 80, 1.5707963267948966f),             // wood 90 deg
  ops::blitXform(1, 160, 180, 0.78539816339744831f, 1.5f, 1.5f), // 45 deg + scale
  ops::blitXform(0, 290, 180, 0.52359877559829887f, 1.0f, 1.0f, 0x0000), // keyed flame
  ops::blitXform(1, 40, 190, 0.52359877559829887f, 1.0f, 1.0f, -1, -1, -1, 0, 0.6f), // alpha 0.6
  ops::blitXform(1, 350, 20, 0.52359877559829887f),            // mostly off-screen right
};

// ---- offscreen immediate path: primitives drawn into sprite slot 1,
// then blitted to the screen (spec 4.3: immediate, full-buffer, no band clip).
inline constexpr GfxOp kOffscreenPre[] = {
  ops::fillRect(8, 8, 48, 24, 0x0000),
  ops::drawRect(4, 4, 56, 40, 0xF800),
  ops::hline(2, 50, 60, 0x001F),
  ops::vline(60, 2, 60, 0x07E0),
  ops::line(0, 0, 63, 63, 0xFFE0),
  ops::circle(32, 32, 12, 0x0000),
  ops::fcircle(52, 12, 6, 0xF81F),
  ops::triangle(4, 60, 20, 44, 36, 60, 0x001F),
};

inline constexpr GfxOp kOffscreenBlit[] = {
  ops::kBase,
  ops::blit(1, 20, 20, -1, 1.0f),        // opaque drawn sprite
  ops::blit(1, 150, 80, -1, 0.5f),       // half-blended drawn sprite
  ops::blit(0, 240, 20, 0x0000, 1.0f),   // keyed flame untouched
};

inline constexpr GfxScene kScenes[] = {
  {"fillrect_basic", kFillRectBasic, sizeof(kFillRectBasic)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"fillrect_clip", kFillRectClip, sizeof(kFillRectClip)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"drawrect_basic", kDrawRectBasic, sizeof(kDrawRectBasic)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"drawrect_clip", kDrawRectClip, sizeof(kDrawRectClip)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"lines_basic", kLinesBasic, sizeof(kLinesBasic)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"lines_clip", kLinesClip, sizeof(kLinesClip)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"hline_vline", kHLineVLine, sizeof(kHLineVLine)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"circles_outline", kCirclesOutline, sizeof(kCirclesOutline)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"circles_fill", kCirclesFill, sizeof(kCirclesFill)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"triangles", kTriangles, sizeof(kTriangles)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"mixed_frame", kMixedFrame, sizeof(kMixedFrame)/sizeof(GfxOp), "", 0xFFFF, 1, 0, {"", "", "", ""}, 0},
  {"blit_basic", kBlitBasic, sizeof(kBlitBasic)/sizeof(GfxOp), "", 0xFFFF, 1, 0,
   {"flame_sprite.bmp", "wood.bmp", "", ""}, 2},
  {"blit_keyed", kBlitKeyed, sizeof(kBlitKeyed)/sizeof(GfxOp), "", 0xFFFF, 1, 0,
   {"flame_sprite.bmp", "wood.bmp", "", ""}, 2},
  {"blit_alpha", kBlitAlpha, sizeof(kBlitAlpha)/sizeof(GfxOp), "", 0xFFFF, 1, 0,
   {"flame_sprite.bmp", "wood.bmp", "", ""}, 2},
  {"blit_subrect", kBlitSubRect, sizeof(kBlitSubRect)/sizeof(GfxOp), "", 0xFFFF, 1, 0,
   {"flame_sprite.bmp", "wood.bmp", "", ""}, 2},
  {"blit_overlap", kBlitOverlap, sizeof(kBlitOverlap)/sizeof(GfxOp), "", 0xFFFF, 1, 0,
   {"flame_sprite.bmp", "wood.bmp", "", ""}, 2},
  {"text_basic", kTextBasic, sizeof(kTextBasic)/sizeof(GfxOp), kTextStrings, 0x0000, 1, 0,
   {"", "", "", ""}, 0},
  {"text_sizes", kTextSizes, sizeof(kTextSizes)/sizeof(GfxOp), kTextStrings, 0x0000, 1, 0,
   {"", "", "", ""}, 0},
  {"text_datums", kTextDatums, sizeof(kTextDatums)/sizeof(GfxOp), kTextStrings, 0x0000, 1, 0,
   {"", "", "", ""}, 0},
  {"text_clip", kTextClip, sizeof(kTextClip)/sizeof(GfxOp), kTextStrings, 0x0000, 1, 0,
   {"", "", "", ""}, 0},
  {"text_over_blit", kTextOverBlit, sizeof(kTextOverBlit)/sizeof(GfxOp), kTextStrings, 0x0000, 1, 0,
   {"flame_sprite.bmp", "wood.bmp", "", ""}, 2},
  {"text_utf8", kTextUtf8, sizeof(kTextUtf8)/sizeof(GfxOp), kUtf8Strings, 0x0000, 1, 0,
   {"", "", "", ""}, 0},
  {"text_sizes47", kTextSizes47, sizeof(kTextSizes47)/sizeof(GfxOp), kUtf8Strings, 0x0000, 1, 0,
   {"", "", "", ""}, 0},
  {"text_datums_rest", kTextDatumsRest, sizeof(kTextDatumsRest)/sizeof(GfxOp), kTextStrings, 0x0000, 1, 0,
   {"", "", "", ""}, 0},
  {"shaded_text", kShadedText, sizeof(kShadedText)/sizeof(GfxOp), kShadedStrings, 0x0000, 1, 0,
   {"", "", "", ""}, 0},
  {"blit_scaled", kBlitScaled, sizeof(kBlitScaled)/sizeof(GfxOp), "", 0xFFFF, 1, 0,
   {"flame_sprite.bmp", "wood.bmp", "", ""}, 2},
  {"blit_transformed", kBlitTransformed, sizeof(kBlitTransformed)/sizeof(GfxOp), "", 0xFFFF, 1, 0,
   {"flame_sprite.bmp", "wood.bmp", "", ""}, 2},
  {"offscreen_draw", kOffscreenBlit, sizeof(kOffscreenBlit)/sizeof(GfxOp), "", 0xFFFF, 1, 0,
   {"flame_sprite.bmp", "wood.bmp", "", ""}, 2,
   kOffscreenPre, sizeof(kOffscreenPre)/sizeof(GfxOp), 1},
};

constexpr int kSceneCount = sizeof(kScenes) / sizeof(GfxScene);

#ifndef GFX2D_FIXTURE_DIR
#define GFX2D_FIXTURE_DIR ""
#endif

// Copy a scene's fixture BMPs from GFX2D_FIXTURE_DIR into the SD root
// (idempotent; call after setting the SD root, before loading sprites).
inline void copySceneFixtures(const std::string& sdRoot) {
  for (int s = 0; s < kSceneCount; s++) {
    for (int i = 0; i < kScenes[s].spriteCount; i++) {
      std::string src = std::string(GFX2D_FIXTURE_DIR) + "/" + kScenes[s].spriteFiles[i];
      std::string dst = sdRoot + "/" + kScenes[s].spriteFiles[i];
      if (!std::filesystem::exists(dst)) {
        std::filesystem::copy_file(src, dst, std::filesystem::copy_options::none);
      }
    }
  }
}

}  // namespace golden_scenes

#endif  // GOLDEN_SCENES_HPP