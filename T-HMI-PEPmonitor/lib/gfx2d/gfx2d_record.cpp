#include "gfx2d.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <type_traits>

#include <esp_heap_caps.h>

namespace gfx2d {

// Command stream layout (host + Xtensa are both little-endian; words are
// written/read as native int32_t via memcpy):
//   [u8 op][u8 layer][u16 flags LE][payload words...]
// Payload word counts per op (index = Gfx2DOp):
static const uint8_t kOpWords[] = {1, 5, 5, 5, 4, 4, 4, 4, 7, 9, 10, 12, 7, 9,
                                   0, 0, 9, 28, 28};  // 14-15 unused; 16-18 native ops

namespace {

bool reserve(Gfx2DRecorder& r, uint32_t words, uint32_t strBytes) {
  if (r.cmdCount >= GFX2D_CMD_BUDGET || r.cmdBytes + 4 + words * 4 > r.cmdCap ||
      r.strUsed + strBytes > r.strCap) {
    r.dropped++;
    return false;
  }
  return true;
}

// Saturated int16 store: a value beyond the range only ever clamps toward
// the frame, and bands live in [0, 32767), so saturation cannot flip a
// must-run op into the skip branch.
int16_t satY(int32_t v) {
  return v < -32768 ? -32768 : (v > 32767 ? 32767 : (int16_t)v);
}

int32_t lo32(int32_t a, int32_t b) { return a < b ? a : b; }
int32_t hi32(int32_t a, int32_t b) { return a < b ? b : a; }

uint8_t* header(Gfx2DRecorder& r, uint8_t op, uint8_t layer, uint16_t flags) {
  uint8_t* p = r.pool + r.cmdBytes;
  p[0] = op;
  p[1] = layer;
  p[2] = (uint8_t)(flags & 0xFF);
  p[3] = (uint8_t)(flags >> 8);
  const uint32_t seq = r.cmdCount;
  r.opHeader[seq] = r.cmdBytes;
  // Default bbox spans every band; wrappers with exact bounds overwrite.
  r.opY0[seq] = -32768;
  r.opY1[seq] = 32767;
  if (layer <= GFX2D_LAYER_OVER) {
    r.layerList[layer][r.layerCount[layer]++] = (uint16_t)seq;
  }
  r.cmdBytes += 4;
  r.cmdCount++;
  return p + 4;
}

// Full-frame y bbox of the op just recorded by header(); over-inclusive is
// safe (replay only skips when the whole bbox misses the band).
void setBbox(Gfx2DRecorder& r, int32_t y0, int32_t y1) {
  const uint32_t seq = r.cmdCount - 1;
  r.opY0[seq] = satY(y0);
  r.opY1[seq] = satY(y1);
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

/* The replay-split cache legs pad their ranges to whole 64B lines; an
 * unaligned buffer's padding lines hold neighbouring heap metadata, and
 * discarding those dirty lines corrupts tlsf. Allocate line-exact. */
static void* gfxAllocLeg64(size_t bytes) {
  return heap_caps_aligned_alloc(64, (bytes + 63) & ~(size_t)63, MALLOC_CAP_SPIRAM);
}

bool gfxRecorderInit(Gfx2DRecorder& r, uint32_t cmdBytes, uint32_t strBytes) {
  r.pool = (uint8_t*)gfxAllocLeg64((size_t)cmdBytes + strBytes);
  if (!r.pool) return false;
  r.cmdCap = cmdBytes;
  r.strCap = strBytes;
  // Sublist tracking rides the same PSRAM heap; all five arrays are sized to
  // the op budget (reserve() caps cmdCount at GFX2D_CMD_BUDGET).
  r.layerList[0] = (uint16_t*)gfxAllocLeg64(GFX2D_CMD_BUDGET * sizeof(uint16_t));
  r.layerList[1] = (uint16_t*)gfxAllocLeg64(GFX2D_CMD_BUDGET * sizeof(uint16_t));
  r.opHeader = (uint32_t*)gfxAllocLeg64(GFX2D_CMD_BUDGET * sizeof(uint32_t));
  r.opY0 = (int16_t*)gfxAllocLeg64(GFX2D_CMD_BUDGET * sizeof(int16_t));
  r.opY1 = (int16_t*)gfxAllocLeg64(GFX2D_CMD_BUDGET * sizeof(int16_t));
  if (!r.layerList[0] || !r.layerList[1] || !r.opHeader || !r.opY0 || !r.opY1) {
    gfxRecorderFree(r);
    return false;
  }
  gfxRecorderReset(r);
  return true;
}

void gfxRecorderFree(Gfx2DRecorder& r) {
  free(r.pool);
  r.pool = nullptr;
  for (int i = 0; i < 2; i++) {
    free(r.layerList[i]);
    r.layerList[i] = nullptr;
  }
  free(r.opHeader);
  r.opHeader = nullptr;
  free(r.opY0);
  r.opY0 = nullptr;
  free(r.opY1);
  r.opY1 = nullptr;
  gfxRecorderReset(r);
}

void gfxRecorderReset(Gfx2DRecorder& r) {
  r.cmdBytes = 0;
  r.cmdCount = 0;
  r.strUsed = 0;
  r.dropped = 0;
  r.layerCount[0] = 0;
  r.layerCount[1] = 0;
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
  setBbox(r, lo32(y, y + h - 1), hi32(y, y + h - 1));
  return true;
}

bool gfxRecDrawRect(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                    int32_t w, int32_t h, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_DRAW_RECT], 0)) return false;
  int32_t p[5] = {x, y, w, h, (int32_t)color};
  payload(r, header(r, GFX2D_OP_DRAW_RECT, layer, 0), p, 5);
  setBbox(r, lo32(y, y + h - 1), hi32(y, y + h - 1));
  return true;
}

bool gfxRecLine(Gfx2DRecorder& r, uint8_t layer, int32_t x0, int32_t y0,
                int32_t x1, int32_t y1, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_LINE], 0)) return false;
  int32_t p[5] = {x0, y0, x1, y1, (int32_t)color};
  payload(r, header(r, GFX2D_OP_LINE, layer, 0), p, 5);
  setBbox(r, lo32(y0, y1), hi32(y0, y1));
  return true;
}

bool gfxRecHLine(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                 int32_t w, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_HLINE], 0)) return false;
  int32_t p[4] = {x, y, w, (int32_t)color};
  payload(r, header(r, GFX2D_OP_HLINE, layer, 0), p, 4);
  setBbox(r, y, y);
  return true;
}

bool gfxRecVLine(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                 int32_t h, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_VLINE], 0)) return false;
  int32_t p[4] = {x, y, h, (int32_t)color};
  payload(r, header(r, GFX2D_OP_VLINE, layer, 0), p, 4);
  setBbox(r, lo32(y, y + h - 1), hi32(y, y + h - 1));
  return true;
}

bool gfxRecCircle(Gfx2DRecorder& r, uint8_t layer, int32_t cx, int32_t cy,
                  int32_t radius, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_CIRCLE], 0)) return false;
  int32_t p[4] = {cx, cy, radius, (int32_t)color};
  payload(r, header(r, GFX2D_OP_CIRCLE, layer, 0), p, 4);
  setBbox(r, cy - radius, cy + radius);
  return true;
}

bool gfxRecFCircle(Gfx2DRecorder& r, uint8_t layer, int32_t cx, int32_t cy,
                   int32_t radius, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_FCIRCLE], 0)) return false;
  int32_t p[4] = {cx, cy, radius, (int32_t)color};
  payload(r, header(r, GFX2D_OP_FCIRCLE, layer, 0), p, 4);
  setBbox(r, cy - radius, cy + radius);
  return true;
}

bool gfxRecTriangle(Gfx2DRecorder& r, uint8_t layer, int32_t x0, int32_t y0,
                    int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color) {
  if (!reserve(r, kOpWords[GFX2D_OP_TRIANGLE], 0)) return false;
  int32_t p[7] = {x0, y0, x1, y1, x2, y2, (int32_t)color};
  payload(r, header(r, GFX2D_OP_TRIANGLE, layer, 0), p, 7);
  int32_t ylo = lo32(y0, lo32(y1, y2));
  int32_t yhi = hi32(y0, hi32(y1, y2));
  setBbox(r, ylo, yhi);
  return true;
}

bool gfxRecBlit(Gfx2DRecorder& r, uint8_t layer, int32_t slot, int32_t dstX,
                int32_t dstY, int32_t maskColor, float alpha, int32_t srcX,
                int32_t srcY, int32_t frameW, int32_t frameH, uint32_t flags) {
  if (!reserve(r, kOpWords[GFX2D_OP_BLIT], 0)) return false;
  int32_t p[9] = {slot, dstX, dstY, maskColor, srcX, srcY, frameW, frameH,
                  (int32_t)fbits(alpha)};
  payload(r, header(r, GFX2D_OP_BLIT, layer, (uint16_t)flags), p, 9);
  // Mirror gfxBlitSprite's resolved frame height and vertical alignment.
  const Sprite& s = gfxSpriteAt((int16_t)slot);
  int32_t effH = (frameH >= 0 && frameH + srcY <= s.h) ? frameH : s.h - srcY;
  int32_t top = dstY;
  if (flags & GFX2D_ALIGN_V_CENTER) top -= effH / 2;
  else if (flags & GFX2D_ALIGN_V_BOTTOM) top -= effH;
  setBbox(r, top, effH > 0 ? top + effH - 1 : top);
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
  // gfxBlitSpriteScaled covers |frameH*scaleY| rows below the aligned posY;
  // +/-1 row absorbs float rounding of the band-shifted replay position.
  const float hs = fabsf((float)frameH * scaleY);
  float top = posY;
  if (flags & GFX2D_ALIGN_V_CENTER) top -= hs * 0.5f;
  else if (flags & GFX2D_ALIGN_V_BOTTOM) top -= hs;
  setBbox(r, (int32_t)floorf(top) - 1, (int32_t)ceilf(top + hs) + 1);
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
  // Conservative union of the 4 transformed corners (gfxBlitSpriteTransformed
  // maps them with the alignment offsets); +/-1 row absorbs float rounding.
  const int32_t xOff = (flags & GFX2D_ALIGN_H_CENTER) ? -frameW / 2
                        : ((flags & GFX2D_ALIGN_H_RIGHT) ? -frameW : 0);
  const int32_t yOff = (flags & GFX2D_ALIGN_V_CENTER) ? -frameH / 2
                        : ((flags & GFX2D_ALIGN_V_BOTTOM) ? -frameH : 0);
  const float cx[4] = {(float)xOff, (float)(xOff + frameW),
                       (float)(xOff + frameW), (float)xOff};
  const float cy[4] = {(float)yOff, (float)yOff,
                       (float)(yOff + frameH), (float)(yOff + frameH)};
  float minY = m.c * cx[0] + m.d * cy[0] + posY;
  float maxY = minY;
  for (int i = 1; i < 4; i++) {
    const float sy = m.c * cx[i] + m.d * cy[i] + posY;
    if (sy < minY) minY = sy;
    if (sy > maxY) maxY = sy;
  }
  setBbox(r, (int32_t)floorf(minY) - 1, (int32_t)ceilf(maxY) + 1);
  return true;
}

bool gfxRecMode7(Gfx2DRecorder& r, uint8_t layer, int32_t slot, float camX,
                 float camY, float cameraHeight, float yawAngle, float zoom,
                 float horizonHeight, int32_t startY, int32_t endY) {
  if (!reserve(r, kOpWords[GFX2D_OP_MODE7], 0)) return false;
  int32_t p[9] = {slot, (int32_t)fbits(camX), (int32_t)fbits(camY),
                  (int32_t)fbits(cameraHeight), (int32_t)fbits(yawAngle),
                  (int32_t)fbits(zoom), (int32_t)fbits(horizonHeight), startY,
                  endY};
  payload(r, header(r, GFX2D_OP_MODE7, layer, 0), p, 9);
  // replayMode7 paints rows [startY, startY + 2*centerYi] with
  // centerYi = (endY - startY) >> 1, so [startY, endY] always covers it.
  setBbox(r, startY, endY);
  return true;
}

static void racePayload(int32_t* p, float x, int32_t y, float w,
                        int32_t roadYOffset, float lastX, float lastW,
                        const Gfx2DRoadColors& c, const Gfx2DRoadDrawFlags& f,
                        const Gfx2DRoadDimensions& d) {
  p[0] = (int32_t)fbits(x);
  p[1] = y;
  p[2] = (int32_t)fbits(w);
  p[3] = roadYOffset;
  p[4] = (int32_t)fbits(lastX);
  p[5] = (int32_t)fbits(lastW);
  p[6] = c.pavementA; p[7] = c.pavementB;
  p[8] = c.embankmentA; p[9] = c.embankmentB;
  p[10] = c.grassA; p[11] = c.grassB;
  p[12] = c.wallA; p[13] = c.wallB;
  p[14] = c.railA; p[15] = c.railB;
  p[16] = c.lamp; p[17] = c.mountain;
  p[18] = c.centerLine; p[19] = c.sky;
  p[20] = (f.drawMountain ? 1 : 0) | (f.drawLamps ? 2 : 0) | (f.drawRails ? 4 : 0) |
          (f.drawCenterLine ? 8 : 0) | (f.drawTunnelDoors ? 16 : 0);
  p[21] = (int32_t)fbits(d.roadWidth);
  p[22] = (int32_t)fbits(d.embankmentWidth);
  p[23] = (int32_t)fbits(d.centerlineWidth);
  p[24] = (int32_t)fbits(d.railingDistance);
  p[25] = (int32_t)fbits(d.railingHeight);
  p[26] = (int32_t)fbits(d.railingThickness);
  p[27] = (int32_t)fbits(d.lampHeight);
}

// Conservative vertical span of the race renderers around the road row y:
// walls/rails/lamps reach ceilf(|dim|*w) above y and lamp runs a row or two
// below, so 2*max|dim|*w covers pairwise sums (rail height + thickness,
// lamp height + run); non-positive w falls back to the 320px screen bound.
// Tunnel mountains fill from row 0 when the flag is set.
static void raceBbox(int32_t y, float w, bool mountain,
                     const Gfx2DRoadDimensions& d, int32_t* y0, int32_t* y1) {
  float m = fabsf(d.roadWidth);
  m = fmaxf(m, fabsf(d.embankmentWidth));
  m = fmaxf(m, fabsf(d.centerlineWidth));
  m = fmaxf(m, fabsf(d.railingDistance));
  m = fmaxf(m, fabsf(d.railingHeight));
  m = fmaxf(m, fabsf(d.railingThickness));
  m = fmaxf(m, fabsf(d.lampHeight));
  const float wSpan = (w > 0.0f) ? w : 320.0f;
  const int32_t span = (int32_t)ceilf(2.0f * m * wSpan) + 1;
  *y0 = mountain ? lo32(y - span, 0) : y - span;
  *y1 = y + span;
}

bool gfxRecRaceOutdoor(Gfx2DRecorder& r, uint8_t layer, float x, int32_t y,
                       float w, int32_t roadYOffset, float lastX, float lastW,
                       const Gfx2DRoadColors& colors, const Gfx2DRoadDrawFlags& flags,
                       const Gfx2DRoadDimensions& dims) {
  if (!reserve(r, kOpWords[GFX2D_OP_RACE_OUTDOOR], 0)) return false;
  int32_t p[28];
  racePayload(p, x, y, w, roadYOffset, lastX, lastW, colors, flags, dims);
  payload(r, header(r, GFX2D_OP_RACE_OUTDOOR, layer, 0), p, 28);
  int32_t y0, y1;
  raceBbox(y, w, false, dims, &y0, &y1);
  setBbox(r, y0, y1);
  return true;
}

bool gfxRecRaceTunnel(Gfx2DRecorder& r, uint8_t layer, float x, int32_t y,
                      float w, int32_t roadYOffset, float lastX, float lastW,
                      const Gfx2DRoadColors& colors, const Gfx2DRoadDrawFlags& flags,
                      const Gfx2DRoadDimensions& dims) {
  if (!reserve(r, kOpWords[GFX2D_OP_RACE_TUNNEL], 0)) return false;
  int32_t p[28];
  racePayload(p, x, y, w, roadYOffset, lastX, lastW, colors, flags, dims);
  payload(r, header(r, GFX2D_OP_RACE_TUNNEL, layer, 0), p, 28);
  int32_t y0, y1;
  raceBbox(y, w, flags.drawMountain, dims, &y0, &y1);
  setBbox(r, y0, y1);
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
  int32_t y0, y1;
  if (gfxTextBandBbox(y, size, datum, &y0, &y1)) setBbox(r, y0, y1);
  return true;
}

bool gfxRecTextShaded(Gfx2DRecorder& r, uint8_t layer, const char* str,
                      int32_t x, int32_t y, int8_t shadeStrength,
                      uint32_t color, uint32_t shadeColor, uint8_t size,
                      uint8_t datum) {
  uint32_t len = (uint32_t)strlen(str) + 1;
  uint32_t strOff = r.strUsed;
  if (!reserve(r, kOpWords[GFX2D_OP_SHADED_TEXT], len)) return false;
  int32_t p[9] = {x, y, (int32_t)shadeStrength, (int32_t)size, (int32_t)datum,
                  (int32_t)color, (int32_t)shadeColor, (int32_t)strOff,
                  (int32_t)(len - 1)};
  payload(r, header(r, GFX2D_OP_SHADED_TEXT, layer, 0), p, 9);
  memcpy(r.pool + r.cmdCap + strOff, str, len);
  r.strUsed += len;
  int32_t y0, y1;
  if (gfxTextShadedBandBbox(y, shadeStrength, size, datum, &y0, &y1)) {
    setBbox(r, y0, y1);
  }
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

// ---- native op replay kernels (ports of the higherLevelGfxHandler renderers;
// spec 4.6 Q4). Arithmetic mirrors the firmware line-for-line so replay is
// pixel-identical; coords arrive band-shifted via yBase. ----

// Mixed-type min/max/clamp: deduce the ternary's common type exactly like the
// firmware's _min/_max/constrain macros (int32_t is `long` on the device
// toolchain but `int` on host, so a single-T template would not deduce).
// common_type_t is that same type for arithmetic A/B; it must stay: a
// `decltype(a > b ? a : b)` trailing return type is miscompiled by GCC
// (host 13.3 -O2 folds tmax(6,1) to 0; xtensa 14.2 -O2 does the same),
// silently deleting the loops that use these bounds.
template <typename A, typename B>
static auto tmin(A a, B b) -> std::common_type_t<A, B> { return a < b ? a : b; }
template <typename A, typename B>
static auto tmax(A a, B b) -> std::common_type_t<A, B> { return a > b ? a : b; }
template <typename T> static T tclamp(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }

// doDrawMode7 port: raw per-row texture copy over the target's rows. The
// firmware splits rows between a core-0 task and the caller via a handshake;
// each row's math is independent, so sequential replay covers the identical
// row set. The legacy sky-fill branch is commented out upstream (no-op).
static void replayMode7(const Target& t, int32_t yBase, int32_t slot, float camX,
                        float camY, float cameraHeight, float yawAngle, float zoom,
                        float horizonHeight, int32_t startY, int32_t endY) {
  const Sprite& s = gfxSpriteAt(slot);
  if (!s.pixels || s.w <= 0 || s.h <= 0) return;
  float fov = 120.0f / zoom;
  float scaling = 10.0f * cameraHeight;
  float cosYawScaled = std::cos(yawAngle) * scaling;
  float sinYawScaled = std::sin(yawAngle) * scaling;
  int32_t screenWidth = t.w;
  int32_t screenHeight = endY - startY;
  int32_t centerYi = screenHeight >> 1;
  int32_t textureWidth = s.w;
  uint32_t textureWidthMask = textureWidth - 1;
  uint32_t textureHeightMask = s.h - 1;
  int32_t centerXi = screenWidth >> 1;
  int32_t rowStart = startY - yBase;
  // Legacy inline (y=iY) + task (y=-iY) together cover screenY in
  // [startY, startY + 2*centerYi] inclusive (2*centerYi+1 rows); the task's
  // first row (y=+centerYi) is the one the inline loop never reaches.
  int32_t rowEnd = rowStart + 2 * centerYi + 1;
  for (int32_t ly = rowStart; ly < rowEnd; ly++) {
    if (ly < 0 || ly >= t.h) continue;
    int32_t y = ly + yBase - centerYi - startY;
    int32_t screenYAdd = ly * screenWidth + centerXi;
    if (y + centerYi <= horizonHeight) continue;
    float py = fov;
    float pz = (y + horizonHeight);
    float pzInv = 1.0f / pz;
    float sy = py * pzInv;
    float sYsinScaled = -sy * sinYawScaled;
    float sYcosScaled = sy * cosYawScaled;
    for (int32_t px = -centerXi; px < centerXi; px++) {
      float sx = px * pzInv;
      float worldX = sx * cosYawScaled + sYsinScaled;
      float worldY = sx * sinYawScaled + sYcosScaled;
      sx = worldX + camX;
      sy = worldY + camY;
      uint32_t texX = ((int32_t)sx) & textureWidthMask;
      uint32_t texY = ((int32_t)sy) & textureHeightMask;
      t.pixels[px + screenYAdd] = s.pixels[texX + texY * textureWidth];
    }
  }
}

// Public immediate Mode7 renderer (recorder-off path): draws the full mode7
// region into `t` (yBase 0). Replay uses the same kernel band-clipped.
void gfxDrawMode7(const Target& t, int32_t slot, float camX, float camY,
                  float cameraHeight, float yawAngle, float zoom,
                  float horizonHeight, int32_t startY, int32_t endY) {
  replayMode7(t, 0, slot, camX, camY, cameraHeight, yawAngle, zoom,
              horizonHeight, startY, endY);
}

// drawRoadSurface port
static void replayRoadSurface(Target& t, int32_t yBase, float x, int32_t y,
                              float w, int32_t roadYOffset,
                              const Gfx2DRoadColors& c, const Gfx2DRoadDrawFlags& f,
                              const Gfx2DRoadDimensions& d) {
  float roadW = ceilf(d.roadWidth * w);
  float halfRoadW = roadW * .5f;
  float embankmentW = ceilf(d.embankmentWidth * w);
  float centerlineW = ceilf(d.centerlineWidth * w);
  int32_t yy = y - yBase;
  drawFastHLine(t, (int16_t)(x - halfRoadW), yy, (int16_t)roadW,
                (roadYOffset / 6) % 2 ? c.pavementA : c.pavementB);
  drawFastHLine(t, (int16_t)(x - halfRoadW - embankmentW), yy, (int16_t)embankmentW,
                (roadYOffset / 3) % 2 ? c.embankmentA : c.embankmentB);
  drawFastHLine(t, (int16_t)(x + halfRoadW), yy, (int16_t)embankmentW,
                (roadYOffset / 3) % 2 ? c.embankmentA : c.embankmentB);
  if (f.drawCenterLine && (roadYOffset / 4) % 2) {
    drawFastHLine(t, (int16_t)(x - centerlineW * 0.5f), yy, (int16_t)centerlineW,
                  c.centerLine);
  }
}

// drawRaceOutdoor port
static void replayRaceOutdoor(Target& t, int32_t yBase, float x, int32_t y,
                              float w, int32_t roadYOffset, float lastX, float lastW,
                              const Gfx2DRoadColors& c, const Gfx2DRoadDrawFlags& f,
                              const Gfx2DRoadDimensions& d) {
  replayRoadSurface(t, yBase, x, y, w, roadYOffset, c, f, d);
  float railTopHeight = ceilf(d.railingHeight * w);
  float railThickness = ceilf(d.railingThickness * w);
  float lampHeight = ceilf(d.lampHeight * w);
  float halfRoadWithEmbankmentW = (d.embankmentWidth + d.roadWidth * 0.5f) * w;
  int32_t dxTotal = 5;
  int32_t yy = y - yBase;
  drawFastHLine(t, 0, yy, (int16_t)(x - halfRoadWithEmbankmentW),
                (roadYOffset / 6) % 2 ? c.grassA : c.grassB);
  {
    float gx = x + halfRoadWithEmbankmentW;
    drawFastHLine(t, (int16_t)((0 > gx) ? 0 : gx), yy, 320,
                  (roadYOffset / 6) % 2 ? c.grassA : c.grassB);
  }
  if (f.drawRails) {
    float centerToRailOffset = halfRoadWithEmbankmentW + d.railingDistance * w;
    for (int8_t dx = 0; dx <= dxTotal; dx++) {
      drawFastVLine(t, (int16_t)(x - centerToRailOffset + dx),
                    (int16_t)((float)y - railTopHeight) - yBase,
                    (int16_t)((roadYOffset % 12) == 6 ? railTopHeight : railThickness),
                    (roadYOffset / 6) % 2 ? c.railA : c.railB);
    }
    float lastCenterToRailOffset =
        (d.embankmentWidth + d.roadWidth * 0.5f + d.railingDistance) * lastW;
    int32_t dxTotalR = (int32_t)tclamp(
        floorf((lastX + lastCenterToRailOffset) - (x + centerToRailOffset)),
        -5.0f, 0.0f);
    for (int8_t dx = dxTotalR; dx <= 0; dx++) {
      drawFastVLine(t, (int16_t)(x + centerToRailOffset + dx),
                    (int16_t)((float)y - railTopHeight) - yBase,
                    (int16_t)((roadYOffset % 12) == 6 ? railTopHeight : railThickness),
                    (roadYOffset / 6) % 2 ? c.railA : c.railB);
    }
  }
  if (f.drawLamps && ((roadYOffset) % 12) == 1) {
    float roadW = d.roadWidth * w;
    float mastX = x - 0.7f * roadW;
    for (int32_t dx = tmin(dxTotal, 0); dx < tmax(dxTotal + 1, 1); dx++) {
      drawFastVLine(t, (int16_t)(mastX + dx),
                    (int16_t)((float)y - lampHeight) - yBase, (int16_t)lampHeight,
                    (roadYOffset / 6) % 2 ? c.railA : c.railB);
    }
    for (uint32_t i = 0; i < (roadW * 0.02f) + 1; i++) {
      drawFastHLine(t, (int16_t)mastX,
                    (int16_t)((float)y - lampHeight + i) - yBase,
                    (int16_t)(roadW * 0.825f),
                    (roadYOffset / 6) % 2 ? c.railA : c.railB);
    }
  }
  if (f.drawLamps && ((roadYOffset) % 12) == 1) {
    float roadW = d.roadWidth * w;
    for (uint32_t i = 1; i < (roadW * 0.05f) + 1; i++) {
      drawFastHLine(t, (int16_t)(x - 0.125f * roadW),
                    (int16_t)((float)y - lampHeight + i) - yBase,
                    (int16_t)(0.25f * roadW), c.lamp);
    }
  }
}

// drawRaceTunnel port
static void replayRaceTunnel(Target& t, int32_t yBase, float x, int32_t y,
                             float w, int32_t roadYOffset, float lastX, float lastW,
                             const Gfx2DRoadColors& c, const Gfx2DRoadDrawFlags& f,
                             const Gfx2DRoadDimensions& d) {
  replayRoadSurface(t, yBase, x, y, w, roadYOffset, c, f, d);
  float roadW = d.roadWidth * w;
  float lastRoadW = d.roadWidth * lastW;
  float wallHeight = roadW;
  float leftWall = x - 0.7f * roadW;
  float rightWall = x + 0.7f * roadW;
  uint16_t stripe = (roadYOffset / 6) % 2 ? c.wallA : c.wallB;
  drawFastHLine(t, (int16_t)leftWall, (int16_t)((float)y - wallHeight) - yBase,
                (int16_t)(1.4f * roadW),
                (roadYOffset / 6) % 2 ? c.pavementA : c.pavementB);
  if (f.drawMountain && (roadYOffset % 1000) == 0) {
    for (int32_t mY = 0; mY < y - wallHeight; mY++) {
      int32_t ly = mY - yBase;
      if (ly < 0 || ly >= t.h) continue;
      drawFastHLine(t, 0, ly, 320, c.mountain);
    }
    for (int32_t mY = y - wallHeight; mY < y; mY++) {
      int32_t ly = mY - yBase;
      if (ly < 0 || ly >= t.h) continue;
      drawFastHLine(t, 0, ly, (int16_t)leftWall, c.mountain);
      drawFastHLine(t, (int16_t)rightWall, ly, 320, c.mountain);
    }
  }
  int32_t dxTotal = (int32_t)tclamp(
      floorf((lastX - lastRoadW * 0.7f) - (x - roadW * 0.7f)), -5.0f, 5.0f);
  if (dxTotal >= 0) {
    for (int32_t dx = 0; dx <= dxTotal; dx++) {
      drawFastVLine(t, (int16_t)(leftWall + dx),
                    (int16_t)((float)y - wallHeight) - yBase, (int16_t)wallHeight,
                    stripe);
    }
  }
  dxTotal = (int32_t)tclamp(
      floorf((lastX + lastRoadW * 0.7f) - (x + roadW * 0.7f)), -5.0f, 5.0f);
  if (dxTotal <= 0) {
    for (int32_t dx = dxTotal; dx <= 0; dx++) {
      drawFastVLine(t, (int16_t)(rightWall + dx),
                    (int16_t)((float)y - wallHeight) - yBase, (int16_t)wallHeight,
                    stripe);
    }
    if (f.drawTunnelDoors && (roadYOffset % 40) == 0) {
      for (int32_t dx = tmin(dxTotal, 0); dx < tmax(dxTotal + 1, 1); dx++) {
        drawFastVLine(t, (int16_t)(rightWall + dx),
                      (int16_t)(y - 0.5f * roadW) - yBase, (int16_t)(roadW / 10),
                      0x0540);
        drawPixel(t, (int16_t)(rightWall + dx), (int16_t)(y - 0.5f * roadW) - yBase,
                  0x0000);
        drawPixel(t, (int16_t)(rightWall + dx), (int16_t)(y - 0.4f * roadW) - yBase,
                  0x0000);
      }
    }
    if (f.drawTunnelDoors && (roadYOffset % 40) > 1 && (roadYOffset % 40) < 4) {
      for (int32_t dx = tmin(dxTotal, 0); dx < tmax(dxTotal + 1, 1); dx++) {
        drawFastVLine(t, (int16_t)(rightWall + dx),
                      (int16_t)(y - 0.5f * roadW) - yBase, (int16_t)(0.5f * roadW),
                      0x3166);
      }
    }
  }
  if (f.drawLamps && ((roadYOffset / 2) % 6) == 1) {
    for (uint32_t i = 1; i < (roadW * 0.05f) + 1; i++) {
      drawFastHLine(t, (int16_t)(x - 0.25f * roadW),
                    (int16_t)((float)y - wallHeight + i) - yBase,
                    (int16_t)(0.5f * roadW), c.lamp);
    }
  }
}

// Public immediate Race renderers (recorder-off path): same kernels as
// replay, yBase 0. Mirror gfxDrawMode7 — lets the Lua Race wrappers draw
// through gfx2d instead of the fork's higherLevelGfxHandler renderers.
void gfxDrawRaceOutdoor(Target& t, float x, int32_t y, float w,
                        int32_t roadYOffset, float lastX, float lastW,
                        const Gfx2DRoadColors& colors, const Gfx2DRoadDrawFlags& flags,
                        const Gfx2DRoadDimensions& dims) {
  replayRaceOutdoor(t, 0, x, y, w, roadYOffset, lastX, lastW, colors, flags, dims);
}

void gfxDrawRaceTunnel(Target& t, float x, int32_t y, float w,
                       int32_t roadYOffset, float lastX, float lastW,
                       const Gfx2DRoadColors& colors, const Gfx2DRoadDrawFlags& flags,
                       const Gfx2DRoadDimensions& dims) {
  replayRaceTunnel(t, 0, x, y, w, roadYOffset, lastX, lastW, colors, flags, dims);
}

void gfxReplay(const Gfx2DRecorder& r, Target& t, uint32_t layerMask,
               int32_t yBase) {
  // yBase shifts op coordinates into band-local space for strip replay;
  // 0 = full-frame replay (coordinates address the target directly).
  const int32_t yb = yBase;
  const int32_t bandTop = yBase;
  const int32_t bandBot = yBase + (int32_t)t.h;
  uint32_t cu = ((layerMask & GFX2D_PASS_UNDER) != 0) ? r.layerCount[0] : 0;
  uint32_t co = ((layerMask & GFX2D_PASS_OVER) != 0) ? r.layerCount[1] : 0;
  uint32_t iu = 0, io = 0;
  // Sublist walk: each layer list is in append order (= record order within
  // the layer), and the both-layers pass merges the two lists by op sequence
  // number, so execution order matches a full-pool scan exactly. Ops whose
  // recorded full-frame y bbox misses [bandTop, bandBot) are skipped without
  // decoding.
  while (iu < cu || io < co) {
    uint32_t seq;
    if (iu < cu && (io >= co || r.layerList[0][iu] < r.layerList[1][io])) {
      seq = r.layerList[0][iu++];
    } else {
      seq = r.layerList[1][io++];
    }
    if (r.opY1[seq] < bandTop || r.opY0[seq] >= bandBot) continue;
    const uint8_t* p = r.pool + r.opHeader[seq];
    uint8_t op = p[0];
    uint32_t flags = (uint32_t)(p[2] | (p[3] << 8));
    const uint8_t* w = p + 4;
    switch (op) {
      case GFX2D_OP_BG:
        fillRect(t, 0, 0, t.w, t.h, (uint32_t)word(w));
        break;
      case GFX2D_OP_FILL_RECT:
        fillRect(t, (int32_t)word(w), (int32_t)word(w + 4) - yb, (int32_t)word(w + 8), (int32_t)word(w + 12), (uint32_t)word(w + 16));
        break;
      case GFX2D_OP_DRAW_RECT:
        drawRect(t, (int32_t)word(w), (int32_t)word(w + 4) - yb, (int32_t)word(w + 8), (int32_t)word(w + 12), (uint32_t)word(w + 16));
        break;
      case GFX2D_OP_LINE:
        drawLine(t, (int32_t)word(w), (int32_t)word(w + 4) - yb, (int32_t)word(w + 8), (int32_t)word(w + 12) - yb, (uint32_t)word(w + 16));
        break;
      case GFX2D_OP_HLINE:
        drawFastHLine(t, (int32_t)word(w), (int32_t)word(w + 4) - yb, (int32_t)word(w + 8), (uint32_t)word(w + 12));
        break;
      case GFX2D_OP_VLINE:
        drawFastVLine(t, (int32_t)word(w), (int32_t)word(w + 4) - yb, (int32_t)word(w + 8), (uint32_t)word(w + 12));
        break;
      case GFX2D_OP_CIRCLE:
        drawCircle(t, (int32_t)word(w), (int32_t)word(w + 4) - yb, (int32_t)word(w + 8), (uint32_t)word(w + 12));
        break;
      case GFX2D_OP_FCIRCLE:
        fillCircle(t, (int32_t)word(w), (int32_t)word(w + 4) - yb, (int32_t)word(w + 8), (uint32_t)word(w + 12));
        break;
      case GFX2D_OP_TRIANGLE:
        fillTriangle(t, (int32_t)word(w), (int32_t)word(w + 4) - yb, (int32_t)word(w + 8),
                     (int32_t)word(w + 12) - yb, (int32_t)word(w + 16),
                     (int32_t)word(w + 20) - yb, (uint32_t)word(w + 24));
        break;
      case GFX2D_OP_BLIT:
        gfxBlitSprite(t, gfxSpriteAt(word(w)), (int32_t)word(w + 4), (int32_t)word(w + 8) - yb, (int32_t)word(w + 12),
                      fword(w + 32), word(w + 16), word(w + 20), word(w + 24),
                      word(w + 28), flags);
        break;
      case GFX2D_OP_BLIT_SCALED: {
        Gfx2DVector2D pos = {fword(w + 20), fword(w + 24) - (float)yb};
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
        Gfx2DVector2D pos = {fword(w + 36), fword(w + 40) - (float)yb};
        gfxBlitSpriteTransformed(t, gfxSpriteAt(word(w)), &pos, &m, flags,
                                 (int16_t)word(w + 4), (int16_t)word(w + 8),
                                 (int16_t)word(w + 12), (int16_t)word(w + 16),
                                 fword(w + 44));
        break;
      }
      case GFX2D_OP_MODE7:
        replayMode7(t, yb, (int32_t)word(w), fword(w + 4), fword(w + 8),
                    fword(w + 12), fword(w + 16), fword(w + 20), fword(w + 24),
                    (int32_t)word(w + 28), (int32_t)word(w + 32));
        break;
      case GFX2D_OP_RACE_OUTDOOR:
      case GFX2D_OP_RACE_TUNNEL: {
        float x = fword(w);
        int32_t y = (int32_t)word(w + 4);
        float ww = fword(w + 8);
        int32_t ryo = (int32_t)word(w + 12);
        float lastX = fword(w + 16), lastW = fword(w + 20);
        Gfx2DRoadColors c;
        c.pavementA = (uint16_t)word(w + 24); c.pavementB = (uint16_t)word(w + 28);
        c.embankmentA = (uint16_t)word(w + 32); c.embankmentB = (uint16_t)word(w + 36);
        c.grassA = (uint16_t)word(w + 40); c.grassB = (uint16_t)word(w + 44);
        c.wallA = (uint16_t)word(w + 48); c.wallB = (uint16_t)word(w + 52);
        c.railA = (uint16_t)word(w + 56); c.railB = (uint16_t)word(w + 60);
        c.lamp = (uint16_t)word(w + 64); c.mountain = (uint16_t)word(w + 68);
        c.centerLine = (uint16_t)word(w + 72); c.sky = (uint16_t)word(w + 76);
        uint32_t fl = word(w + 80);
        Gfx2DRoadDrawFlags rf;
        rf.drawMountain = (fl & 1) != 0; rf.drawLamps = (fl & 2) != 0;
        rf.drawRails = (fl & 4) != 0; rf.drawCenterLine = (fl & 8) != 0;
        rf.drawTunnelDoors = (fl & 16) != 0;
        Gfx2DRoadDimensions d;
        d.roadWidth = fword(w + 84); d.embankmentWidth = fword(w + 88);
        d.centerlineWidth = fword(w + 92); d.railingDistance = fword(w + 96);
        d.railingHeight = fword(w + 100); d.railingThickness = fword(w + 104);
        d.lampHeight = fword(w + 108);
        if (op == GFX2D_OP_RACE_OUTDOOR) {
          replayRaceOutdoor(t, yb, x, y, ww, ryo, lastX, lastW, c, rf, d);
        } else {
          replayRaceTunnel(t, yb, x, y, ww, ryo, lastX, lastW, c, rf, d);
        }
        break;
      }
      case GFX2D_OP_TEXT: {
        TextStyle style;
        style.color = (uint16_t)word(w + 16);
        style.bgColor = style.color;  // fork setTextColor(c) sets fg==bg
        style.size = (uint8_t)word(w + 8);
        style.datum = (uint8_t)word(w + 12);
        gfxDrawString(t, (const char*)(r.pool + r.cmdCap + word(w + 20)),
                      (int32_t)word(w), (int32_t)word(w + 4) - yb, style);
        break;
      }
      case GFX2D_OP_SHADED_TEXT: {
        TextStyle style;
        style.color = (uint16_t)word(w + 20);
        style.bgColor = style.color;  // fork setTextColor(c) sets fg==bg
        style.size = (uint8_t)word(w + 12);
        style.datum = (uint8_t)word(w + 16);
        gfxDrawStringShaded(t, (const char*)(r.pool + r.cmdCap + word(w + 28)),
                            (int32_t)word(w), (int32_t)word(w + 4) - yb,
                            (int8_t)word(w + 8), style, (uint16_t)word(w + 24));
        break;
      }
      default:
        break;  // reserved Phase 4 ops never reach the stream
    }
  }
}

// ---- app-wide recorder instance ----
Gfx2DRecorder& gfx2dAppRecorder() {
  static Gfx2DRecorder r;
  return r;
}

bool gfx2dAppRecorderAttach(uint32_t cmdBytes, uint32_t strBytes) {
  Gfx2DRecorder& r = gfx2dAppRecorder();
  if (r.pool) return true;  // already attached
  return gfxRecorderInit(r, cmdBytes, strBytes);
}

void gfx2dAppRecorderRelease() {
  Gfx2DRecorder& r = gfx2dAppRecorder();
  if (r.pool) gfxRecorderFree(r);
}

}  // namespace gfx2d
