#include "gfx2d.hpp"

#include <cstdlib>
#include <utility>

// Primitive kernels are ported 1:1 from the TFT_eSPI fork (ShapoGFX-derived,
// MIT) so host output is pixel-identical; the golden files under
// PEPitCompat/tests/golden/ are the gate. Clip model mapping: fork viewport
// (_vpX,_vpY,_vpW,_vpH exclusive) == gfx2d clip (cx0,cy0,cx1,cy1 inclusive).

namespace gfx2d {

// Target pixels are stored in PANEL byte order (RGB565 big-endian as seen on
// the wire): the fork's sprite pushColor() byte-swaps at 16 bpp and
// engine3d's fb3D raster writes __builtin_bswap16(). Callers pass native
// RGB565 colors; present paths consume this order directly.
inline uint16_t panelOrder(uint32_t color) {
  return __builtin_bswap16((uint16_t)color);
}

Target makeTarget(uint16_t* pixels, int16_t w, int16_t h) {
  Target t;
  t.pixels = pixels;
  t.w = w;
  t.h = h;
  t.cx0 = 0;
  t.cy0 = 0;
  t.cx1 = w - 1;
  t.cy1 = h - 1;
  return t;
}

void setClip(Target& t, int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
  t.cx0 = x0;
  t.cy0 = y0;
  t.cx1 = x1;
  t.cy1 = y1;
}

namespace {

// Fork viewport bounds derived from the inclusive clip rect.
inline int32_t vpX(const Target& t) { return t.cx0; }
inline int32_t vpY(const Target& t) { return t.cy0; }
inline int32_t vpW(const Target& t) { return (int32_t)t.cx1 + 1; }
inline int32_t vpH(const Target& t) { return (int32_t)t.cy1 + 1; }

inline uint16_t* pix(Target& t, int32_t x, int32_t y) {
  return t.pixels + (size_t)y * (size_t)t.w + (size_t)x;
}

}  // namespace

void drawPixel(Target& t, int32_t x, int32_t y, uint32_t color) {
  if ((x < vpX(t)) || (y < vpY(t)) || (x >= vpW(t)) || (y >= vpH(t))) return;
  *pix(t, x, y) = panelOrder(color);
}

void fillScreen(Target& t, uint32_t color) {
  fillRect(t, 0, 0, t.w, t.h, color);
}

void fillRect(Target& t, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
  if ((x >= vpW(t)) || (y >= vpH(t))) return;

  if (x < vpX(t)) { w += x - vpX(t); x = vpX(t); }
  if (y < vpY(t)) { h += y - vpY(t); y = vpY(t); }

  if ((x + w) > vpW(t)) w = vpW(t) - x;
  if ((y + h) > vpH(t)) h = vpH(t) - y;

  if ((w < 1) || (h < 1)) return;

  const uint16_t c = panelOrder(color);
  for (int32_t row = 0; row < h; row++) {
    uint16_t* dst = pix(t, x, y + row);
    for (int32_t col = 0; col < w; col++) dst[col] = c;
  }
}

void drawFastHLine(Target& t, int32_t x, int32_t y, int32_t w, uint32_t color) {
  if ((y < vpY(t)) || (x >= vpW(t)) || (y >= vpH(t))) return;

  if (x < vpX(t)) { w += x - vpX(t); x = vpX(t); }
  if ((x + w) > vpW(t)) w = vpW(t) - x;
  if (w < 1) return;

  uint16_t* dst = pix(t, x, y);
  const uint16_t c = panelOrder(color);
  for (int32_t i = 0; i < w; i++) dst[i] = c;
}

void drawFastVLine(Target& t, int32_t x, int32_t y, int32_t h, uint32_t color) {
  if ((x < vpX(t)) || (x >= vpW(t)) || (y >= vpH(t))) return;

  if (y < vpY(t)) { h += y - vpY(t); y = vpY(t); }
  if ((y + h) > vpH(t)) h = vpH(t) - y;
  if (h < 1) return;

  uint16_t* dst = pix(t, x, y);
  const uint16_t c = panelOrder(color);
  for (int32_t i = 0; i < h; i++) dst[(size_t)i * t.w] = c;
}

void drawRect(Target& t, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
  drawFastHLine(t, x, y, w, color);
  drawFastHLine(t, x, y + h - 1, w, color);
  drawFastVLine(t, x, y + 1, h - 2, color);
  drawFastVLine(t, x + w - 1, y + 1, h - 2, color);
}

void drawLine(Target& t, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color) {
  bool steep = abs(y1 - y0) > abs(x1 - x0);
  if (steep) {
    std::swap(x0, y0);
    std::swap(x1, y1);
  }
  if (x0 > x1) {
    std::swap(x0, x1);
    std::swap(y0, y1);
  }

  int32_t dx = x1 - x0, dy = abs(y1 - y0);
  int32_t err = dx >> 1, ystep = -1, xs = x0, dlen = 0;
  if (y0 < y1) ystep = 1;

  if (steep) {
    for (; x0 <= x1; x0++) {
      dlen++;
      err -= dy;
      if (err < 0) {
        if (dlen == 1) drawPixel(t, y0, xs, color);
        else drawFastVLine(t, y0, xs, dlen, color);
        dlen = 0;
        y0 += ystep; xs = x0 + 1;
        err += dx;
      }
    }
    if (dlen) drawFastVLine(t, y0, xs, dlen, color);
  } else {
    for (; x0 <= x1; x0++) {
      dlen++;
      err -= dy;
      if (err < 0) {
        if (dlen == 1) drawPixel(t, xs, y0, color);
        else drawFastHLine(t, xs, y0, dlen, color);
        dlen = 0;
        y0 += ystep; xs = x0 + 1;
        err += dx;
      }
    }
    if (dlen) drawFastHLine(t, xs, y0, dlen, color);
  }
}

void drawCircle(Target& t, int32_t x0, int32_t y0, int32_t r, uint32_t color) {
  if (r <= 0) return;

  int32_t f     = 1 - r;
  int32_t ddF_y = -2 * r;
  int32_t ddF_x = 1;
  int32_t xs    = -1;
  int32_t xe    = 0;
  int32_t len   = 0;

  bool first = true;
  do {
    while (f < 0) {
      ++xe;
      f += (ddF_x += 2);
    }
    f += (ddF_y += 2);

    if (xe - xs > 1) {
      if (first) {
        len = 2 * (xe - xs) - 1;
        drawFastHLine(t, x0 - xe, y0 + r, len, color);
        drawFastHLine(t, x0 - xe, y0 - r, len, color);
        drawFastVLine(t, x0 + r, y0 - xe, len, color);
        drawFastVLine(t, x0 - r, y0 - xe, len, color);
        first = false;
      } else {
        len = xe - xs++;
        drawFastHLine(t, x0 - xe, y0 + r, len, color);
        drawFastHLine(t, x0 - xe, y0 - r, len, color);
        drawFastHLine(t, x0 + xs, y0 - r, len, color);
        drawFastHLine(t, x0 + xs, y0 + r, len, color);

        drawFastVLine(t, x0 + r, y0 + xs, len, color);
        drawFastVLine(t, x0 + r, y0 - xe, len, color);
        drawFastVLine(t, x0 - r, y0 - xe, len, color);
        drawFastVLine(t, x0 - r, y0 + xs, len, color);
      }
    } else {
      ++xs;
      drawPixel(t, x0 - xe, y0 + r, color);
      drawPixel(t, x0 - xe, y0 - r, color);
      drawPixel(t, x0 + xs, y0 - r, color);
      drawPixel(t, x0 + xs, y0 + r, color);

      drawPixel(t, x0 + r, y0 + xs, color);
      drawPixel(t, x0 + r, y0 - xe, color);
      drawPixel(t, x0 - r, y0 - xe, color);
      drawPixel(t, x0 - r, y0 + xs, color);
    }
    xs = xe;
  } while (xe < --r);
}

void fillCircle(Target& t, int32_t x0, int32_t y0, int32_t r, uint32_t color) {
  int32_t x  = 0;
  int32_t dx = 1;
  int32_t dy = r + r;
  int32_t p  = -(r >> 1);

  drawFastHLine(t, x0 - r, y0, dy + 1, color);

  while (x < r) {
    if (p >= 0) {
      drawFastHLine(t, x0 - x, y0 + r, dx, color);
      drawFastHLine(t, x0 - x, y0 - r, dx, color);
      dy -= 2;
      p -= dy;
      r--;
    }

    dx += 2;
    p += dx;
    x++;

    drawFastHLine(t, x0 - r, y0 + x, dy + 1, color);
    drawFastHLine(t, x0 - r, y0 - x, dy + 1, color);
  }
}

// gfxHandler::fillQuad scanline, ported line-for-line; fillTriangle ==
// fillQuad with (x3,y3) == (x2,y2).
void fillTriangle(Target& t, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                  int32_t x2, int32_t y2, uint32_t color) {
  int32_t x3 = x2, y3 = y2;

  if (y0 < y1) { std::swap(y0, y1); std::swap(x0, x1); }
  if (y2 < y3) { std::swap(y2, y3); std::swap(x2, x3); }  // never true (y3 == y2)
  if (y0 < y2) { std::swap(y0, y2); std::swap(x0, x2); }
  if (y1 < y2) { std::swap(y1, y2); std::swap(x1, x2); }

  int32_t x4 = x0 + (x2 - x0) * (y1 - y0) / (y2 - y0);
  int32_t x5 = x1 + (x3 - x1) * (y2 - y1) / (y3 - y1);
  if ((x5 > x2) == (x4 > x1)) {
    std::swap(x2, x5);
  }
  int32_t y, a, b;
  for (y = y0; y <= y1; y++) {
    a = x0 + (x4 - x0) * (y - y0) / (y1 - y0);
    b = x0 + (x1 - x0) * (y - y0) / (y1 - y0);
    if (a > b) std::swap(a, b);
    drawFastHLine(t, a, y, b - a, color);
  }
  for (; y <= y2; y++) {
    a = x4 + (x2 - x4) * (y - y1) / (y2 - y1);
    b = x1 + (x5 - x1) * (y - y1) / (y2 - y1);
    if (a > b) std::swap(a, b);
    drawFastHLine(t, a, y, b - a, color);
  }
  for (; y <= y3; y++) {
    a = x2 + (x3 - x2) * (y - y2) / (y3 - y2);
    b = x5 + (x3 - x5) * (y - y2) / (y3 - y2);
    if (a > b) std::swap(a, b);
    drawFastHLine(t, a, y, b - a, color);
  }
}

// ---- sprite slot table (SPRITE_COUNT_LIMIT semantics) ----

namespace {
Sprite g_sprites[GFX2D_SPRITE_LIMIT];
}

Sprite& gfxSpriteAt(int16_t handle) {
  return g_sprites[handle];
}

bool gfxSpriteCreated(int16_t handle) {
  return (handle >= 0) && (handle < GFX2D_SPRITE_LIMIT) && g_sprites[handle].pixels != nullptr;
}

int16_t gfxSpriteFindFree() {
  for (int16_t i = 0; i < GFX2D_SPRITE_LIMIT; i++) {
    if (g_sprites[i].pixels == nullptr) return i;
  }
  return -1;
}

void gfxSpriteFree(Sprite& s) {
  if (s.owned && s.pixels) {
    free(s.pixels);
  }
  s = Sprite{};
}

}  // namespace gfx2d