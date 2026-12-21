#ifndef GFX2D_HPP
#define GFX2D_HPP

#include <cstdint>

// gfx2d — unified 2D engine (TASK_INFO/stripstreaming spec §5).
// Single source shared by device (T-HMI-PEPmonitor) and host (PEPitCompat).
// RGB565 only. Every primitive is band-clipped against the target clip rect;
// the strip recorder sets the clip to its strip band during replay.
//
// Pixel semantics are frozen against the current TFT_eSPI fork output
// (PEPitCompat/tests/golden/ — captured by tools/gfx2d_golden_capture).

namespace gfx2d {

#define GFX2D_SPRITE_LIMIT 200  // mirrors SPRITE_COUNT_LIMIT slot semantics

struct Target {
  uint16_t* pixels;            // RGB565, row-major, stride = w
  int16_t w, h;                // surface extent (panel or offscreen sprite)
  int16_t cx0, cy0, cx1, cy1;  // inclusive clip rect
};

Target makeTarget(uint16_t* pixels, int16_t w, int16_t h);
void setClip(Target& t, int16_t x0, int16_t y0, int16_t x1, int16_t y1);

// ---- primitives (fork pixel semantics, band-clipped) ----
void drawPixel(Target& t, int32_t x, int32_t y, uint32_t color);
void fillScreen(Target& t, uint32_t color);
void fillRect(Target& t, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);
void drawRect(Target& t, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);
void drawFastHLine(Target& t, int32_t x, int32_t y, int32_t w, uint32_t color);
void drawFastVLine(Target& t, int32_t x, int32_t y, int32_t h, uint32_t color);
void drawLine(Target& t, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color);
void drawCircle(Target& t, int32_t x0, int32_t y0, int32_t r, uint32_t color);
void fillCircle(Target& t, int32_t x0, int32_t y0, int32_t r, uint32_t color);
void fillTriangle(Target& t, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                  int32_t x2, int32_t y2, uint32_t color);

// ---- sprite records ----
// Pixels are RGB565. frameW/frameH == 0 => single frame of w x h.
// Animation frames pack into one buffer, frameCols per row (LoadAnimSprite).
struct Sprite {
  uint16_t* pixels = nullptr;
  int16_t w = 0, h = 0;
  int16_t frameW = 0, frameH = 0;
  int16_t frameCols = 0;
  int16_t frameCount = 0;
  uint16_t key = 0;
  bool hasKey = false;
  bool owned = false;  // gfx2d allocated pixels (gfxSpriteFree releases them)
};

Sprite& gfxSpriteAt(int16_t handle);
bool gfxSpriteCreated(int16_t handle);
int16_t gfxSpriteFindFree();
void gfxSpriteFree(Sprite& s);

// BMP options (mirror gfxHandler.hpp FLIPPED_H/V, DITHER_TRANSPARENCY).
#define GFX2D_FLIPPED_H 0x01
#define GFX2D_FLIPPED_V 0x02
#define GFX2D_DITHER_TRANSPARENCY 0x04

bool gfxSpriteLoadBmp(Sprite& s, const char* path, uint8_t options, uint16_t maskColor);
bool gfxSpriteLoadAnim(Sprite& s, const char* path, int16_t animFrames,
                       uint8_t options, uint16_t maskColor);
// N consecutive records from one BMP whose height = N*frameH (gfxHandler
// loadBmpAnim semantics; gfxSpriteLoadBmp is the N=1 case).
bool gfxSpriteLoadAnimBmp(Sprite* records, int16_t count, const char* path,
                          uint8_t options, uint16_t maskColor);

// ---- blit (gfxHandler::drawSprite semantics) ----
// Blit flags mirror gfxHandler.hpp ALIGN_*/TRANSP_MASK.
#define GFX2D_ALIGN_H_CENTER 0x01
#define GFX2D_ALIGN_H_RIGHT  0x02
#define GFX2D_ALIGN_V_CENTER 0x04
#define GFX2D_ALIGN_V_BOTTOM 0x08
#define GFX2D_TRANSP_MASK    0x10

// maskColor == -1 => opaque path. alpha <= 0 no-op; alpha < 1 blends.
// frameW/frameH < 0 => clamp to source edge (fork drawSprite rule).
void gfxBlitSprite(Target& t, const Sprite& s, int32_t dstX, int32_t dstY,
                   int32_t maskColor, float alpha,
                   int32_t srcX, int32_t srcY, int32_t frameW, int32_t frameH,
                   uint32_t flags);

// ---- text (FreeFont path; datum/size/color state per call) ----
struct TextStyle {
  uint16_t color = 0xFFFF;
  uint8_t size = 1;
  uint8_t datum = 0;  // fork datum codes: 0 TL ... (see fork setTextDatum)
};

void gfxSetFreeFont(const void* gfxFont);  // Font5x7Fixed etc.
void gfxDrawString(Target& t, const char* str, int32_t x, int32_t y, const TextStyle& style);
void gfxMeasureString(const char* str, const TextStyle& style, int32_t* w, int32_t* h);

}  // namespace gfx2d

#endif  // GFX2D_HPP