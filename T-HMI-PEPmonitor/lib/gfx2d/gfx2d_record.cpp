#include "gfx2d.hpp"

#include <cstdlib>
#include <cstring>

namespace gfx2d {

// Command stream layout (host + Xtensa are both little-endian; words are
// written/read as native int32_t via memcpy):
//   [u8 op][u8 layer][u16 flags LE][payload words...]
// Payload word counts per op (index = Gfx2DOp):
static const uint8_t kOpWords[] = {1, 5, 5, 5, 4, 4, 4, 4, 7, 9, 10, 12, 7};

namespace {

bool reserve(Gfx2DRecorder& r, uint32_t words, uint32_t strBytes) {
  if (r.cmdCount >= GFX2D_CMD_BUDGET || r.cmdBytes + 4 + words * 4 > r.cmdCap ||
      r.strUsed + strBytes > r.strCap) {
    r.dropped++;
    return false;
  }
  return true;
}

uint8_t* header(Gfx2DRecorder& r, uint8_t op, uint8_t layer, uint16_t flags) {
  uint8_t* p = r.pool + r.cmdBytes;
  p[0] = op;
  p[1] = layer;
  p[2] = (uint8_t)(flags & 0xFF);
  p[3] = (uint8_t)(flags >> 8);
  r.cmdBytes += 4;
  r.cmdCount++;
  return p + 4;
}

void payload(Gfx2DRecorder& r, uint8_t* p, const int32_t* words, uint32_t n) {
  memcpy(p, words, n * 4);
  r.cmdBytes += n * 4;
}

uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

}  // namespace

bool gfxRecorderInit(Gfx2DRecorder& r, uint32_t cmdBytes, uint32_t strBytes) {
  r.pool = (uint8_t*)malloc(cmdBytes + strBytes);
  if (!r.pool) return false;
  r.cmdCap = cmdBytes;
  r.strCap = strBytes;
  gfxRecorderReset(r);
  return true;
}

void gfxRecorderFree(Gfx2DRecorder& r) {
  free(r.pool);
  r.pool = nullptr;
  gfxRecorderReset(r);
}

void gfxRecorderReset(Gfx2DRecorder& r) {
  r.cmdBytes = 0;
  r.cmdCount = 0;
  r.strUsed = 0;
  r.dropped = 0;
}

bool gfxRecBG(Gfx2DRecorder& r, uint8_t layer, uint32_t color) {
  // Frame-clear semantics: BG resets the list, then records itself.
  gfxRecorderReset(r);
  if (!reserve(r, kOpWords[GFX2D_OP_BG], 0)) return false;
  int32_t p = (int32_t)color;
  payload(r, header(r, GFX2D_OP_BG, layer, 0), &p, 1);
  return true;
}

bool gfxRecFillRect(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                    int32_t w, int32_t h, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_FILL_RECT], 0)) return false;
  int32_t p[5] = {x, y, w, h, (int32_t)color};
  payload(r, header(r, GFX2D_OP_FILL_RECT, layer, 0), p, 5);
  return true;
}

bool gfxRecDrawRect(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                    int32_t w, int32_t h, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_DRAW_RECT], 0)) return false;
  int32_t p[5] = {x, y, w, h, (int32_t)color};
  payload(r, header(r, GFX2D_OP_DRAW_RECT, layer, 0), p, 5);
  return true;
}

bool gfxRecLine(Gfx2DRecorder& r, uint8_t layer, int32_t x0, int32_t y0,
                int32_t x1, int32_t y1, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_LINE], 0)) return false;
  int32_t p[5] = {x0, y0, x1, y1, (int32_t)color};
  payload(r, header(r, GFX2D_OP_LINE, layer, 0), p, 5);
  return true;
}

bool gfxRecHLine(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                 int32_t w, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_HLINE], 0)) return false;
  int32_t p[4] = {x, y, w, (int32_t)color};
  payload(r, header(r, GFX2D_OP_HLINE, layer, 0), p, 4);
  return true;
}

bool gfxRecVLine(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                 int32_t h, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_VLINE], 0)) return false;
  int32_t p[4] = {x, y, h, (int32_t)color};
  payload(r, header(r, GFX2D_OP_VLINE, layer, 0), p, 4);
  return true;
}

bool gfxRecCircle(Gfx2DRecorder& r, uint8_t layer, int32_t cx, int32_t cy,
                  int32_t radius, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_CIRCLE], 0)) return false;
  int32_t p[4] = {cx, cy, radius, (int32_t)color};
  payload(r, header(r, GFX2D_OP_CIRCLE, layer, 0), p, 4);
  return true;
}

bool gfxRecFCircle(Gfx2DRecorder& r, uint8_t layer, int32_t cx, int32_t cy,
                   int32_t radius, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_FCIRCLE], 0)) return false;
  int32_t p[4] = {cx, cy, radius, (int32_t)color};
  payload(r, header(r, GFX2D_OP_FCIRCLE, layer, 0), p, 4);
  return true;
}

bool gfxRecTriangle(Gfx2DRecorder& r, uint8_t layer, int32_t x0, int32_t y0,
                    int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_TRIANGLE], 0)) return false;
  int32_t p[7] = {x0, y0, x1, y1, x2, y2, (int32_t)color};
  payload(r, header(r, GFX2D_OP_TRIANGLE, layer, 0), p, 7);
  return true;
}

bool gfxRecBlit(Gfx2DRecorder& r, uint8_t layer, int32_t slot, int32_t dstX,
                int32_t dstY, int32_t maskColor, float alpha, int32_t srcX,
                int32_t srcY, int32_t frameW, int32_t frameH, uint32_t flags) {
  if (!reserve(r, kOpWords[GFX2D_OP_BLIT], 0)) return false;
  int32_t p[9] = {slot, dstX, dstY, maskColor, srcX, srcY, frameW, frameH,
                  (int32_t)fbits(alpha)};
  payload(r, header(r, GFX2D_OP_BLIT, layer, (uint16_t)flags), p, 9);
  return true;
}

bool gfxRecBlitScaled(Gfx2DRecorder& r, uint8_t layer, int32_t slot, float posX,
                      float posY, float scaleX, float scaleY, uint32_t flags,
                      int32_t maskColor, int16_t frameW, int16_t frameH,
                      int16_t frameNr, float alpha) {
  if (!reserve(r, kOpWords[GFX2D_OP_BLIT_SCALED], 0)) return false;
  int32_t p[10] = {slot, maskColor, frameW, frameH, frameNr,
                   (int32_t)fbits(posX), (int32_t)fbits(posY),
                   (int32_t)fbits(scaleX), (int32_t)fbits(scaleY),
                   (int32_t)fbits(alpha)};
  payload(r, header(r, GFX2D_OP_BLIT_SCALED, layer, (uint16_t)flags), p, 10);
  return true;
}

bool gfxRecBlitXform(Gfx2DRecorder& r, uint8_t layer, int32_t slot, float posX,
                     float posY, const Gfx2DMatrix2D& m, uint32_t flags,
                     int16_t maskColor, int16_t frameW, int16_t frameH,
                     int16_t frameNr, float alpha) {
  if (!reserve(r, kOpWords[GFX2D_OP_BLIT_XFORM], 0)) return false;
  int32_t p[12] = {slot, maskColor, frameW, frameH, frameNr,
                   (int32_t)fbits(m.a), (int32_t)fbits(m.b),
                   (int32_t)fbits(m.c), (int32_t)fbits(m.d),
                   (int32_t)fbits(posX), (int32_t)fbits(posY),
                   (int32_t)fbits(alpha)};
  payload(r, header(r, GFX2D_OP_BLIT_XFORM, layer, (uint16_t)flags), p, 12);
  return true;
}

bool gfxRecText(Gfx2DRecorder& r, uint8_t layer, const char* str, int32_t x,
                int32_t y, uint32_t color, uint8_t size, uint8_t datum) {
  uint32_t len = (uint32_t)strlen(str) + 1;  // NUL stored; replay reads C string
  uint32_t strOff = r.strUsed;
  if (!reserve(r, kOpWords[GFX2D_OP_TEXT], len)) return false;
  int32_t p[7] = {x, y, size, datum, (int32_t)color, (int32_t)strOff, (int32_t)(len - 1)};
  payload(r, header(r, GFX2D_OP_TEXT, layer, 0), p, 7);
  memcpy(r.pool + r.cmdCap + strOff, str, len);
  r.strUsed += len;
  return true;
}

// ---- replay ----

namespace {

int32_t word(const uint8_t* p) {
  int32_t v;
  memcpy(&v, p, 4);
  return v;
}

float fword(const uint8_t* p) {
  uint32_t u;
  memcpy(&u, p, 4);
  float f;
  memcpy(&f, &u, 4);
  return f;
}

}  // namespace

void gfxReplay(const Gfx2DRecorder& r, Target& t, uint32_t layerMask) {
  const uint8_t* p = r.pool;
  const uint8_t* end = r.pool + r.cmdBytes;
  while (p < end) {
    uint8_t op = p[0];
    uint8_t layer = p[1];
    uint32_t flags = (uint32_t)(p[2] | (p[3] << 8));
    const uint8_t* w = p + 4;
    uint32_t words = (op <= GFX2D_OP_TEXT) ? kOpWords[op] : 0;
    p += 4;
    bool pass = (layerMask >> layer) & 1u;
    if (pass) {
      switch (op) {
        case GFX2D_OP_BG:
          fillRect(t, 0, 0, t.w, t.h, (uint32_t)word(w));
          break;
        case GFX2D_OP_FILL_RECT:
          fillRect(t, word(w), word(w + 4), word(w + 8), word(w + 12), (uint32_t)word(w + 16));
          break;
        case GFX2D_OP_DRAW_RECT:
          drawRect(t, word(w), word(w + 4), word(w + 8), word(w + 12), (uint32_t)word(w + 16));
          break;
        case GFX2D_OP_LINE:
          drawLine(t, word(w), word(w + 4), word(w + 8), word(w + 12), (uint32_t)word(w + 16));
          break;
        case GFX2D_OP_HLINE:
          drawFastHLine(t, word(w), word(w + 4), word(w + 8), (uint32_t)word(w + 12));
          break;
        case GFX2D_OP_VLINE:
          drawFastVLine(t, word(w), word(w + 4), word(w + 8), (uint32_t)word(w + 12));
          break;
        case GFX2D_OP_CIRCLE:
          drawCircle(t, word(w), word(w + 4), word(w + 8), (uint32_t)word(w + 12));
          break;
        case GFX2D_OP_FCIRCLE:
          fillCircle(t, word(w), word(w + 4), word(w + 8), (uint32_t)word(w + 12));
          break;
        case GFX2D_OP_TRIANGLE:
          fillTriangle(t, word(w), word(w + 4), word(w + 8), word(w + 12), word(w + 16),
                       word(w + 20), (uint32_t)word(w + 24));
          break;
        case GFX2D_OP_BLIT:
          gfxBlitSprite(t, gfxSpriteAt(word(w)), word(w + 4), word(w + 8), word(w + 12),
                        fword(w + 32), word(w + 16), word(w + 20), word(w + 24),
                        word(w + 28), flags);
          break;
        case GFX2D_OP_BLIT_SCALED: {
          Gfx2DVector2D pos = {fword(w + 20), fword(w + 24)};
          Gfx2DVector2D scale = {fword(w + 28), fword(w + 32)};
          gfxBlitSpriteScaled(t, gfxSpriteAt(word(w)), &pos, &scale, flags, word(w + 4),
                              (int16_t)word(w + 8), (int16_t)word(w + 12),
                              (int16_t)word(w + 16), fword(w + 36));
          break;
        }
        case GFX2D_OP_BLIT_XFORM: {
          Gfx2DMatrix2D m;
          m.a = fword(w + 20);
          m.b = fword(w + 24);
          m.c = fword(w + 28);
          m.d = fword(w + 32);
          Gfx2DVector2D pos = {fword(w + 36), fword(w + 40)};
          gfxBlitSpriteTransformed(t, gfxSpriteAt(word(w)), &pos, &m, flags,
                                   (int16_t)word(w + 4), (int16_t)word(w + 8),
                                   (int16_t)word(w + 12), (int16_t)word(w + 16),
                                   fword(w + 44));
          break;
        }
        case GFX2D_OP_TEXT: {
          TextStyle style;
          style.color = (uint16_t)word(w + 16);
          style.bgColor = style.color;  // fork setTextColor(c) sets fg==bg
          style.size = (uint8_t)word(w + 8);
          style.datum = (uint8_t)word(w + 12);
          gfxDrawString(t, (const char*)(r.pool + r.cmdCap + word(w + 20)),
                        word(w), word(w + 4), style);
          break;
        }
        default:
          break;  // reserved Phase 4 ops never reach the stream
      }
    }
    p += words * 4;
  }
}

}  // namespace gfx2d
