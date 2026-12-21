#include "gfx2d.hpp"

#include <SD_MMC.h>
#include <FS.h>
#include <algorithm>
#include <cstdlib>
#include <utility>
#include <vector>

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

// ---- BMP loading (port of gfxHandler loadBmpAnim/parseBitmapLine) ----

namespace {

#define BMP16_ALPHA_FLAG_OFFSET 0x43

inline uint16_t swapBytes16(uint32_t a) {
  return (uint16_t)(((a & 0xFF) << 8) | ((a & 0xFF00) >> 8));
}

inline uint16_t composeRgb565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

uint16_t read16(fs::File& f) {
  uint16_t result;
  ((uint8_t*)&result)[0] = f.read();  // LSB
  ((uint8_t*)&result)[1] = f.read();  // MSB
  return result;
}

uint32_t read32(fs::File& f) {
  uint32_t result;
  ((uint8_t*)&result)[0] = f.read();
  ((uint8_t*)&result)[1] = f.read();
  ((uint8_t*)&result)[2] = f.read();
  ((uint8_t*)&result)[3] = f.read();  // MSB
  return result;
}

// Pixels are written in PANEL byte order (see panelOrder()); the 16bpp
// no-alpha path stores BMP bytes as-is (BMP 16-bit files are already in
// panel order), the 24/32bpp paths compose RGB565 then swap.
void parseBitmapLine(fs::File* bmpFS, uint8_t* lineBuffer, uint16_t bytesPerPixel,
                     uint16_t w, bool hasAlpha, uint16_t padding, uint16_t maskingColor,
                     bool enableDitherTransparency, bool oddRow) {
  uint8_t r, g, b, a;
  bmpFS->read(lineBuffer, w * bytesPerPixel);
  uint8_t* bptr = lineBuffer;
  uint16_t* tptr = (uint16_t*)lineBuffer;
  for (uint16_t col = 0; col < w; col++) {
    if (bytesPerPixel == 4) {
      b = *bptr++;
      g = *bptr++;
      r = *bptr++;
      a = *bptr++;
      if (a == 0 || (enableDitherTransparency && (col & 0x01) == oddRow)) {
        *tptr++ = swapBytes16(maskingColor);
      } else {
        uint16_t res = composeRgb565(r, g, b);
        if (res == maskingColor) {
          res = (res & 0xFFDF) | (~res & 0x0020);  // flip lowest green bit
        }
        *tptr++ = swapBytes16(res);
      }
    } else if (bytesPerPixel == 3) {
      if (enableDitherTransparency && (col & 0x01) == oddRow) {
        *tptr++ = swapBytes16(maskingColor);
      } else {
        b = *bptr++;
        g = *bptr++;
        r = *bptr++;
        *tptr++ = swapBytes16(composeRgb565(r, g, b));
      }
    } else if (bytesPerPixel == 2) {
      if (hasAlpha) {
        uint16_t color = (*bptr++);
        color |= (*bptr++) << 8;
        a = (color & 0x8000) >> 15;
        if (a == 0 || (enableDitherTransparency && (col & 0x01) == oddRow)) {
          *tptr++ = swapBytes16(maskingColor);
        } else {
          r = (color & 0xFC00) >> 10;
          g = (color & 0x03E0) >> 5;
          b = (color & 0x001F);
          if (color == maskingColor) {
            g = (g & 0xFFFE) | (~g & 0x1);  // flip lowest green bit
          }
          uint16_t res = (r << 11) | (g << 6) | b;
          *tptr++ = swapBytes16(res);
        }
      } else {
        if (enableDitherTransparency && ((col & 0x01) == oddRow)) {
          bptr++;
          bptr++;
          *tptr++ = swapBytes16(maskingColor);
        } else {
          uint16_t color = (*bptr++) << 8;
          color |= (*bptr++);
          *tptr++ = color;
        }
      }
    }
  }
  if (padding) {
    bmpFS->read((uint8_t*)tptr, padding);
  }
}

}  // namespace

bool gfxSpriteLoadAnimBmp(Sprite* records, int16_t count, const char* path,
                          uint8_t options, uint16_t maskColor) {
  if (!records || count < 1) return false;

  fs::File bmpFS = SD_MMC.open(path);
  if (!bmpFS) {
    bmpFS = SD_MMC.open(path);  // fork retries once
    if (!bmpFS) return false;
  }

  uint16_t headerBytes = read16(bmpFS);
  if (headerBytes != 0x4D42) {
    bmpFS.close();
    return false;
  }
  read32(bmpFS);
  read32(bmpFS);
  uint32_t seekOffset = read32(bmpFS);
  read32(bmpFS);
  uint16_t w = read32(bmpFS);
  uint16_t h = read32(bmpFS);
  uint16_t frameH = h / count;
  if (w < 1 || frameH < 1) {
    bmpFS.close();
    return false;
  }

  uint16_t colorPanes = read16(bmpFS);
  uint16_t bitDepth = read16(bmpFS);
  uint16_t compression = read16(bmpFS);

  if (!((colorPanes == 1) &&
        (((bitDepth == 16) && (compression == 3)) ||
         ((bitDepth == 24) && (compression == 0)) ||
         ((bitDepth == 32) && (compression == 3))))) {
    bmpFS.close();
    return false;
  }

  uint8_t bytesPerPixel = bitDepth / 8;
  bool hasAlpha = (bitDepth == 32);

  uint16_t padding = 0;
  if (bitDepth == 16) {
    bmpFS.seek(BMP16_ALPHA_FLAG_OFFSET);
    hasAlpha = bmpFS.read() == 0x80;
    padding = (4 - ((w * 2) & 0b11)) & 0b11;
  } else if (bitDepth == 24) {
    padding = (4 - ((w * 3) & 0b11)) & 0b11;
  }
  bmpFS.seek(seekOffset);

  std::vector<uint8_t> lineBuffer((size_t)w * bytesPerPixel + padding);

  for (int16_t frameNr = 0; frameNr < count; frameNr++) {
    Sprite& s = records[frameNr];
    gfxSpriteFree(s);
    s.pixels = (uint16_t*)calloc((size_t)w * frameH, sizeof(uint16_t));
    if (!s.pixels) {
      bmpFS.close();
      return false;
    }
    s.w = w;
    s.h = frameH;
    s.owned = true;
    s.key = maskColor;
    s.hasKey = (maskColor != 0xFFFF);

    for (uint16_t row = 0; row < frameH; row++) {
      parseBitmapLine(&bmpFS, lineBuffer.data(), bytesPerPixel, w, hasAlpha,
                      padding, maskColor, options & GFX2D_DITHER_TRANSPARENCY,
                      row & 0x01);
      if (options & GFX2D_FLIPPED_H) {
        std::reverse((uint16_t*)lineBuffer.data(),
                     ((uint16_t*)lineBuffer.data()) + w);
      }
      uint16_t dstRow = (options & GFX2D_FLIPPED_V) ? row : (frameH - 1 - row);
      memcpy(s.pixels + (size_t)dstRow * w, lineBuffer.data(), (size_t)w * 2);
    }
  }

  bmpFS.close();
  return true;
}

bool gfxSpriteLoadBmp(Sprite& s, const char* path, uint8_t options, uint16_t maskColor) {
  return gfxSpriteLoadAnimBmp(&s, 1, path, options, maskColor);
}

bool gfxSpriteLoadAnim(Sprite& s, const char* path, int16_t animFrames,
                       uint8_t options, uint16_t maskColor) {
  // Lua LoadAnimSprite semantics: one BMP (frame grid) in one record; the
  // caller declares frameW/frameH afterwards. Height must divide evenly.
  return gfxSpriteLoadAnimBmp(&s, 1, path, options, maskColor);
}

// ---- blit (port of gfxHandler::drawSprite + fork pushToSprite) ----

namespace {

// Fork ALPHA_BLEND_PIXEL (gfxHandler.cpp), float per channel.
inline uint32_t alphaBlendPixel(uint32_t origP, uint32_t newP, float alpha, float invAlpha) {
  return ((uint32_t)(invAlpha * (origP & 0xF800) + alpha * (newP & 0xF800)) & 0xF800) |
         ((uint32_t)(invAlpha * (origP & 0x07E0) + alpha * (newP & 0x07E0)) & 0x07E0) |
         ((uint32_t)(invAlpha * (origP & 0x001F) + alpha * (newP & 0x001F)) & 0x001F);
}

// One row-run of panel-order pixels, clipped with the fork's PI_CLIP
// semantics (pushImage dest clip; datum is 0 for all game draws).
void blitRunClip(Target& t, int32_t x, int32_t y, int32_t count, const uint16_t* src) {
  if ((x >= vpW(t)) || (y >= vpH(t))) return;
  int32_t skip = 0;
  if (x < vpX(t)) { skip = vpX(t) - x; count -= skip; x = vpX(t); }
  if (y < vpY(t)) return;  // row above the band (dh < 1 in PI_CLIP)
  if ((x + count) > vpW(t)) count = vpW(t) - x;
  if (count < 1) return;
  uint16_t* dst = pix(t, x, y);
  for (int32_t i = 0; i < count; i++) dst[i] = src[skip + i];
}

}  // namespace

void gfxBlitSprite(Target& t, const Sprite& s, int32_t dstX, int32_t dstY,
                   int32_t maskColor, float alpha,
                   int32_t srcX, int32_t srcY, int32_t frameW, int32_t frameH,
                   uint32_t flags) {
  if (!s.pixels) return;

  int32_t srcW = s.w;
  int32_t srcH = s.h;
  frameW = frameW >= 0 && frameW + srcX <= srcW ? frameW : srcW - srcX;
  frameH = frameH >= 0 && frameH + srcY <= srcH ? frameH : srcH - srcY;
  dstX += (flags & GFX2D_ALIGN_H_CENTER) ? -frameW / 2 : ((flags & GFX2D_ALIGN_H_RIGHT) ? -frameW : 0);
  dstY += (flags & GFX2D_ALIGN_V_CENTER) ? -frameH / 2 : ((flags & GFX2D_ALIGN_V_BOTTOM) ? -frameH : 0);

  if (alpha >= 1) {
    // Fork pushToSprite: setWindow() crops the source rect to the sprite
    // bounds, then rows/runs are pushed to the destination (clipped there).
    int32_t xs = srcX, ys = srcY;
    int32_t xe = srcX + frameW - 1, ye = srcY + frameH - 1;
    if (xs < 0) xs = 0;
    if (ys < 0) ys = 0;
    if (xe >= srcW) xe = srcW - 1;
    if (ye >= srcH) ye = srcH - 1;
    if (xs > xe || ys > ye) return;  // fully off source
    int32_t csw = xe - xs + 1, csh = ye - ys + 1;

    if (maskColor != -1) {
      // Keyed path: run-accumulate non-key pixels, push runs (fork
      // pushToSprite transp variant; key compared in panel order).
      uint16_t transp = swapBytes16(maskColor);
      uint16_t runBuf[320];
      uint16_t* run = runBuf;
      std::vector<uint16_t> heapRun;
      if (csw > 320) {
        heapRun.resize((size_t)csw);
        run = heapRun.data();
      }
      for (int32_t y = 0; y < csh; y++) {
        int32_t oy = dstY + y;
        if (oy < vpY(t) || oy >= vpH(t)) continue;
        int32_t ox = dstX;
        int32_t pixelCount = 0;
        for (int32_t x = 0; x < csw; x++) {
          uint16_t rp = s.pixels[(size_t)(xs + x) + (size_t)(ys + y) * srcW];
          if (rp == transp) {
            if (pixelCount) {
              blitRunClip(t, ox, oy, pixelCount, run);
              ox += pixelCount;
              pixelCount = 0;
            }
            ox++;
          } else {
            run[pixelCount++] = rp;
          }
        }
        if (pixelCount) blitRunClip(t, ox, oy, pixelCount, run);
      }
    } else {
      for (int32_t y = 0; y < csh; y++) {
        blitRunClip(t, dstX, dstY + y, csw, s.pixels + (size_t)xs + (size_t)(ys + y) * srcW);
      }
    }
    return;
  } else if (alpha <= 0) {
    return;
  }

  // Alpha path: fork drawSprite blend loop (clips right/bottom only —
  // negative dstX/dstY wrap, matching the fork's address arithmetic).
  int32_t dstW = t.w;
  int32_t dstH = t.h;
  int32_t w = frameW < dstW - dstX ? frameW : dstW - dstX;
  int32_t h = frameH < dstH - dstY ? frameH : dstH - dstY;
  float invAlpha = 1.0f - alpha;
  for (int32_t y = 0; y < h; y++) {
    for (int32_t x = 0; x < w; x++) {
      uint32_t dstAddr = (uint32_t)((dstY + y) * dstW + (dstX + x));
      uint32_t srcPixel = swapBytes16(s.pixels[(size_t)(srcY + y) * srcW + (srcX + x)]);
      if (srcPixel != (uint32_t)maskColor) {
        uint32_t origPixel = swapBytes16(t.pixels[dstAddr]);
        t.pixels[dstAddr] = swapBytes16(alphaBlendPixel(origPixel, srcPixel, alpha, invAlpha));
      }
    }
  }
}

}  // namespace gfx2d