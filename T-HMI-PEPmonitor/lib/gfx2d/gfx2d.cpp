#include "gfx2d.hpp"

#include <SD_MMC.h>
#include <FS.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#include <esp_heap_caps.h>

// Primitive kernels are ported 1:1 from the fork (ShapoGFX-derived,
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

// Port of the fork's fillTriangle — the Adafruit scanline the fork's
// spr.fillTriangle actually runs (gfxHandler::fillQuad is a DIFFERENT
// algorithm whose sort can leave y2<y1 and divide by zero; the digit
// selector calls spr.fillTriangle, so this must match THAT). Ascending
// sort + the y0==y2 flat case + the y1==y2 / y0==y1 handling keep every
// division denominator non-zero.
void fillTriangle(Target& t, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                  int32_t x2, int32_t y2, uint32_t color) {
  int32_t a, b, y, last;

  // Sort by Y (y0 <= y1 <= y2).
  if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }
  if (y1 > y2) { std::swap(y1, y2); std::swap(x1, x2); }
  if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }

  if (y0 == y2) {  // degenerate: one HLine across the x extent
    a = b = x0;
    if (x1 < a) a = x1;
    else if (x1 > b) b = x1;
    if (x2 < a) a = x2;
    else if (x2 > b) b = x2;
    drawFastHLine(t, a, y0, b - a + 1, color);
    return;
  }

  int32_t dx01 = x1 - x0, dy01 = y1 - y0;
  int32_t dx02 = x2 - x0, dy02 = y2 - y0;
  int32_t dx12 = x2 - x1, dy12 = y2 - y1;
  int32_t sa = 0, sb = 0;

  // Upper part (segments 0-1, 0-2). Flat-bottom (y1==y2) includes the y1
  // scanline here; otherwise it is skipped and handled below (also avoids
  // /0 when y0==y1, flat-top).
  if (y1 == y2) last = y1;
  else last = y1 - 1;

  for (y = y0; y <= last; y++) {
    a = x0 + sa / dy01;
    b = x0 + sb / dy02;
    sa += dx01;
    sb += dx02;
    if (a > b) std::swap(a, b);
    drawFastHLine(t, a, y, b - a + 1, color);
  }

  // Lower part (segments 0-2, 1-2); skipped when y1==y2.
  sa = dx12 * (y - y1);
  sb = dx02 * (y - y0);
  for (; y <= y2; y++) {
    a = x1 + sa / dy12;
    b = x0 + sb / dy02;
    sa += dx12;
    sb += dx02;
    if (a > b) std::swap(a, b);
    drawFastHLine(t, a, y, b - a + 1, color);
  }
}

// ---- sprite slot table (SPRITE_COUNT_LIMIT semantics) ----

namespace {
Sprite g_sprites[GFX2D_SPRITE_LIMIT];
// Out-of-range handles resolve here instead of OOB memory: blits no-op on
// null pixels and frees are no-ops, so a bad recorded slot degrades silently.
Sprite g_emptySprite;
}

Sprite& gfxSpriteAt(int16_t handle) {
  if (handle < 0 || handle >= GFX2D_SPRITE_LIMIT) return g_emptySprite;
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

int16_t gfxSpriteFindFreeRun(int16_t n) {
  if (n <= 0) return -1;
  for (int16_t start = 0; start + n <= GFX2D_SPRITE_LIMIT; start++) {
    bool ok = true;
    for (int16_t i = 0; i < n; i++) {
      if (g_sprites[start + i].pixels != nullptr) {
        ok = false;
        break;
      }
    }
    if (!ok) continue;
    for (int16_t i = 0; i < n; i++) {
      g_sprites[start + i].pixels = (uint16_t*)calloc(1, 2);
      g_sprites[start + i].owned = true;
    }
    return start;
  }
  return -1;
}

// ---- internal-RAM sprite cache (R7) ----
// Sprite pixels live in PSRAM (gfx2d calloc takes SPIRAM-preferred memory on
// device); sequential source reads run ~40-80 MB/s there versus ~300-500 MB/s
// from internal RAM, and scaled blits re-read source rows. One internal-RAM
// arena, carved into 1 KB-granular best-fit blocks, holds copies of the
// sprites blitted most. Fill/eviction happen only at the frame boundary
// (gfxSpriteCacheRebuild from the engine3d frame paths, previous frame's
// helper tasks joined), so entries are immutable mid-frame and the strip
// replay cores read them lock-free. Internal DRAM is uncached on the ESP32-S3
// (see engine3d's cache-leg comments), so no msync legs are needed.
namespace {

#define SPRITE_CACHE_BYTES (64 * 1024)
#define SPRITE_CACHE_UNIT 1024
#define SPRITE_CACHE_UNITS (SPRITE_CACHE_BYTES / SPRITE_CACHE_UNIT)
#define SPRITE_CACHE_ENTRIES SPRITE_CACHE_UNITS
#define SPRITE_CACHE_MIN_INTERNAL_FREE 32768

struct SpriteCacheEntry {
  const uint16_t* src = nullptr;  // record's pixels pointer (cache key)
  uint16_t* dst = nullptr;        // internal copy inside the arena
  int32_t off = 0;                // unit offset of the block
  int32_t bytes = 0;
};

SpriteCacheEntry g_spriteCache[SPRITE_CACHE_ENTRIES];
uint8_t* g_spriteCacheArena = nullptr;
uint8_t g_spriteBlockUsed[SPRITE_CACHE_UNITS] = {};
bool g_spriteCacheOn = false;  // DIAG BUILD: forced off for the black-screen A/B

// Best-fit over the used-unit map: the smallest maximal free run that fits;
// ties take the lowest offset. Returns the run's unit offset, -1 if none.
int32_t spriteCacheBestFit(int32_t units) {
  if (units <= 0 || units > SPRITE_CACHE_UNITS) return -1;
  int32_t bestOff = -1, bestExcess = 0, runStart = -1;
  for (int32_t u = 0; u <= SPRITE_CACHE_UNITS; u++) {
    const bool open = (u < SPRITE_CACHE_UNITS) && (g_spriteBlockUsed[u] == 0);
    if (open) {
      if (runStart < 0) runStart = u;
    } else if (runStart >= 0) {
      const int32_t runLen = u - runStart;
      if (runLen >= units) {
        const int32_t excess = runLen - units;
        if (bestOff < 0 || excess < bestExcess) {
          bestOff = runStart;
          bestExcess = excess;
        }
      }
      runStart = -1;
    }
  }
  return bestOff;
}

void spriteCacheTakeBlock(int32_t off, int32_t units) {
  for (int32_t u = off; u < off + units; u++) g_spriteBlockUsed[u] = 1;
}

void spriteCacheFreeEntry(int i) {
  SpriteCacheEntry& e = g_spriteCache[i];
  if (!e.src) return;
  const int32_t units = (e.bytes + SPRITE_CACHE_UNIT - 1) / SPRITE_CACHE_UNIT;
  for (int32_t u = e.off; u < e.off + units; u++) g_spriteBlockUsed[u] = 0;
  e.src = nullptr;
  e.dst = nullptr;
  e.off = 0;
  e.bytes = 0;
}

// Whole-arena reset: every entry dropped, every block returned as one run.
// v1 has no defrag; the per-boundary re-pick (plus this on low watermark /
// game change) is the fragmentation mitigation — the arena never carries
// holes across boundaries.
void spriteCacheArenaReset() {
  memset(g_spriteBlockUsed, 0, sizeof(g_spriteBlockUsed));
  for (int i = 0; i < SPRITE_CACHE_ENTRIES; i++) {
    g_spriteCache[i].src = nullptr;
    g_spriteCache[i].dst = nullptr;
    g_spriteCache[i].off = 0;
    g_spriteCache[i].bytes = 0;
  }
}

// A freed record's pixels can come back at the same address; drop any copy
// keyed on it so a reload/anim swap can't be served stale bytes.
void spriteCacheInvalidateSrc(const uint16_t* src) {
  if (!src) return;
  for (int i = 0; i < SPRITE_CACHE_ENTRIES; i++) {
    if (g_spriteCache[i].src == src) spriteCacheFreeEntry(i);
  }
}

// Read-path resolution: the internal copy when an entry is valid for the
// record's current pixels pointer, the PSRAM source otherwise. Entries are
// only ever written at the frame boundary, so mid-frame scans are lock-free.
const uint16_t* spriteCacheSrc(const uint16_t* pixels) {
  if (!g_spriteCacheOn || !g_spriteCacheArena) return pixels;
  for (int i = 0; i < SPRITE_CACHE_ENTRIES; i++) {
    if (g_spriteCache[i].src == pixels) return g_spriteCache[i].dst;
  }
  return pixels;
}

}  // namespace

void gfxSpriteCacheSetEnabled(bool enabled) {
  (void)enabled;
  g_spriteCacheOn = false;  // DIAG BUILD: forced off; config toggle ignored for the A/B
}

void gfxSpriteCacheReset() {
  spriteCacheArenaReset();
  for (int i = 0; i < GFX2D_SPRITE_LIMIT; i++) {
    g_sprites[i].impressions = 0;
    g_sprites[i].score = 0.0f;
  }
}

void gfxSpriteRecordUsage(int16_t slot, float areaScale) {
  if (!g_spriteCacheOn) return;
  if (slot < 0 || slot >= GFX2D_SPRITE_LIMIT) return;
  // Effective source-area scale, clamped [1, 64]: the !(x > 1) form also
  // folds NaN (a garbage matrix) down to the floor instead of poisoning the
  // score ordering.
  float scale = fabsf(areaScale);
  if (!(scale > 1.0f)) scale = 1.0f;
  else if (scale > 64.0f) scale = 64.0f;
  g_sprites[slot].impressions++;
  g_sprites[slot].score += scale;
}

void gfxSpriteCacheRebuild() {
  if (!g_spriteCacheOn) return;
#if defined(ESP32) || defined(ESP_PLATFORM)
  // Internal-heap low watermark: drop every copy and re-pack the arena. The
  // host build has a single address space (no internal/PSRAM split), so the
  // check is device-only.
  if (g_spriteCacheArena &&
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < SPRITE_CACHE_MIN_INTERNAL_FREE) {
    spriteCacheArenaReset();
    return;
  }
#endif
  if (!g_spriteCacheArena) {
    g_spriteCacheArena = (uint8_t*)heap_caps_malloc(SPRITE_CACHE_BYTES,
                                                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!g_spriteCacheArena) return;  // internal heap tight: pass-through
  }
  // Decay (half-life one frame) and collect this frame's blitted sprites.
  int16_t cand[GFX2D_SPRITE_LIMIT];
  int32_t candCount = 0;
  for (int16_t i = 0; i < GFX2D_SPRITE_LIMIT; i++) {
    Sprite& s = g_sprites[i];
    s.score *= 0.5f;
    if (s.impressions > 0) {
      s.impressions = 0;
      if (s.pixels && !esp_ptr_internal(s.pixels)) cand[candCount++] = i;
    }
  }
  // Full re-pick from an all-free arena: blocks re-pack in score order, so
  // fragmentation cannot accumulate and a low-score sprite that held a block
  // last frame simply holds none this frame.
  spriteCacheArenaReset();
  std::sort(cand, cand + candCount, [](int16_t a, int16_t b) {
    const float sa = g_sprites[a].score, sb = g_sprites[b].score;
    if (sa != sb) return sa > sb;
    return a < b;
  });
  int32_t entries = 0;
  for (int32_t c = 0; c < candCount; c++) {
    const Sprite& s = g_sprites[cand[c]];
    const int32_t bytes = (int32_t)s.w * (int32_t)s.h * 2;
    // Full-screen-class sprites bigger than the arena pass through untouched.
    if (bytes <= 0 || bytes > SPRITE_CACHE_BYTES) continue;
    const int32_t units = (bytes + SPRITE_CACHE_UNIT - 1) / SPRITE_CACHE_UNIT;
    const int32_t off = spriteCacheBestFit(units);
    if (off < 0) continue;  // arena full: the low-score tail drops out
    if (entries >= SPRITE_CACHE_ENTRIES) break;
    spriteCacheTakeBlock(off, units);
    SpriteCacheEntry& e = g_spriteCache[entries++];
    e.src = s.pixels;
    e.dst = (uint16_t*)(g_spriteCacheArena + (size_t)off * SPRITE_CACHE_UNIT);
    e.off = off;
    e.bytes = bytes;
    memcpy(e.dst, s.pixels, (size_t)bytes);
  }
}

void gfxSpriteFree(Sprite& s) {
  spriteCacheInvalidateSrc(s.pixels);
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

// Raw-buffer BMP loader (engine3d textures): same header/parse path as
// gfxSpriteLoadAnimBmp (count 1) but allocates through the caller's function
// and returns a flat RGB565 buffer the caller owns/frees. parseBitmapLine is
// shared, so mask-bake + key-pixel green-bit-flip parity with the fork holds.
bool gfxLoadBmpPixels(const char* path, uint8_t options, uint16_t maskColor,
                      void* (*alloc)(size_t), uint16_t** outPixels,
                      int16_t* outW, int16_t* outH) {
  if (!path || !alloc || !outPixels || !outW || !outH) return false;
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
  if (w < 1 || h < 1) {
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

  uint16_t* pixels = (uint16_t*)alloc((size_t)w * h * sizeof(uint16_t));
  if (!pixels) {
    bmpFS.close();
    return false;
  }
  std::vector<uint8_t> lineBuffer((size_t)w * bytesPerPixel + padding);
  for (uint16_t row = 0; row < h; row++) {
    parseBitmapLine(&bmpFS, lineBuffer.data(), bytesPerPixel, w, hasAlpha,
                    padding, maskColor, options & GFX2D_DITHER_TRANSPARENCY,
                    row & 0x01);
    if (options & GFX2D_FLIPPED_H) {
      std::reverse((uint16_t*)lineBuffer.data(),
                   ((uint16_t*)lineBuffer.data()) + w);
    }
    uint16_t dstRow = (options & GFX2D_FLIPPED_V) ? row : (h - 1 - row);
    memcpy(pixels + (size_t)dstRow * w, lineBuffer.data(), (size_t)w * 2);
  }
  bmpFS.close();
  *outPixels = pixels;
  *outW = (int16_t)w;
  *outH = (int16_t)h;
  return true;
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
  // R7: read the internal-RAM copy when the boundary rebuild cached this
  // record's pixels; otherwise the PSRAM source, exactly as before.
  const uint16_t* srcPx = spriteCacheSrc(s.pixels);

  int32_t srcW = s.w;
  int32_t srcH = s.h;
  frameW = frameW >= 0 && frameW + srcX <= srcW ? frameW : srcW - srcX;
  frameH = frameH >= 0 && frameH + srcY <= srcH ? frameH : srcH - srcY;
  dstX += (flags & GFX2D_ALIGN_H_CENTER) ? -frameW / 2 : ((flags & GFX2D_ALIGN_H_RIGHT) ? -frameW : 0);
  dstY += (flags & GFX2D_ALIGN_V_CENTER) ? -frameH / 2 : ((flags & GFX2D_ALIGN_V_BOTTOM) ? -frameH : 0);

  // Fully off-target draws (band-clipped replay hits this constantly): the
  // row/column loops below would clip every row/run away anyway.
  if (dstX >= vpW(t) || dstX + frameW <= vpX(t)) return;
  if (dstY >= vpH(t) || dstY + frameH <= vpY(t)) return;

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
          uint16_t rp = srcPx[(size_t)(xs + x) + (size_t)(ys + y) * srcW];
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
        blitRunClip(t, dstX, dstY + y, csw, srcPx + (size_t)xs + (size_t)(ys + y) * srcW);
      }
    }
    return;
  } else if (alpha <= 0) {
    return;
  }

  // Alpha path: fork drawSprite blend loop. Divergence: the fork clips
  // right/bottom only (negative dst wraps); gfx2d intersects with the clip
  // rect so band-clipped replay (strip presenter) is safe. No game scene
  // combines alpha < 1 with off-screen dst.
  int32_t dstW = t.w;
  int32_t xs = dstX < t.cx0 ? t.cx0 : dstX;
  int32_t xe = dstX + frameW > t.cx1 + 1 ? t.cx1 + 1 : dstX + frameW;
  int32_t ys = dstY < t.cy0 ? t.cy0 : dstY;
  int32_t ye = dstY + frameH > t.cy1 + 1 ? t.cy1 + 1 : dstY + frameH;
  float invAlpha = 1.0f - alpha;
  for (int32_t y = ys; y < ye; y++) {
    int32_t srcRow = (srcY + (y - dstY)) * srcW;
    for (int32_t x = xs; x < xe; x++) {
      uint32_t dstAddr = (uint32_t)(y * dstW + x);
      uint32_t srcPixel = swapBytes16(srcPx[(size_t)(srcRow + srcX + (x - dstX))]);
      if (srcPixel != (uint32_t)maskColor) {
        uint32_t origPixel = swapBytes16(t.pixels[dstAddr]);
        t.pixels[dstAddr] = swapBytes16(alphaBlendPixel(origPixel, srcPixel, alpha, invAlpha));
      }
    }
  }
}

// ---- scaled blit (port of gfxHandler::drawSpriteScaled) ----

void gfxBlitSpriteScaled(Target& t, const Sprite& s, const Gfx2DVector2D* position,
                         const Gfx2DVector2D* scale, uint32_t flags, int32_t maskColor,
                         int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha) {
  if (!s.pixels) return;
  if (alpha <= 0.0f) {
    return;
  }
  alpha = alpha < 1.0f ? alpha : 1.0f;
  float inverseAlpha = 1.0f - alpha;
  float spriteWScaled = fabs(frameWidth * scale->x);
  float spriteHScaled = fabs(frameHeight * scale->y);
  float drawPosX = position->x;
  float drawPosY = position->y;
  uint16_t* screenBuffer = t.pixels;
  const uint16_t* spriteBuffer = spriteCacheSrc(s.pixels);
  if (flags & GFX2D_ALIGN_H_CENTER) {
    drawPosX -= spriteWScaled * 0.5f;
  } else if (flags & GFX2D_ALIGN_H_RIGHT) {
    drawPosX -= spriteWScaled;
  }
  if (flags & GFX2D_ALIGN_V_CENTER) {
    drawPosY -= spriteHScaled * 0.5f;
  } else if (flags & GFX2D_ALIGN_V_BOTTOM) {
    drawPosY -= spriteHScaled;
  }
  uint32_t displayW = t.w;
  uint32_t displayH = t.h;
  int32_t toX = (drawPosX + spriteWScaled) < (float)displayW ? (int32_t)(drawPosX + spriteWScaled) : (int32_t)displayW;
  int32_t toY = (drawPosY + spriteHScaled) < (float)displayH ? (int32_t)(drawPosY + spriteHScaled) : (int32_t)displayH;
  float inverseScaleX = fabs(1 / scale->x);
  float inverseScaleY = fabs(1 / scale->y);
  uint16_t mc = swapBytes16((uint32_t)(uint16_t)maskColor);
  int32_t frameOffset = frameNr * frameHeight * frameWidth;
  for (int32_t y = (drawPosY > 0 ? (int32_t)drawPosY : 0); y < toY; y++) {
    int32_t addYScreen = y * displayW;
    int32_t scaledSpriteY = (int32_t)((y - drawPosY) * inverseScaleY);
    if (scaledSpriteY < 0) scaledSpriteY = 0;
    if (scaledSpriteY > frameHeight - 1) scaledSpriteY = frameHeight - 1;
    int32_t addYSprite;
    if (scale->y >= 0) {
      addYSprite = scaledSpriteY * frameWidth + frameOffset;
    } else {
      addYSprite = (frameHeight - scaledSpriteY - 1) * frameWidth + frameOffset;
    }
    for (int32_t x = (drawPosX > 0 ? (int32_t)drawPosX : 0); x < toX; x++) {
      int32_t scaledSpriteX = (int32_t)((x - drawPosX) * inverseScaleX);
      if (scaledSpriteX < 0) scaledSpriteX = 0;
      if (scaledSpriteX > frameWidth - 1) scaledSpriteX = frameWidth - 1;
      uint16_t color;
      if (scale->x >= 0) {
        color = spriteBuffer[scaledSpriteX + addYSprite];
      } else {
        color = spriteBuffer[frameWidth - scaledSpriteX - 1 + addYSprite];
      }
      if (!((flags & GFX2D_TRANSP_MASK) && color == mc)) {
        if (alpha == 1) {
          screenBuffer[x + addYScreen] = color;
        } else {
          uint32_t origPixel = screenBuffer[x + addYScreen];
          screenBuffer[x + addYScreen] = swapBytes16(alphaBlendPixel(swapBytes16(origPixel), swapBytes16(color), alpha, inverseAlpha));
        }
      }
    }
  }
}

// ---- transformed blit (port of gfxHandler::drawSpriteTransformed) ----

namespace {

bool invertM2D(const Gfx2DMatrix2D* in, Gfx2DMatrix2D* out) {
  float det = in->a * in->d - in->b * in->c;
  if (fabs(det) < 1e-6) return false;  // Non-invertible
  out->a = in->d / det;
  out->b = -in->b / det;
  out->c = -in->c / det;
  out->d = in->a / det;
  return true;
}

}  // namespace

void gfxBlitSpriteTransformed(Target& t, const Sprite& s, const Gfx2DVector2D* pos,
                              const Gfx2DMatrix2D* transform, uint32_t flags,
                              int16_t maskColor, int16_t frameWidth, int16_t frameHeight,
                              int16_t frameNr, float alpha) {
  if (!s.pixels) return;
  const int32_t spriteWidth = frameWidth;
  const int32_t spriteHeight = frameHeight;
  int32_t frameOffset = frameNr * frameHeight * frameWidth;
  uint16_t* screenBuffer = t.pixels;
  const uint16_t* spriteBuffer = spriteCacheSrc(s.pixels) + frameOffset;

  uint16_t mc = swapBytes16((uint32_t)(uint16_t)maskColor);

  int32_t xOffset = flags & GFX2D_ALIGN_H_CENTER ? -spriteWidth / 2 : (flags & GFX2D_ALIGN_H_RIGHT ? -spriteWidth : 0);
  int32_t yOffset = flags & GFX2D_ALIGN_V_CENTER ? -spriteHeight / 2 : (flags & GFX2D_ALIGN_V_BOTTOM ? -spriteHeight : 0);

  Gfx2DMatrix2D inv;
  // Fork leaves inv uninitialized when non-invertible (UB); gfx2d bails out.
  if (!invertM2D(transform, &inv)) return;

  Gfx2DVector2D corners[4] = {
    { (float)xOffset, (float)yOffset },
    { (float)(xOffset + spriteWidth), (float)yOffset },
    { (float)(xOffset + spriteWidth), (float)(yOffset + spriteHeight) },
    { (float)xOffset, (float)(yOffset + spriteHeight) }
  };

  Gfx2DVector2D screenCorners[4];
  for (int32_t i = 0; i < 4; ++i) {
    screenCorners[i].x = transform->a * corners[i].x + transform->b * corners[i].y + pos->x;
    screenCorners[i].y = transform->c * corners[i].x + transform->d * corners[i].y + pos->y;
  }

  float invAlpha = 1 - alpha;

  float minX = screenCorners[0].x;
  float maxX = screenCorners[0].x;
  float minY = screenCorners[0].y;
  float maxY = screenCorners[0].y;
  for (int32_t i = 1; i < 4; ++i) {
    minX = fmin(minX, screenCorners[i].x);
    maxX = fmax(maxX, screenCorners[i].x);
    minY = fmin(minY, screenCorners[i].y);
    maxY = fmax(maxY, screenCorners[i].y);
  }

  int32_t startX = fmax(0.0f, (float)(int32_t)floor(minX));
  int32_t endX = fmin((float)(t.w - 1), (float)(int32_t)ceil(maxX));
  int32_t startY = fmax(0.0f, (float)(int32_t)floor(minY));
  int32_t endY = fmin((float)(t.h - 1), (float)(int32_t)ceil(maxY));

  for (int32_t y = startY; y <= endY; ++y) {
    for (int32_t x = startX; x <= endX; ++x) {
      float dx = x - pos->x;
      float dy = y - pos->y;
      float sx = inv.a * dx + inv.b * dy - xOffset;
      float sy = inv.c * dx + inv.d * dy - yOffset;

      int32_t yAddScreen = y * t.w;
      int32_t yAddSprite = (int32_t)(sy) * spriteWidth;
      if (sx >= 0 && sx < spriteWidth && sy >= 0 && sy < spriteHeight) {
        uint16_t color = spriteBuffer[yAddSprite + (int32_t)sx];
        if (!((flags & GFX2D_TRANSP_MASK) && color == mc)) {
          uint32_t origPixel = swapBytes16(screenBuffer[yAddScreen + x]);
          screenBuffer[yAddScreen + x] = swapBytes16(alphaBlendPixel(origPixel, swapBytes16(color), alpha, invAlpha));
        }
      }
    }
  }
}

// ---- text (port of the fork's FreeFont/GFXFF drawString path) ----

namespace {

const Gfx2DFont* g_gfxFont = nullptr;
int32_t g_glyphAb = 0;
int32_t g_glyphBb = 0;

}  // namespace

void gfxSetFreeFont(const Gfx2DFont* f) {
  g_gfxFont = f;
  g_glyphAb = 0;
  g_glyphBb = 0;
  if (!f) return;
  uint16_t numChars = f->last - f->first;
  for (uint16_t c = 0; c < numChars; c++) {
    int8_t ab = (int8_t)(-f->glyph[c].yOffset);
    if (ab > g_glyphAb) g_glyphAb = ab;
    int8_t bb = (int8_t)(f->glyph[c].height - ab);
    if (bb > g_glyphBb) g_glyphBb = bb;
  }
}

namespace {

// Mirrors gfxDrawString's datum placement to bound the rows a string draw
// can touch: glyph rows span [poY - glyphAb*size, poY + glyphBb*size] for
// any string (per-glyph yOffset >= -glyphAb, yOffset+height <= glyphBb).
bool gfxStringBand(int32_t poY, uint8_t size, uint8_t datum,
                   int32_t* top, int32_t* bot) {
  if (!g_gfxFont) return false;
  int32_t cheight = g_glyphAb * size;
  poY += cheight;
  if (datum == 6 || datum == 7 || datum == 8) cheight += g_glyphBb * size;
  switch (datum) {
    case 3: case 4: case 5: poY -= cheight / 2; break;
    case 6: case 7: case 8: poY -= cheight; break;
    case 9: case 10: case 11: poY -= g_glyphAb * size; break;  // baseline datum
    default: break;
  }
  *top = poY - g_glyphAb * size;
  *bot = poY + g_glyphBb * size;
  return true;
}

}  // namespace

bool gfxTextBandBbox(int32_t y, uint8_t size, uint8_t datum,
                     int32_t* y0, int32_t* y1) {
  return gfxStringBand(y, size, datum, y0, y1);
}

bool gfxTextShadedBandBbox(int32_t y, int8_t shadeStrength, uint8_t size,
                           uint8_t datum, int32_t* y0, int32_t* y1) {
  if (!gfxStringBand(y, size, datum, y0, y1)) return false;
  if (shadeStrength > 0) {
    *y0 -= shadeStrength;
    *y1 += shadeStrength;
  }
  return true;
}

namespace {

// Fork decodeUTF8(buf, index, remaining) with _utf8 enabled — the firmware
// AND the host shim both set _utf8 = true in the fork constructor, so
// recorded text must decode multi-byte sequences exactly like drawString.
// 21-bit sequences fall back to extended ASCII (the fork's commented-out
// branch). Truncated sequences fall back to the lead byte.
uint16_t gfxDecodeUTF8(const char* buf, uint16_t* index, uint16_t remaining) {
  uint16_t c = (uint8_t)buf[(*index)++];
  if ((c & 0x80) == 0x00) return c;
  if (((c & 0xE0) == 0xC0) && (remaining > 1))
    return ((c & 0x1F) << 6) | ((uint8_t)buf[(*index)++] & 0x3F);
  if (((c & 0xF0) == 0xE0) && (remaining > 2)) {
    c = ((c & 0x0F) << 12) | (((uint8_t)buf[(*index)++] & 0x3F) << 6);
    return c | ((uint8_t)buf[(*index)++] & 0x3F);
  }
  return c;
}

}  // namespace

int32_t gfxTextWidth(const char* string) {
  if (!g_gfxFont) return 0;
  const Gfx2DFont* font = g_gfxFont;
  int32_t str_width = 0;
  // Fork textWidth decodes UTF-8 (stateful single-byte variant — equivalent
  // to the buffer decoder for valid sequences: each code point contributes
  // its advance once, the last char uses xOffset+width).
  uint16_t n = 0;
  const uint16_t len = (uint16_t)strlen(string);
  while (n < len) {
    uint16_t uniCode = gfxDecodeUTF8(string, &n, len - n);
    if ((uniCode >= font->first) && (uniCode <= font->last)) {
      const Gfx2DGlyph* glyph = &font->glyph[uniCode - font->first];
      if (string[n]) str_width += glyph->xAdvance;
      else str_width += ((int8_t)glyph->xOffset + glyph->width);
    }
  }
  return str_width;
}

namespace {

// Fork drawChar 6-arg GFXFF branch: run-length glyph bitmap -> HLines/fills.
int32_t gfxDrawChar(Target& t, uint16_t c, int32_t x, int32_t y, const TextStyle& style) {
  if (!g_gfxFont) return 0;
  const Gfx2DFont* font = g_gfxFont;
  uint8_t size = style.size;

  if ((c >= font->first) && (c <= font->last)) {
    c -= font->first;
    const Gfx2DGlyph* glyph = &(font->glyph[c]);
    const uint8_t* bitmap = font->bitmap;

    uint32_t bo = (uint16_t)glyph->bitmapOffset;  // fork reads 16 bits (pgm_read_word)
    uint8_t w = glyph->width, h = glyph->height;
    int8_t xo = glyph->xOffset, yo = glyph->yOffset;
    uint8_t xx, yy, bits = 0, bit = 0;
    int16_t xo16 = 0, yo16 = 0;

    if (size > 1) {
      xo16 = xo;
      yo16 = yo;
    }

    uint16_t hpc = 0;  // Horizontal foreground pixel count
    for (yy = 0; yy < h; yy++) {
      for (xx = 0; xx < w; xx++) {
        if (bit == 0) {
          bits = bitmap[bo++];
          bit = 0x80;
        }
        if (bits & bit) hpc++;
        else {
          if (hpc) {
            if (size == 1) drawFastHLine(t, x + xo + xx - hpc, y + yo + yy, hpc, style.color);
            else fillRect(t, x + (xo16 + xx - hpc) * size, y + (yo16 + yy) * size, size * hpc, size, style.color);
            hpc = 0;
          }
        }
        bit >>= 1;
      }
      if (hpc) {
        if (size == 1) drawFastHLine(t, x + xo + xx - hpc, y + yo + yy, hpc, style.color);
        else fillRect(t, x + (xo16 + xx - hpc) * size, y + (yo16 + yy) * size, size * hpc, size, style.color);
        hpc = 0;
      }
    }
    return (int32_t)glyph->xAdvance * size;
  }
  return 0;
}

}  // namespace

void gfxDrawString(Target& t, const char* string, int32_t poX, int32_t poY, const TextStyle& style) {
  if (!g_gfxFont) return;

  // Fork textWidth() returns the glyph-advance sum scaled by textsize; the
  // datum centering below must use the same scaled width or size>1 text lands
  // off-center (gfxTextWidth itself is the unscaled sum).
  int32_t cwidth = gfxTextWidth(string) * style.size;
  int32_t cheight = g_glyphAb * style.size;
  poY += cheight;  // Adjust for baseline datum of free fonts
  int32_t baseline = cheight;

  // Fork: BL/BC/BR grow cheight by the below-baseline extent.
  if ((style.datum == 6) || (style.datum == 7) || (style.datum == 8)) {
    cheight += g_glyphBb * style.size;
  }

  // Datum adjustments (fork drawString switch; TL_DATUM=0 => none).
  switch (style.datum) {
    case 1:  poX -= cwidth / 2; break;                       // TC_DATUM
    case 2:  poX -= cwidth; break;                           // TR_DATUM
    case 3:  poY -= cheight / 2; break;                      // ML_DATUM
    case 4:  poX -= cwidth / 2; poY -= cheight / 2; break;   // MC_DATUM
    case 5:  poX -= cwidth; poY -= cheight / 2; break;       // MR_DATUM
    case 6:  poY -= cheight; break;                          // BL_DATUM
    case 7:  poX -= cwidth / 2; poY -= cheight; break;       // BC_DATUM
    case 8:  poX -= cwidth; poY -= cheight; break;           // BR_DATUM
    case 9:  poY -= baseline; break;                         // L_BASELINE
    case 10: poX -= cwidth / 2; poY -= baseline; break;      // C_BASELINE
    case 11: poX -= cwidth; poY -= baseline; break;          // R_BASELINE
  }

  // Fully off-target string (band-clipped replay hits this constantly):
  // every glyph row lands outside the clip, so the draw loop is dead work.
  if (poY - g_glyphAb * style.size >= vpH(t) ||
      poY + g_glyphBb * style.size <= vpY(t)) {
    return;
  }

  // Background fill path (fork 5916): only when fg != bg. Firmware's
  // setTextColor(c) sets fg==bg, so games never hit this; ported for fidelity.
  if (style.color != style.bgColor) {
    int8_t xo = 0;
    cheight = (g_glyphAb + g_glyphBb) * style.size;
    uint16_t c2 = 0;
    uint16_t len = strlen(string);
    uint16_t n = 0;
    while (n < len && c2 == 0) c2 = gfxDecodeUTF8(string, &n, len - n);
    if ((c2 >= g_gfxFont->first) && (c2 <= g_gfxFont->last)) {
      c2 -= g_gfxFont->first;
      const Gfx2DGlyph* glyph = &(g_gfxFont->glyph[c2]);
      xo = (int8_t)(glyph->xOffset * style.size);
      if (xo > 0) xo = 0;
      else cwidth -= xo;
      fillRect(t, poX + xo, poY - g_glyphAb * style.size, cwidth, cheight, style.bgColor);
    }
  }

  int32_t sumX = 0;
  uint16_t len = strlen(string);
  uint16_t n = 0;
  while (n < len) {
    uint16_t uniCode = gfxDecodeUTF8(string, &n, len - n);
    sumX += gfxDrawChar(t, uniCode, poX + sumX, poY, style);
  }
}

void gfxDrawStringShaded(Target& t, const char* str, int32_t x, int32_t y,
                         int8_t shadeStrength, const TextStyle& style,
                         uint16_t shadeColor) {
  // One union test for the shadow grid + main text before the draw calls:
  // a size-2 shaded string otherwise runs 10 gfxDrawString probes per
  // off-band strip replay.
  int32_t bandTop = 0, bandBot = 0;
  if (gfxStringBand(y, style.size, style.datum, &bandTop, &bandBot)) {
    if (shadeStrength > 0) {
      bandTop -= shadeStrength;
      bandBot += shadeStrength;
    }
    if (bandTop >= vpH(t) || bandBot <= vpY(t)) return;
  }
  TextStyle shadow = style;
  shadow.color = shadeColor;
  shadow.bgColor = shadeColor;
  for (int32_t xo = -(int32_t)shadeStrength; xo <= shadeStrength; xo += 2) {
    for (int32_t yo = -(int32_t)shadeStrength; yo <= shadeStrength; yo += 2) {
      gfxDrawString(t, str, x + xo, y + yo, shadow);
    }
  }
  gfxDrawString(t, str, x, y, style);
}

}  // namespace gfx2d