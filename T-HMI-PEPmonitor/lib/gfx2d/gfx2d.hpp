#ifndef GFX2D_HPP
#define GFX2D_HPP

#include <cstdint>
#include <cstddef>

// gfx2d — unified 2D engine (TASK_INFO/stripstreaming spec §5).
// Single source shared by device (T-HMI-PEPmonitor) and host (PEPitCompat).
// RGB565 only. Every primitive is band-clipped against the target clip rect;
// the strip recorder sets the clip to its strip band during replay.
//
// Pixel semantics are frozen against the fork output the gfx2d kernels were
// ported from (PEPitCompat/tests/golden/ — committed artifacts).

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
  // Sprite-cache residency stats (R7). Recorded blit ops charge these on the
  // game core only (race-free); the boundary rebuild decays score and drops
  // impressions back to zero.
  uint32_t impressions = 0;
  float score = 0.0f;
};

Sprite& gfxSpriteAt(int16_t handle);
bool gfxSpriteCreated(int16_t handle);
int16_t gfxSpriteFindFree();
// Finds n consecutive free slots and reserves them (empty owned records):
// findFree skips them, so a later run load can't split a reserved range and
// no other allocator can hand the same slots out. gfxSpriteFree releases.
int16_t gfxSpriteFindFreeRun(int16_t n);
void gfxSpriteFree(Sprite& s);

// ---- internal-RAM sprite cache (R7) ----
// gfxSpriteRecordUsage charges one recorded blit op (areaScale = the op's
// source-area scale; clamped [1, 64] inside). gfxSpriteCacheRebuild runs at
// the frame boundary: decay scores, re-pick the top set that fits the arena,
// memcpy PSRAM->internal once per picked sprite; sprites the walk cannot fit
// (or that were not blitted) hold no block. Blits read a valid copy as source.
// gfxSpriteCacheSetEnabled(false): no rebuild, no cache reads (A/B kill
// switch); gfxSpriteCacheReset(): whole-arena reset + stats zero (game change).
void gfxSpriteRecordUsage(int16_t slot, float areaScale);
void gfxSpriteCacheRebuild();
void gfxSpriteCacheSetEnabled(bool enabled);
void gfxSpriteCacheReset();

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
// Load a BMP into a freshly-allocated RGB565 buffer via the caller's allocator
// (engine3d passes an internal-RAM-preferred allocator for texture sampling;
// host passes malloc). The caller frees with its own free. Fills outPixels/
// outW/outH on success; returns false on open/header/alloc/parse failure.
bool gfxLoadBmpPixels(const char* path, uint8_t options, uint16_t maskColor,
                      void* (*alloc)(size_t), uint16_t** outPixels,
                      int16_t* outW, int16_t* outH);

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

// ---- text (FreeFont port of the fork's GFXFF path) ----
// Adafruit GFXfont layout — identical to the fork's Fonts/GFXFF/gfxfont.h.
// gfxSetFreeFont accepts the firmware font objects (e.g. &Font5x7Fixed).
struct Gfx2DGlyph {
  uint32_t bitmapOffset;
  uint8_t width, height;
  uint8_t xAdvance;
  int8_t xOffset, yOffset;
};

struct Gfx2DFont {
  const uint8_t* bitmap;
  const Gfx2DGlyph* glyph;
  uint16_t first, last;
  uint8_t yAdvance;
};

// Fork setTextColor(c) sets fg==bg; both kept for fidelity. Datum codes:
// TL_DATUM=0 .. BR_DATUM=8, L_BASELINE=9 .. R_BASELINE=11 (fork values).
struct TextStyle {
  uint16_t color = 0xFFFF;
  uint16_t bgColor = 0xFFFF;
  uint8_t size = 1;
  uint8_t datum = 0;
};

void gfxSetFreeFont(const Gfx2DFont* font);
void gfxDrawString(Target& t, const char* str, int32_t x, int32_t y, const TextStyle& style);
// Shaded text: a shadow grid in `shadeColor` over +/-shadeStrength (step 2),
// then the main text in `style.color`. gfx2d equivalent of the fork's
// printShaded for the C++ UI re-platform; placement follows the gfx2d
// gfxDrawString convention (datum/baseline), consistent with other gfx2d text.
void gfxDrawStringShaded(Target& t, const char* str, int32_t x, int32_t y,
                         int8_t shadeStrength, const TextStyle& style,
                         uint16_t shadeColor);
// Unscaled glyph-advance sum. The fork's textWidth() multiplies this by
// textsize before returning, so callers mirroring fork text metrics (e.g.
// gfxDrawString's datum centering) must scale by size themselves.
int32_t gfxTextWidth(const char* str);

// Vertical extent a string draw can touch, datum placement included; the
// bounds cover every glyph row for any string. Returns false when no free
// font is set (the draw is a no-op; callers culling by band must not skip).
bool gfxTextBandBbox(int32_t y, uint8_t size, uint8_t datum,
                     int32_t* y0, int32_t* y1);
// Same for gfxDrawStringShaded: the shadow grid extends the main band by
// shadeStrength on both sides when shadeStrength > 0.
bool gfxTextShadedBandBbox(int32_t y, int8_t shadeStrength, uint8_t size,
                           uint8_t datum, int32_t* y0, int32_t* y1);

// ---- scaled / transformed blits (gfxHandler drawSpriteScaled/Transformed) ----
struct Gfx2DMatrix2D { float a, b, c, d; };
struct Gfx2DVector2D { float x, y; };

void gfxBlitSpriteScaled(Target& t, const Sprite& s, const Gfx2DVector2D* position,
                         const Gfx2DVector2D* scale, uint32_t flags, int32_t maskColor,
                         int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha);

void gfxBlitSpriteTransformed(Target& t, const Sprite& s, const Gfx2DVector2D* pos,
                              const Gfx2DMatrix2D* transform, uint32_t flags,
                              int16_t maskColor, int16_t frameWidth, int16_t frameHeight,
                              int16_t frameNr, float alpha);

// ---- command recorder + replay (spec 4.6) ----
// Command = {u8 op, u8 layer, u16 flags} + int32 payload words (floats
// bit-cast). Strings copy into a string region (Lua strings are GC'd).
// Replay re-walks the list against a Target; the strip presenter passes a
// band-clipped view, so replay stays deterministic per strip.

enum Gfx2DLayer : uint8_t {
  GFX2D_LAYER_UNDER = 0,  // rendered before 3D
  GFX2D_LAYER_OVER = 1,   // rendered after 3D
};

// gfxReplay layer-mask values (the mask selects which layers pass).
constexpr uint32_t GFX2D_PASS_UNDER = 1u << GFX2D_LAYER_UNDER;
constexpr uint32_t GFX2D_PASS_OVER = 1u << GFX2D_LAYER_OVER;

enum Gfx2DOp : uint8_t {
  GFX2D_OP_BG = 0,  // clears target; recording it resets the list
  GFX2D_OP_FILL_RECT,
  GFX2D_OP_DRAW_RECT,
  GFX2D_OP_LINE,
  GFX2D_OP_HLINE,
  GFX2D_OP_VLINE,
  GFX2D_OP_CIRCLE,
  GFX2D_OP_FCIRCLE,
  GFX2D_OP_TRIANGLE,
  GFX2D_OP_BLIT,
  GFX2D_OP_BLIT_SCALED,
  GFX2D_OP_BLIT_XFORM,
  GFX2D_OP_TEXT,
  GFX2D_OP_SHADED_TEXT = 13,  // shadow grid + main text (fork printShaded)
  GFX2D_OP_MODE7 = 16,  // Phase 4 native ports (Q4)
  GFX2D_OP_RACE_OUTDOOR,
  GFX2D_OP_RACE_TUNNEL,
};

#define GFX2D_CMD_BUDGET 4096  // per-frame command cap (drop+count overflow)

struct Gfx2DRecorder {
  uint8_t* pool = nullptr;  // [cmdCap command bytes][strCap string bytes]
  uint32_t cmdCap = 0;
  uint32_t strCap = 0;
  uint32_t cmdBytes = 0;
  uint32_t cmdCount = 0;
  uint32_t strUsed = 0;
  uint32_t dropped = 0;  // commands dropped on overflow
  // Band-cull tracking, PSRAM-allocated in gfxRecorderInit and sized to
  // GFX2D_CMD_BUDGET: per-layer append-order op-sequence lists, plus a
  // per-op header byte offset and full-frame y bbox indexed by op sequence.
  uint16_t* layerList[2] = {nullptr, nullptr};  // index = Gfx2DLayer
  uint32_t layerCount[2] = {0, 0};
  uint32_t* opHeader = nullptr;
  int16_t* opY0 = nullptr;
  int16_t* opY1 = nullptr;
};

bool gfxRecorderInit(Gfx2DRecorder& r, uint32_t cmdBytes, uint32_t strBytes);
void gfxRecorderFree(Gfx2DRecorder& r);
void gfxRecorderReset(Gfx2DRecorder& r);  // new frame; keeps allocation

// Record calls; false => dropped (budget or pool exceeded, dropped++).
bool gfxRecBG(Gfx2DRecorder& r, uint8_t layer, uint32_t color);
bool gfxRecFillRect(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                    int32_t w, int32_t h, uint32_t color);
bool gfxRecDrawRect(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                    int32_t w, int32_t h, uint32_t color);
bool gfxRecLine(Gfx2DRecorder& r, uint8_t layer, int32_t x0, int32_t y0,
                int32_t x1, int32_t y1, uint32_t color);
bool gfxRecHLine(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                 int32_t w, uint32_t color);
bool gfxRecVLine(Gfx2DRecorder& r, uint8_t layer, int32_t x, int32_t y,
                 int32_t h, uint32_t color);
bool gfxRecCircle(Gfx2DRecorder& r, uint8_t layer, int32_t cx, int32_t cy,
                  int32_t radius, uint32_t color);
bool gfxRecFCircle(Gfx2DRecorder& r, uint8_t layer, int32_t cx, int32_t cy,
                   int32_t radius, uint32_t color);
bool gfxRecTriangle(Gfx2DRecorder& r, uint8_t layer, int32_t x0, int32_t y0,
                    int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color);
bool gfxRecBlit(Gfx2DRecorder& r, uint8_t layer, int32_t slot, int32_t dstX,
                int32_t dstY, int32_t maskColor, float alpha, int32_t srcX,
                int32_t srcY, int32_t frameW, int32_t frameH, uint32_t flags);
bool gfxRecBlitScaled(Gfx2DRecorder& r, uint8_t layer, int32_t slot, float posX,
                      float posY, float scaleX, float scaleY, uint32_t flags,
                      int32_t maskColor, int16_t frameW, int16_t frameH,
                      int16_t frameNr, float alpha);
bool gfxRecBlitXform(Gfx2DRecorder& r, uint8_t layer, int32_t slot, float posX,
                     float posY, const Gfx2DMatrix2D& m, uint32_t flags,
                     int16_t maskColor, int16_t frameW, int16_t frameH,
                     int16_t frameNr, float alpha);
bool gfxRecText(Gfx2DRecorder& r, uint8_t layer, const char* str, int32_t x,
                int32_t y, uint32_t color, uint8_t size, uint8_t datum);
bool gfxRecTextShaded(Gfx2DRecorder& r, uint8_t layer, const char* str,
                      int32_t x, int32_t y, int8_t shadeStrength,
                      uint32_t color, uint32_t shadeColor, uint8_t size,
                      uint8_t datum);

// ---- native Mode7 / Race ops (spec 4.6, Q4: ported now, no escape hatch) ----
// Mirror the firmware RoadColors/RoadDrawFlags/RoadDimensions field-for-field;
// gameLua copies field-by-field at record time (gfx2d stays firmware-free).
struct Gfx2DRoadColors {
  uint16_t pavementA, pavementB, embankmentA, embankmentB, grassA, grassB;
  uint16_t wallA, wallB, railA, railB, lamp, mountain, centerLine, sky;
};
struct Gfx2DRoadDrawFlags {
  bool drawMountain, drawLamps, drawRails, drawCenterLine, drawTunnelDoors;
};
struct Gfx2DRoadDimensions {
  float roadWidth, embankmentWidth, centerlineWidth, railingDistance;
  float railingHeight, railingThickness, lampHeight;
};

// Mode7: texture = gfx2d sprite slot (view into the legacy pool). startY/endY
// are the truncated int32 rows the legacy drawMode7 signature takes.
bool gfxRecMode7(Gfx2DRecorder& r, uint8_t layer, int32_t slot, float camX,
                 float camY, float cameraHeight, float yawAngle, float zoom,
                 float horizonHeight, int32_t startY, int32_t endY);
// Immediate (recorder-off) Mode7 draw into a target; same kernel as replay.
void gfxDrawMode7(const Target& t, int32_t slot, float camX, float camY,
                  float cameraHeight, float yawAngle, float zoom,
                  float horizonHeight, int32_t startY, int32_t endY);
bool gfxRecRaceOutdoor(Gfx2DRecorder& r, uint8_t layer, float x, int32_t y,
                       float w, int32_t roadYOffset, float lastX, float lastW,
                       const Gfx2DRoadColors& colors, const Gfx2DRoadDrawFlags& flags,
                       const Gfx2DRoadDimensions& dims);
bool gfxRecRaceTunnel(Gfx2DRecorder& r, uint8_t layer, float x, int32_t y,
                      float w, int32_t roadYOffset, float lastX, float lastW,
                      const Gfx2DRoadColors& colors, const Gfx2DRoadDrawFlags& flags,
                      const Gfx2DRoadDimensions& dims);
// Immediate (recorder-off) Race draw into a target; same kernels as replay.
void gfxDrawRaceOutdoor(Target& t, float x, int32_t y, float w, int32_t roadYOffset,
                        float lastX, float lastW, const Gfx2DRoadColors& colors,
                        const Gfx2DRoadDrawFlags& flags, const Gfx2DRoadDimensions& dims);
void gfxDrawRaceTunnel(Target& t, float x, int32_t y, float w, int32_t roadYOffset,
                       float lastX, float lastW, const Gfx2DRoadColors& colors,
                       const Gfx2DRoadDrawFlags& flags, const Gfx2DRoadDimensions& dims);

// Replay: walks the per-layer sublists whose layer bit is set in layerMask
// (1 = UNDER only, 2 = OVER only, 3 = both; the both-layers walk merges the
// sublists by op sequence, so execution order stays record order). Ops whose
// recorded full-frame y bbox misses [yBase, yBase + t.h) are skipped without
// decoding. BG fills the target.
void gfxReplay(const Gfx2DRecorder& r, Target& t, uint32_t layerMask,
               int32_t yBase = 0);

// ---- app-wide recorder instance ----
// The game framework (gameLua) records each game frame here; engine3d replays
// the UNDER layer inside its strip loop and the OVER layer at frame present.
// Empty (pool == nullptr) until attached; every consumer no-ops when empty.
Gfx2DRecorder& gfx2dAppRecorder();
bool gfx2dAppRecorderAttach(uint32_t cmdBytes, uint32_t strBytes);
void gfx2dAppRecorderRelease();

}  // namespace gfx2d

#endif  // GFX2D_HPP