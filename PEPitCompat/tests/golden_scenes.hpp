#ifndef GOLDEN_SCENES_HPP
#define GOLDEN_SCENES_HPP

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include "gfx2d.hpp"  // GFX2D_ALIGN_* / GFX2D_TRANSP_MASK flag values

// Scene ops are interpreted identically by two runners — this is the parity
// gate (spec §7 Phase 1):
//   tools/gfx2d_golden_capture.cpp  renders via the TFT_eSPI fork  -> golden
//   tests/test_gfx2d.cpp            renders via gfx2d              -> memcmp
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
};

struct GfxOp {
  uint8_t kind;
  int32_t p[8];
  uint32_t color;
  uint32_t strIdx;  // byte offset into GfxScene::strings
  float alpha;
  uint32_t flags;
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
inline constexpr GfxOp text(uint32_t strIdx, int32_t x, int32_t y, uint32_t c) {
  return {OP_TEXT, {x, y, 0, 0, 0, 0, 0, 0}, c, strIdx, 1.0f, 0};
}
inline constexpr GfxOp blit(int32_t slot, int32_t dstX, int32_t dstY, int32_t maskColor,
                            float alpha, int32_t srcX = 0, int32_t srcY = 0,
                            int32_t frameW = -1, int32_t frameH = -1, uint32_t flags = 0) {
  return {OP_BLIT, {slot, dstX, dstY, maskColor, srcX, srcY, frameW, frameH},
          0, 0, alpha, flags};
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