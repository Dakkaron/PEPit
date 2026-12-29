#include "engine3d.hpp"
#include "constants.h"
#include "gfx2d.hpp"
#include "gfx_backend.h"
#include "hardware/sdHandler.h"
#include <esp_cache.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <ctype.h>

/*
 * View space: +x right, +y up, +z forward (into the scene). Faces are front
 * facing when the cross product of their winding points towards the camera,
 * which matches the standard counter-clockwise winding of OBJ files.
 * Screen coordinates are Q8 fixed point, texture coordinates are Q16.
 */

#define BUCKET3D_COUNT 4096
#define PLANE_BAND_SIZE 1024   // top 1024 buckets: unkeyed plane quads, painted before all scene quads
#define SCENE_BAND3D (BUCKET3D_COUNT - PLANE_BAND_SIZE)  // bucket math bound: opaque quads sort below this
#define DEG3D_TO_RAD 0.01745329252f
#define RAD3D_TO_DEG 57.29577951f
// Vertical field of view at CameraZoom 1 is 60 degrees: 0.5/tan(30deg)
#define PROJ3D_FACTOR 0.8660254f
#define SPOT3D_DEFAULT_INNER_DEG 12.0f
#define SPOT3D_DEFAULT_OUTER_DEG 18.0f
#define LIGHT3D_MAX_RANGE 1000000000000.0f

typedef struct { float m[9]; } Mat3;

typedef struct {
  uint16_t a, b, c;
} Face3D;

/*
 * One 32-byte record per vertex so the face loop's random access to a PSRAM
 * stream costs one cache line per vertex instead of one per scratch array.
 */
typedef struct {
  float x, y, z;
  float iz;          // 1/viewZ, reused by the face loop for texture coords
  int32_t sx, sy;    // Q8 screen projection, valid only when z >= near plane
  // 32-byte records: two per 64-byte PSRAM cache line, no write straddles.
  uint32_t color;    // 0x00RRGGBB
  uint32_t pad;
} ViewVertex3D;

// pos+nrm interleaved: the update loop streams both from one cache line per
// vertex instead of following two separate arrays.
typedef struct {
  Vector3D pos;
  Vector3D nrm;
} MeshVertex3D;

typedef struct {
  bool inUse;
  uint16_t vertexCount;
  uint16_t faceCount;
  MeshVertex3D* vtx;
  int32_t* uvQ; // Q16 uv pairs, null when untextured
  Face3D* faces;
  uint8_t color[3];
  uint8_t emissive[3]; // self-illumination added to the light term
  int16_t textureIndex;
  uint8_t flipped;
  Vector3D boundsCenter;
  float boundsRadius;
  ViewVertex3D* vs; // per-frame transform scratch
  int16_t normalTextureIndex; // raw textures3D index, -1 = none
  // faces/uvQ were rewritten by the game core (load or reload) and the PSRAM
  // copy is not flushed yet; the split setup pushes them out before the xf
  // helper face-passes them from its own core. Internal DRAM: both cores see
  // the flag directly.
  bool facesDirty;
} Mesh3D;

typedef struct {
  bool inUse;
  const uint16_t* pixels;
  int16_t w;
  int16_t h;
  int16_t mask; // w-1 when w == h and w is a power of two, else -1
} Texture3D;

typedef struct {
  bool inUse;
  int16_t textureIndex;
  int32_t keyColor;    // RGB565 texel that becomes transparent, -1 = no keying
  float x, y, z;
  float spin;          // degrees, kept for TurnBillboard
  float sc, ss;        // cos/sin of the spin, ready for the draw pass
  float sx, sy;        // world size; billboards never scale in depth
  uint8_t emissive[3];
  uint8_t lit;         // scene lights shade it; off = ambient + emission only
  uint8_t hidden;
} Billboard3D;

typedef struct {
  bool inUse;
  int16_t textureIndex;  // raw textures3D index, -1 = untextured
  int32_t keyColor;      // RGB565 texel that becomes transparent, -1 = no keying
  int8_t lit;
  int8_t rings;          // LOD bands the creation vertex budget bought
  int16_t normalTextureIndex; // raw textures3D index, -1 = none
} Plane3D;

typedef struct {
  bool inUse;
  int16_t meshIndex;   // raw meshes3D index, -1 for pivot/camera/light entities
  int16_t parentIndex;
  float x, y, z;
  float pitch, yaw, roll;
  float sx, sy, sz;
  uint8_t color[3];
  int16_t emissive[3];   // added to the light term, -1 = use the mesh's emissive
  uint8_t hidden;
  int8_t order;
  int8_t kind;         // ENTITY3D_KIND_*
  int16_t compIndex;   // lights3D/cameras3D slot for light/camera entities
  int16_t textureIndex; // raw textures3D override, -1 = use the mesh's texture
  int8_t shading;      // SHADING3D_* override, -1 = use the world default
} Entity3D;

typedef struct {
  bool inUse;
  float zoom, nearPlane, farPlane; // position and rotation live on the entity
} Camera3D;

typedef struct {
  bool inUse;
  uint8_t type;
  float r, g, b;        // 0..1
  float range, invRange, rangeSq; // range<=0 means infinite range
  float cosInner, cosOuter, cosInvDelta;
  // View space caches, refreshed every updateWorld3D() from the light
  // entity's world transform.
  float vx, vy, vz;
  float bx, by, bz;
  float tx, ty, tz;     // direction towards the light (directional lights)
  // Fixed-point mirrors refreshed with the view caches, consumed by the
  // per-pixel shading paths (raster modes 4/5). Q5 positions are clamped to
  // +-4095.97 world units and ranges to 1181.25 units so that every product
  // downstream stays inside 32 bits.
  int32_t rQ, gQ, bQ;            // 0..255
  int32_t vxQ5, vyQ5, vzQ5;
  int32_t rangeQ5, rangeSqQ10;   // range<=0 (infinite) clamps to the Q5 range cap
  int32_t invRangeQ15;
  int32_t bwxQ10, bwyQ10, bwzQ10; // view-space beam dir (local +z), Q10 signed
  int32_t cosInnerQ10, cosOuterQ10, cosInvDeltaQ10;
} Light3D;

/* Shading 4/5/6 payloads, out-of-line: modes 0-3 (vertex-lit / flat /
 * uniform-lit — most of a typical scene) never touch them, so keeping them
 * out shrinks the draw-list stride 304 B -> 132 B (sort/chain/face-write
 * traffic) and pixel-face payloads append to one dense PSRAM arena instead
 * of scattered node tails. Indexed by TriDraw3D.shadeIdx (-1 = none);
 * per core, the shade count never exceeds the draw count, so each arena half
 * is bounded by W3D_DRAW_HALF3D. Cross-core: each core flushes its own half
 * (the game core via the rp3 legs, the helper before its done signal). */
typedef struct {
  const uint16_t* normPix;  // normal map pixels, null = constant quad normal
  int16_t hybV[4][3][3];    // shading 4: per corner vertex, tangent-space direction
                            // weighted light sums (color*att*dir), units Q6, interpolated
  int16_t hybAmb[3];        // shading 4/5/6: ambient+emissive in light units 0..255
  int16_t nrmQ10[3];        // shading 5/6 constant view normal (Q10) when no normal map
  int16_t tbasQ10[3][3];    // shading 5/6 view tangent basis [T,B,N][axis] Q10
  float wpos[4][3];         // shading 5/6: view position * iz (perspective attr)
  uint8_t lightMask;        // shading 4/5/6: light slots that can reach this quad
} Shade3D;

typedef struct {
  /* Painter-chain hot set: bucket insertion, the chain build and the early-Z
   * reverse walk read/write nothing outside these 32 bytes, so one cache line
   * per node covers them — before, the sort/chain passes streamed the whole
   * entry per draw out of PSRAM. */
  int16_t next;
  int16_t nextRev;          // early-Z near->far walk: insertion-order chain per bucket
  int32_t keyColor;       // RGB565 texel skipped as transparent, -1 = no keying
  int32_t sy[4];
  uint8_t vertexCount;    // 4 only after near plane clipping
  uint8_t mode;           // 0 flat, 1 gouraud, 2 gouraud+texture, 3 texture uniform light,
                          // 4 texture+hybrid normal map, 5 texture+full per-pixel lights,
                          // 6 texture+per-pixel lights, fixed-point interpolation
  uint8_t zBand;            // 1 = plane quad: binned in the reserved high bucket band
  int8_t orderOff;
  float zKey;
  // Raster hot set.
  int32_t sx[4];
  // Screen-linear uv times 1/viewZ; dividing ru/rz gives perspective-correct uv.
  float ru[4], rv[4];
  float rz[4];
  uint32_t color[4];
  const uint16_t* tex;    // null unless textured
  int16_t texW, texH, texMask;
  uint32_t flatColor;
  int16_t shadeIdx;       // Shade3D slot for the shading 4/5/6 payload, -1 = none
} TriDraw3D;

/*
 * Arrays the core 0 xf helper shares with core 1. They live in internal DRAM,
 * which on the ESP32-S3 is not in the cache address space at all (only the
 * external PSRAM mapping has per-core D-caches), so both cores read it
 * straight from memory: no cache maintenance possible or needed, and
 * esp_cache_msync outright rejects internal addresses. Only the PSRAM streams
 * (mesh vtx, per-entity scratch) get msync legs. Semaphores order the
 * hand-off; see the split section near updateWorld3D.
 */
typedef struct {
  Mat3 basis;
  float camX, camY, camZ;
  float nearPlane, farPlane;
  float projScale, vpCx, vpCy, tanHalfX, tanHalfY;
  float ambient[3];
  int8_t activeLights[LIGHT3D_LIMIT];
  int8_t activeLightCount;
  bool dynamicLighting;
} XfFrameCtx3D;

typedef struct {
  int32_t verts;
  int32_t failed;  // core 1 skips helper-owned entities when set
  int32_t busyUs;  // helper wake-to-done time (xf drain + face passes + flush)
  uint64_t culledLo, culledHi;
  // Face-tail split: the helper face-passes its own claims into the upper
  // arena half. Counts are 0 when failed (the half stays unreferenced); the
  // z range covers only the helper's submitted faces.
  int32_t draws, shades;
  float zLo, zHi;
} XfHelperResult3D;

/* Per-core draw-list append target: the game core appends from slot 0 up,
 * the xf helper from W3D_DRAW_HALF3D up — exclusive halves, so no append
 * ever races and no cache line is ever written by both cores. shadeIdxBase
 * keeps claimed shade slots arena-absolute for the raster consumer. */
typedef struct {
  int32_t* drawCount;
  TriDraw3D* drawBase;
  int32_t drawCap;
  int32_t* shadeCount;
  Shade3D* shadeBase;
  int32_t shadeIdxBase;
} FaceOut3D;

typedef struct {
  XfFrameCtx3D ctx;
  XfHelperResult3D res;
  ViewVertex3D* scratch[ENTITY3D_LIMIT];
  Mesh3D meshes[MESH3D_LIMIT];
  Entity3D entities[ENTITY3D_LIMIT];
  Light3D lights[LIGHT3D_LIMIT];
} W3dSplitShared3D;
static W3dSplitShared3D w3dSplitShared3D;

#define meshes3D (w3dSplitShared3D.meshes)
#define entities3D (w3dSplitShared3D.entities)
#define lights3D (w3dSplitShared3D.lights)
static Texture3D textures3D[TEXTURE3D_LIMIT];
static Camera3D cameras3D[CAMERA3D_LIMIT];
// Core 0 only: the split helper runs entity xf passes, never billboards or
// planes, so these pools need no cache-safe placement.
static Billboard3D billboards3D[BILLBOARD3D_LIMIT];
static Plane3D planes3D[PLANE3D_LIMIT];

// Wedges per LOD ring; a power of two so the wedge index wraps with a mask.
#define PLANE3D_WEDGES 16
// Ring budget is int8_t on Plane3D; 32 keeps headroom for dense-ground games.
#define PLANE3D_MAX_RINGS 32

// Scratch/vtx allocations round up to whole 64-byte cache lines so every
// split msync leg on them is line-exact.
static inline size_t viewVertsSpan3D(uint16_t vc) {
  return ((size_t)vc * sizeof(ViewVertex3D) + 63) & ~(size_t)63;
}
static inline size_t meshVtxSpan3D(uint16_t vc) {
  return ((size_t)vc * sizeof(MeshVertex3D) + 63) & ~(size_t)63;
}
static TriDraw3D* drawList3D = nullptr;
static Shade3D* shade3D = nullptr;
static int32_t shadeCount3D = 0;
static int16_t* bucketHeads3D = nullptr;
static int16_t* bucketRevHeads3D = nullptr;
/* (b)2: the xf helper bucket-inserts its arena half into its own heads array
 * (PSRAM, written only by the helper core) + its own used bitmap; the game
 * core M2C-invalidates the array post-done and merges the bitmap with an OR
 * (internal DRAM, coherent, done-ordered). Sequential frames never read the
 * helper pair — w3dHelperChainsLive3D gates every walk, so stale contents are
 * unreferenced and nobody has to clear them. */
static int16_t* bucketHeadsHelper3D = nullptr;
// Used-bucket bitmap (512 B internal): the bucket arrays live in PSRAM and a
// frame fills well under a quarter of the 4096 buckets, so the chain build and
// the raster walks skip empty buckets through this cache-resident bitmap
// instead of paying a PSRAM miss per empty bucket.
static uint32_t bucketUsed3D[BUCKET3D_COUNT / 32] = {0};
static uint32_t bucketUsedHelper3D[BUCKET3D_COUNT / 32] = {0};
static int32_t drawCount3D = 0;
/* Face-tail split: the draw/shade arenas halve into two line-aligned halves —
 * slots [0, W3D_DRAW_HALF3D) belong to the game core, the rest to the xf
 * helper. Each core appends through its own cursor (no atomics needed), and
 * the per-core D-caches never see the other's writes on a shared line: at the
 * 136 B stride 7 of 8 adjacent slot pairs straddle a cache line boundary, so
 * interleaved appends would corrupt (each core's flush wins per line, each
 * copy half-stale). W3D_DRAW_HALF3D is a multiple of 64, so the boundary is
 * line-exact for any slot stride. w3dDrawCap3D is the active per-core cap:
 * the half while the split runs, the full arena on the sequential path. */
#define W3D_DRAW_HALF3D (WORLD3D_MAX_TRIANGLES / 2)
static int32_t w3dDrawCap3D = WORLD3D_MAX_TRIANGLES;
static float ambient3D[3] = {0.5f, 0.5f, 0.5f};
static int8_t shadingMode3D = SHADING3D_VERTEX; // world default; -1 on an entity inherits it
static bool world3DNormalNearest3D = false;   // nm sampler: bilinear 4-texel blend by default
/* Hardcoded block-lighting configs (raster mode 5 only), locked by the
 * 2026-12-26 quality verdicts: 0 = off; 1 = 2x2 whole light sum shared
 * (block-representative normal); 2 = 3x3 position terms shared (nm + N·L
 * per pixel); 3 = 4x4 position terms shared. Each config is a separate
 * self-contained straight-line fill path (literal block size, unrolled
 * bodies). setLightBlockMode3D maps the (w, h, nmPerPixel) triple onto
 * these; any other combination disables blocking. */
static int32_t g_blkMode3D = 0;
static uint32_t g_b4SimdBatches = 0;
static uint32_t g_b4ScalarBlocks = 0;

void setLightBlockMode3D(int w, int h, bool nmPerPixel, bool simd, bool nr2) {
  if (w == 2 && h == 2 && !nmPerPixel) g_blkMode3D = 1;
  else if (w == 3 && h == 3 && nmPerPixel) g_blkMode3D = 2;
  else if (w == 4 && h == 4 && nmPerPixel) g_blkMode3D = nr2 ? 5 : (simd ? 4 : 3);
  else g_blkMode3D = 0;
}
static bool world3DReady = false;
// Slot 0 starts as an implicit camera so meshes render before the game makes
// one; the first CreateCamera replaces it so game camera settings take effect.
static bool implicitCamera3D = false;

/* Public handles are kind-tagged by range (see handle bases in engine3d.hpp);
 * everything below the API boundary works on raw array indices. */
static Entity3D* entityFromHandle3D(int16_t handle) {
  if (handle < ENTITY3D_HANDLE_BASE || handle >= ENTITY3D_HANDLE_BASE + ENTITY3D_LIMIT)
    return nullptr;
  Entity3D* e = &entities3D[handle - ENTITY3D_HANDLE_BASE];
  return e->inUse ? e : nullptr;
}

static Mesh3D* meshFromHandle3D(int16_t handle) {
  if (handle < MESH3D_HANDLE_BASE || handle >= MESH3D_HANDLE_BASE + MESH3D_LIMIT)
    return nullptr;
  Mesh3D* m = &meshes3D[handle - MESH3D_HANDLE_BASE];
  return m->inUse ? m : nullptr;
}

static Billboard3D* billboardFromHandle3D(int16_t handle) {
  if (handle < BILLBOARD3D_HANDLE_BASE || handle >= BILLBOARD3D_HANDLE_BASE + BILLBOARD3D_LIMIT)
    return nullptr;
  Billboard3D* b = &billboards3D[handle - BILLBOARD3D_HANDLE_BASE];
  return b->inUse ? b : nullptr;
}

/* Core slot of the running executor: the w3drp helper is pinned to core 0,
 * the game loop runs on core 1, so the slot indexes the per-core raster state. */
static inline int w3dRastSlot3D() {
#if defined(ESP32) || defined(ESP_PLATFORM)
  return xPortGetCoreID() & 1;
#else
  return 0;
#endif
}

/* Per-core raster state: in the 3D replay split both cores run strip bodies
 * concurrently, so every reader/writer below indexes by the executor's slot. */
static uint16_t* fb3D[2] = {nullptr, nullptr};
static int32_t fbW3D[2] = {0, 0}, fbH3D[2] = {0, 0};

/* Phase 3 strip streaming: raster band [bandY03D, bandY13D). The strip loop
 * points fb3D at the strip buffer and writes band-local rows; triangles
 * reject against the band via the syStart/syEnd clamp in rasterTriPart3D. */
static int32_t bandY03D[2] = {0, 0}, bandY13D[2] = {0x7FFFFFFF, 0x7FFFFFFF};
// Recorder-mode deferred frame: RenderWorld updated only; the strip loop
// runs at frame end (blitWorld3DFrame3D) so OVER ops recorded after the
// RenderWorld call composite into the strips too (spec 4.1 steps 3-7).
static bool w3dFrameDeferred3D = false;
static uint32_t stripBG3D = 0x0000;  // logical RGB565; stored panel-ordered
/* Per-slot strip color pair (slot = hardware core, w3dRastSlot3D): each core
 * alternates between its own two buffers — the GDMA streams straight from
 * them (no bounce memcpy), and the pair-mate's last transfer is two strips
 * old (~13 ms), long finished when the cursor returns, so selection never
 * blocks. The shared 3-buffer pool's hand-off wait (own GDMA pending while
 * the third buffer is the other core's render) is gone by construction: each
 * slot is touched by exactly one task, so the flip needs no lock. Slots
 * [0]/[1] = rp task (hw core 0), [2]/[3] = game core (hw core 1). Host: one
 * buffer, synchronous present. */
static uint16_t* stripBufs3D[4] = {nullptr, nullptr, nullptr, nullptr};
static int32_t stripBufPoolCount3D = 0;
static uint8_t nextStripBuf3D[2] = {0, 0};
/* Phase 3.5 early-Z (spec 4.5): per-strip quantized view-Z, 0xFFFF = untouched.
 * zBufEnabled3D is the runtime toggle (default ON, re-armed by resetWorld3D);
 * zTest3D is only set during a strip draw. zScale/zOff normalize this frame's
 * drawn depth range (zLo..zHi) to 16 bits. */
static bool zBufEnabled3D = true;
// One depth buffer per core slot: the 3D split lets both cores raster at once;
// a failed allocation only costs that core its early-Z (painter fallback).
static uint16_t* stripZBuf3D[2] = {nullptr, nullptr};
static float zScaleFrame3D = 0.0f;
static float zOffFrame3D = 0.0f;
static bool zTest3D[2] = {false, false};
static bool zWrite3D[2] = {false, false};  // opaque pass writes depth; keyed pass is read-only
/* Strip height: a multiple of 4 (the 4x4 lighting blocks sit on the absolute
 * screen grid — strip boundaries must land on block boundaries; H=15 was
 * rejected for splitting blocks) AND 240/H even, so the two-core even/odd
 * strip split balances exactly: 20 strips = 10+10. H=16 gave 15 strips =
 * 8+7, taxing the game core's chain +3.15 ms/frame (ideal raster wall
 * 47.25 vs its 50.4). H=12 also cuts strip+zbuf RAM 15 KB (pool 4x7,680 +
 * zbuf 2x7,680 = 46,080 B). Per-strip overhead (windows, (tri,strip) pairs)
 * rises ~30% — net ~-2.1 ms expected; device A/B pending. */
#ifndef H_STRIP3D
#define H_STRIP3D 12
#endif
#define STRIP3D_COUNT ((SCREEN_HEIGHT + H_STRIP3D - 1) / H_STRIP3D)
/* Per-strip triangle chains: the bucket walk's painter order (far->near)
 * restricted to the rows each strip presents, so the strip loop visits only
 * the tris that can touch its band instead of all 4096 buckets per strip. */
static uint16_t* stripChain3D = nullptr;
static uint32_t stripChainCnt3D[STRIP3D_COUNT];  // write cursor while building; end offset after
static uint32_t stripChainOff3D[STRIP3D_COUNT];
static bool stripChainsReady3D = false;

/* Render viewport semantics: the projection scale stays tied to the full
 * display height and the camera axis hits the viewport center, so the
 * world image is the full-screen one, just windowed — moving a viewport of
 * unchanged size shifts the picture by the same amount. Pixels outside it
 * are never drawn, and the gap fill blacks them like any untouched pixel. */
static int16_t vpX3D = 0, vpY3D = 0, vpW3D = 0, vpH3D = 0; // requested; w/h 0 = whole display
static int16_t vpL3D = 0, vpT3D = 0, vpR3D = 0, vpB3D = 0; // resolved, right/bottom exclusive
static float vpCx3D = 0, vpCy3D = 0;                       // resolved center

void setWorld3DViewport3D(int16_t x, int16_t y, int16_t w, int16_t h) {
  vpX3D = x;
  vpY3D = y;
  vpW3D = w;
  vpH3D = h;
}

static void resolveViewport3D(int32_t sw, int32_t sh) {
  int32_t x = vpX3D, y = vpY3D, w = vpW3D, h = vpH3D;
  if (w <= 0 || h <= 0) { x = 0; y = 0; w = sw; h = sh; }
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x >= sw) x = sw - 1;
  if (y >= sh) y = sh - 1;
  if (x + w > sw) w = sw - x;
  if (y + h > sh) h = sh - y;
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  vpL3D = x;
  vpT3D = y;
  vpR3D = x + w;
  vpB3D = y + h;
  vpCx3D = x + w * 0.5f;
  vpCy3D = y + h * 0.5f;
}

// Phase timings and workload counters; only cost anything while the
// debugLogRender3D system config flag turns them on.
static bool perf3DEnabled = false;
static World3DPerf3D perf3D = {};
static World3DPerf3D perf3DReportBase3D = {};
static uint32_t perf3DReportMs3D = 0;
static int64_t w3dPerfFrameT3D = 0;

static void setupDefaultCamera3D() {
  memset(cameras3D, 0, sizeof(cameras3D));
  cameras3D[0].inUse = true;
  cameras3D[0].zoom = 1.0f;
  cameras3D[0].nearPlane = 1.0f;
  cameras3D[0].farPlane = 5000.0f;
  Entity3D* e = &entities3D[0];
  memset(e, 0, sizeof(Entity3D));
  e->inUse = true;
  e->kind = ENTITY3D_KIND_CAMERA;
  e->compIndex = 0;
  e->meshIndex = -1;
  e->parentIndex = -1;
  e->textureIndex = -1;
  e->z = -100;
  implicitCamera3D = true;
}

/* Build-time feature toggle: ENGINE3D_TEXCACHE lives in constants.h (set to
 * 0 there to A/B the texcache speedup). */
#ifndef ENGINE3D_TEXCACHE
#define ENGINE3D_TEXCACHE 1
#endif
#ifndef ENGINE3D_OVERDRAW_STATS
#define ENGINE3D_OVERDRAW_STATS 0
#endif
#if ENGINE3D_OVERDRAW_STATS
// Measurement build (host-compat): counts every scene-raster pixel write so the
// 3D-on-3D overdraw can be measured without hardware. Counts only — the
// framebuffer is never touched by this path.
static uint8_t* overdrawBuf3D = nullptr;
// Band-local rows: add the band offset so each strip counts into its own
// pixel range (bands would otherwise share indices 0..w*H_STRIP3D).
#define OVERDRAW_COUNT(row, x) (overdrawBuf3D[(size_t)((row) - fb3D[slot]) + (size_t)bandY03D[slot] * (size_t)fbW3D[slot] + (size_t)(x)]++)
#else
#define OVERDRAW_COUNT(row, x) ((void)0)
#endif

#if ENGINE3D_TEXCACHE
/* Small-texture IRAM cache: raster reads from an internal-RAM copy of
 * PSRAM-resident textures up to TEXCACHE3D_MAXBYTES (a QSPI PSRAM line fetch
 * costs tens of cycles; internal RAM is 1-2). Textures that already live in
 * internal RAM pass through untouched. Slots key on the PSRAM source pointer,
 * so every texture load flushes the cache (a freed sprite may return at the
 * same address).
 * The arena is ONE shared pool: the slot<->src mapping is rebuilt only at the
 * frame boundary (texCacheRebuild3D from updateWorld3D, after both helper
 * tasks are joined), so slots are immutable for the whole frame and the
 * raster path scans them lock-free — no torn-texel eviction-vs-read race.
 * Selection is by decayed per-frame usage frequency summed over both cores,
 * so a texture used by entities on both cores occupies one slot. */
#define TEXCACHE3D_SLOTS 12
#define TEXCACHE3D_MAXBYTES 8192
typedef struct { const uint16_t* src; uint16_t* iram; int16_t reg; } TexCacheSlot3D;
static TexCacheSlot3D texCache3D[TEXCACHE3D_SLOTS];
/* Per-entry touch counters, core-indexed: each core only ever writes its own
 * [entry][coreID] word, so no two writers share a location and the increments
 * need no locking. Score folds freq in at the boundary (decay half, add this
 * frame's touches) and drives the rebuild's top-N selection. */
static uint32_t texFreq3D[TEXTURE3D_LIMIT][2];
static uint32_t texScore3D[TEXTURE3D_LIMIT];

static void texCacheInit3D() {
  for (int i = 0; i < TEXCACHE3D_SLOTS; i++) {
    texCache3D[i].src = nullptr;
    texCache3D[i].reg = -1;
    texCache3D[i].iram = nullptr;
  }
}

static void texCacheFlush3D() {
  for (int i = 0; i < TEXCACHE3D_SLOTS; i++) { texCache3D[i].src = nullptr; texCache3D[i].reg = -1; }
}

/* Frame-boundary rebuild: the only writer of the slot map, and it runs where
 * no rasterizer is live (updateWorld3D, both helper tasks joined), so the
 * plain slot reads in texCacheGet3D below cannot observe a torn update. */
static void texCacheRebuild3D() {
  for (int16_t i = 0; i < TEXTURE3D_LIMIT; i++) {
    texScore3D[i] = texScore3D[i] / 2 + texFreq3D[i][0] + texFreq3D[i][1];
    texFreq3D[i][0] = 0;
    texFreq3D[i][1] = 0;
  }
  int16_t pick[TEXCACHE3D_SLOTS];
  int pickCnt = 0;
  bool taken[TEXTURE3D_LIMIT] = {false};
  for (int s = 0; s < TEXCACHE3D_SLOTS; s++) {
    int16_t best = -1;
    for (int16_t i = 0; i < TEXTURE3D_LIMIT; i++) {
      if (taken[i]) continue;
      const Texture3D* tex = &textures3D[i];
      if (!tex->inUse || !tex->pixels || esp_ptr_internal(tex->pixels)) continue;
      const int32_t bytes = (int32_t)tex->w * tex->h * 2;
      if (bytes <= 0 || bytes > TEXCACHE3D_MAXBYTES) continue;
      if (best < 0 || texScore3D[i] > texScore3D[best]) best = i;
    }
    if (best < 0) break;
    taken[best] = true;
    pick[pickCnt++] = best;
  }
  bool slotKeep[TEXCACHE3D_SLOTS] = {false};
  for (int p = 0; p < pickCnt; p++) {
    const Texture3D* tex = &textures3D[pick[p]];
    int keepSlot = -1, freeSlot = -1;
    for (int s = 0; s < TEXCACHE3D_SLOTS; s++) {
      if (!texCache3D[s].iram) continue;
      if (texCache3D[s].src == tex->pixels) { keepSlot = s; break; }
      if (!texCache3D[s].src && freeSlot < 0) freeSlot = s;
    }
    if (keepSlot >= 0) {
      texCache3D[keepSlot].reg = pick[p];
      slotKeep[keepSlot] = true;
      continue;
    }
    if (freeSlot < 0) continue;
    // Lazy slot memory: a game using fewer than TEXCACHE3D_SLOTS cacheable
    // textures never pays the 8 KB per unused slot (up to 96 KB internal).
    if (!texCache3D[freeSlot].iram) {
      texCache3D[freeSlot].iram = (uint16_t*)heap_caps_malloc(TEXCACHE3D_MAXBYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (!texCache3D[freeSlot].iram) continue;  // heap tight: leave this texture uncached
    }
    const int32_t bytes = (int32_t)tex->w * tex->h * 2;
    if (perf3DEnabled) {
      int64_t texT03D = esp_timer_get_time();
      memcpy(texCache3D[freeSlot].iram, tex->pixels, (size_t)bytes);
      perf3D.texMissUs += (int32_t)(esp_timer_get_time() - texT03D);
      perf3D.texMissCount++;
      perf3D.texMissBytes += (uint32_t)bytes;
    } else {
      memcpy(texCache3D[freeSlot].iram, tex->pixels, (size_t)bytes);
    }
    texCache3D[freeSlot].src = tex->pixels;
    texCache3D[freeSlot].reg = pick[p];
    slotKeep[freeSlot] = true;
  }
  for (int s = 0; s < TEXCACHE3D_SLOTS; s++) {
    if (slotKeep[s]) continue;
    texCache3D[s].src = nullptr;
    texCache3D[s].reg = -1;
  }
}

/* Read path, lock-free on both cores: slot map is immutable mid-frame, so a
 * hit returns the IRAM copy and a miss passes the PSRAM source through
 * unchanged (no mid-frame fill, no mid-frame eviction). The registry scan
 * finds the entry to charge the caller core's freq counter. */
static uint16_t* texCacheGet3D(const uint16_t* src, int32_t bytes, int slot) {
  if (!src || bytes <= 0 || bytes > TEXCACHE3D_MAXBYTES) return (uint16_t*)src;
  if (esp_ptr_internal(src)) return (uint16_t*)src;
  const int c = slot & 1;
  for (int i = 0; i < TEXCACHE3D_SLOTS; i++) {
    const uint16_t* cached = texCache3D[i].src;
    if (cached == src) {
      texFreq3D[texCache3D[i].reg][c]++;
      return texCache3D[i].iram;
    }
  }
  for (int16_t i = 0; i < TEXTURE3D_LIMIT; i++) {
    if (textures3D[i].inUse && textures3D[i].pixels == src) {
      texFreq3D[i][c]++;
      break;
    }
  }
  return (uint16_t*)src;
}
#endif  // ENGINE3D_TEXCACHE

/* Cache-leg buffers need line-exact address AND size: the reader-side M2C
 * invalidates pad their ranges to whole 64B lines, and an unaligned buffer's
 * padding lines hold neighbouring heap metadata — discarding those dirty
 * lines loses tlsf writes and corrupts the free list (the intermittent
 * remove_free_block/block_trim_free asserts). */
static void* allocLeg64(size_t bytes, uint32_t caps) {
  return heap_caps_aligned_alloc(64, (bytes + 63) & ~(size_t)63, caps);
}

static bool ensureWorld3D() {
  if (world3DReady) return true;
  drawList3D = (TriDraw3D*)allocLeg64(sizeof(TriDraw3D) * WORLD3D_MAX_TRIANGLES, MALLOC_CAP_SPIRAM);
  shade3D = (Shade3D*)allocLeg64(sizeof(Shade3D) * WORLD3D_MAX_TRIANGLES, MALLOC_CAP_SPIRAM);
  bucketHeads3D = (int16_t*)allocLeg64(sizeof(int16_t) * BUCKET3D_COUNT, MALLOC_CAP_SPIRAM);
  bucketRevHeads3D = (int16_t*)allocLeg64(sizeof(int16_t) * BUCKET3D_COUNT, MALLOC_CAP_SPIRAM);
  bucketHeadsHelper3D = (int16_t*)allocLeg64(sizeof(int16_t) * BUCKET3D_COUNT, MALLOC_CAP_SPIRAM);
  // A missing chain arena is not fatal: the strip loop falls back to the
  // full bucket walk for every frame.
  stripChain3D = (uint16_t*)allocLeg64((size_t)WORLD3D_MAX_TRIANGLES * STRIP3D_COUNT * sizeof(uint16_t),
                                       MALLOC_CAP_SPIRAM);
  if (!drawList3D || !shade3D || !bucketHeads3D || !bucketRevHeads3D || !bucketHeadsHelper3D) {
    Serial.println("engine3d: failed to allocate world memory in PSRAM!");
    return false;
  }
#if ENGINE3D_TEXCACHE
  texCacheInit3D();
#endif
#if ENGINE3D_OVERDRAW_STATS
  if (!overdrawBuf3D) overdrawBuf3D = (uint8_t*)heap_caps_malloc(320 * 240, MALLOC_CAP_SPIRAM);
#endif
  setupDefaultCamera3D();
  world3DReady = true;
#if W3D_PERF_DEBUG
  setWorld3DDebug3D(true);
#endif
  return true;
}

// 64-byte alignment and rounding: finishMesh3D hands these buffers straight to
// m->vtx, and the split vtx cache leg (M2C) requires line-exact address and size.
static void* grow3D(void* ptr, size_t newBytes) {
  size_t alignedBytes = (newBytes + 63) & ~(size_t)63;
  void* p = heap_caps_realloc(ptr, alignedBytes, MALLOC_CAP_SPIRAM);
  if (!p) return nullptr;
  if (((uintptr_t)p & 63) == 0) return p;
  void* a = heap_caps_aligned_alloc(64, alignedBytes, MALLOC_CAP_SPIRAM);
  if (!a) return p; // out of PSRAM: keep working unaligned, just lose the split leg
  memcpy(a, p, newBytes);
  heap_caps_free(p);
  return a;
}

static void mat3Mul3D(const Mat3* a, const Mat3* b, Mat3* out) {
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      out->m[i*3+j] = a->m[i*3]*b->m[j] + a->m[i*3+1]*b->m[3+j] + a->m[i*3+2]*b->m[6+j];
    }
  }
}

// Rotation local->world: yaw about +y, then pitch about +x (positive pitch looks up),
// then roll about +z. All angles in degrees.
static void mat3FromEuler3D(float pitchDeg, float yawDeg, float rollDeg, Mat3* out) {
  float p = pitchDeg * DEG3D_TO_RAD;
  float y = yawDeg * DEG3D_TO_RAD;
  float r = rollDeg * DEG3D_TO_RAD;
  float cy = cosf(y), sy = sinf(y);
  float cp = cosf(p), sp = sinf(p);
  float cr = cosf(r), sr = sinf(r);
  float x00 = cr,   x01 = -sr,  x02 = 0;
  float x10 = cp*sr, x11 = cp*cr, x12 = sp;
  float x20 = -sp*sr, x21 = -sp*cr, x22 = cp;
  out->m[0] = cy*x00 + sy*x20;
  out->m[1] = cy*x01 + sy*x21;
  out->m[2] = cy*x02 + sy*x22;
  out->m[3] = x10;
  out->m[4] = x11;
  out->m[5] = x12;
  out->m[6] = -sy*x00 + cy*x20;
  out->m[7] = -sy*x01 + cy*x21;
  out->m[8] = -sy*x02 + cy*x22;
}

static void mat3Transpose3D(const Mat3* a, Mat3* out) {
  out->m[0] = a->m[0]; out->m[1] = a->m[3]; out->m[2] = a->m[6];
  out->m[3] = a->m[1]; out->m[4] = a->m[4]; out->m[5] = a->m[7];
  out->m[6] = a->m[2]; out->m[7] = a->m[5]; out->m[8] = a->m[8];
}

static inline uint16_t rgbTo5653D(uint32_t rgb) {
  uint32_t r = (rgb >> 16) & 0xFF;
  uint32_t g = (rgb >> 8) & 0xFF;
  uint32_t b = rgb & 0xFF;
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static inline void unpackColor3D(uint32_t c, int32_t* r, int32_t* g, int32_t* b) {
  *r = (int32_t)((c >> 16) & 0xFF) << 8;
  *g = (int32_t)((c >> 8) & 0xFF) << 8;
  *b = (int32_t)(c & 0xFF) << 8;
}

static inline int32_t clamp3DI(int32_t v, int32_t lo, int32_t hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

static inline float emissiveLevel3D(uint8_t v) { return (float)v * (1.0f / 255.0f); }

// Emissive term as a 0..1 light level added to whatever the surface receives;
// the entity value overrides the mesh's, -1 inherits the mesh.
static inline float emissiveLight3D(int16_t entityValue, uint8_t meshValue) {
  return emissiveLevel3D(entityValue >= 0 ? (uint8_t)entityValue : meshValue);
}

/*
 * The S3 FPU runs add/sub/mul but has no divide or square root instruction, so
 * 1.0f/x and sqrtf() compile to library calls (__divsf3/sqrtf relocations are
 * visible in this file's firmware object) which dominated the hot loops. The
 * bit-hack seed plus Newton iterations below keep the hot path entirely in
 * FPU instructions. The bit view uses a union pun because the memcpy idiom is
 * not equivalent on this target — Xtensa -Os emits real memcpy calls.
 * Worst-case relative error over 0.001..3000: 1.8e-7 (reciprocal),
 * 4.7e-6 (reciprocal sqrt) — below RGB565 resolution.
 */
union FloatBits32 { float f; uint32_t u; };

static inline float fastRecip3D(float x) {
  FloatBits32 b;
  b.f = x;
  uint32_t exponent = (b.u >> 23) & 0xFF;
  if (exponent == 0 || exponent >= 254) return 1.0f / x; // zero, denormal, inf, nan
  b.u = 0x7EF311C2u - b.u;
  float y = b.f;
  y *= 2.0f - x * y;
  y *= 2.0f - x * y;
  y *= 2.0f - x * y;
  return y;
}

/* B5 A/B variant: 2 Newton iterations with the tuned seed -> 6.7e-6 max
 * relative error (measured, dense sweep). Sub-LSB for every consumer: zq
 * 0.44 LSB, Q16 texel flips ~0.04% of px, Q5 light pos ~0.04. */
static inline float fastRecip3D2(float x) {
  FloatBits32 b;
  b.f = x;
  uint32_t exponent = (b.u >> 23) & 0xFF;
  if (exponent == 0 || exponent >= 254) return 1.0f / x; // zero, denormal, inf, nan
  b.u = 0x7EF312C3u - b.u;
  float y = b.f;
  y *= 2.0f - x * y;
  y *= 2.0f - x * y;
  return y;
}

static inline float fastInvSqrt3D(float x) {
  FloatBits32 b;
  b.f = x;
  uint32_t exponent = (b.u >> 23) & 0xFF;
  if (exponent == 0 || exponent >= 254) return 1.0f / sqrtf(x);
  b.u = 0x5F3759DFu - (b.u >> 1);
  float y = b.f;
  float half = 0.5f * x;
  y *= 1.5f - half * y * y;
  y *= 1.5f - half * y * y;
  return y;
}

/*
 * Fixed-point core for the per-pixel shading paths (raster modes 4/5).
 * Q5 view positions (1 unit = 32, clamped +-131071) keep squared distances
 * under 2^32 once the per-axis range early-out has rejected |d| > rangeQ5,
 * so the whole per-pixel light loop stays in integer adds/muls/shifts.
 * Integer forms are the prerequisite for an Xtensa MAC16/accx span-batch
 * kernel; that asm lives under __XTENSA__ gates and the scalar C below is
 * the reference both the device and the PEPitCompat host tests run.
 */
#define W3D_Q5_CLAMP 131071
#define W3D_PIX_RANGE_Q5 37800 // 1181.25 units: 3 * this^2 < 2^32

static inline int32_t w3dClampQ5(float v) {
  float s = v * 32.0f;
  if (s > (float)W3D_Q5_CLAMP) return W3D_Q5_CLAMP;
  if (s < -(float)W3D_Q5_CLAMP) return -W3D_Q5_CLAMP;
  return (int32_t)s;
}

static inline int32_t w3dQ10(float v) {
  int32_t q = (int32_t)(v * 1024.0f + (v >= 0.0f ? 0.5f : -0.5f));
  if (q > 1024) return 1024;
  if (q < -1024) return -1024;
  return q;
}

/* Q10/Q16 quantisation for the fixed-point per-pixel mode (raster 6): the
 * attribute walk (u*iz, v*iz, x*iz, y*iz) runs on integers stepped by Q10
 * deltas (Q10 keeps the +-16-tile plane uv inside int32); iz alone needs Q16
 * for the rsqrt-seeded depth reciprocal. */
static inline int32_t w3dAttrQ10(float v) {
  return (int32_t)(v * 1024.0f + (v >= 0.0f ? 0.5f : -0.5f));
}
static inline int32_t w3dQ16(float v) {
  return (int32_t)(v * 65536.0f + (v >= 0.0f ? 0.5f : -0.5f));
}

// Seed tables for 2^24/sqrt(x): E covers the 6-bit mantissa m in [64,128)
// with x = m * 2^even, O covers x = 2m * 2^even-1 (mantissa 2m in [128,256)).
static const uint16_t w3dRsE[64] = {
  8192,8129,8067,8006,7947,7890,7833,7778,
  7723,7670,7618,7567,7517,7469,7420,7373,
  7327,7282,7237,7194,7151,7108,7067,7026,
  6986,6947,6908,6870,6833,6796,6760,6724,
  6689,6654,6620,6587,6554,6521,6489,6457,
  6426,6396,6365,6336,6306,6277,6249,6220,
  6193,6165,6138,6111,6085,6059,6033,6008,
  5983,5958,5933,5909,5885,5862,5838,5815
};
static const uint16_t w3dRsO[64] = {
  5793,5748,5704,5661,5620,5579,5539,5500,
  5461,5424,5387,5351,5316,5281,5247,5214,
  5181,5149,5118,5087,5056,5026,4997,4968,
  4940,4912,4885,4858,4831,4805,4780,4754,
  4730,4705,4681,4657,4634,4611,4588,4566,
  4544,4522,4501,4480,4459,4439,4418,4398,
  4379,4359,4340,4321,4303,4284,4266,4248,
  4230,4213,4196,4178,4162,4145,4128,4112
};

// 2^24/sqrt(x) for 64 <= x < 2^31, table seed plus one Newton step. Worst
// relative error 0.2% (integer quantisation at the band end, x ~ 2^30).
// Callers must guarantee x < rangeSqQ10 <= W3D_PIX_RANGE_Q5^2, which bounds
// every product below; x < 64 is clamped so dist keeps a 0.25 unit floor.
static inline uint32_t w3dRsqrtQ24(uint32_t x) {
  if (x < 64u) x = 64u;
  uint32_t k = (uint32_t)(31 - __builtin_clz(x)) - 6u;
  uint32_t m = x >> k; // [64,128)
  uint32_t half = k >> 1;
  uint32_t y = ((k & 1u) == 0u) ? (uint32_t)w3dRsE[m - 64] : (uint32_t)w3dRsO[m - 64];
  y = (half >= 8u) ? (y >> (half - 8u)) : (y << (8u - half));
  uint32_t t = (uint32_t)(((uint64_t)x * y * y) >> 40);
  return (y * (768u - t)) >> 9;
}

static void freeMeshArrays3D(Mesh3D* m) {
  if (m->vtx) free(m->vtx);
  if (m->uvQ) free(m->uvQ);
  if (m->faces) free(m->faces);
  if (m->vs) free(m->vs);
  memset(m, 0, sizeof(Mesh3D));
}

static int16_t allocMeshSlot3D() {
  for (int16_t i = 0; i < MESH3D_LIMIT; i++) {
    if (!meshes3D[i].inUse) {
      Mesh3D* m = &meshes3D[i];
      memset(m, 0, sizeof(Mesh3D));
      m->inUse = true;
      m->textureIndex = -1;
      m->normalTextureIndex = -1;
      m->color[0] = 255; m->color[1] = 255; m->color[2] = 255;
      return i;
    }
  }
  Serial.println("engine3d: no free mesh slot!");
  return -1;
}

static void normalizeNormals3D(Mesh3D* m, const uint8_t* hasNrm) {
  if (!m->vtx) return;
  if (hasNrm && m->faces && m->vtx) {
    for (uint16_t fi = 0; fi < m->faceCount; fi++) {
      Face3D* f = &m->faces[fi];
      if (hasNrm[f->a] && hasNrm[f->b] && hasNrm[f->c]) continue;
      Vector3D* p0 = &m->vtx[f->a].pos;
      Vector3D* p1 = &m->vtx[f->b].pos;
      Vector3D* p2 = &m->vtx[f->c].pos;
      float e1x = p1->x - p0->x, e1y = p1->y - p0->y, e1z = p1->z - p0->z;
      float e2x = p2->x - p0->x, e2y = p2->y - p0->y, e2z = p2->z - p0->z;
      float nx = e1y*e2z - e1z*e2y;
      float ny = e1z*e2x - e1x*e2z;
      float nz = e1x*e2y - e1y*e2x;
      if (!hasNrm[f->a]) { m->vtx[f->a].nrm.x += nx; m->vtx[f->a].nrm.y += ny; m->vtx[f->a].nrm.z += nz; }
      if (!hasNrm[f->b]) { m->vtx[f->b].nrm.x += nx; m->vtx[f->b].nrm.y += ny; m->vtx[f->b].nrm.z += nz; }
      if (!hasNrm[f->c]) { m->vtx[f->c].nrm.x += nx; m->vtx[f->c].nrm.y += ny; m->vtx[f->c].nrm.z += nz; }
    }
  }
  for (uint16_t vi = 0; vi < m->vertexCount; vi++) {
    Vector3D* n = &m->vtx[vi].nrm;
    float len = sqrtf(n->x*n->x + n->y*n->y + n->z*n->z);
    if (len > 1e-7f) {
      float inv = 1.0f / len;
      n->x *= inv; n->y *= inv; n->z *= inv;
    } else {
      n->x = 0; n->y = 1; n->z = 0;
    }
  }
}

// xfEntityPass3D culls on these bounds, so they must be measured from filled
// vertices: called on a half-built mesh they read the allocator's raw bytes.
static void computeMeshBounds3D(Mesh3D* m) {
  uint16_t vc = m->vertexCount;
  if (vc == 0 || !m->vtx) return;
  float minX = 1e30f, minY = 1e30f, minZ = 1e30f;
  float maxX = -1e30f, maxY = -1e30f, maxZ = -1e30f;
  for (uint16_t vi = 0; vi < vc; vi++) {
    Vector3D* p = &m->vtx[vi].pos;
    if (p->x < minX) minX = p->x;
    if (p->y < minY) minY = p->y;
    if (p->z < minZ) minZ = p->z;
    if (p->x > maxX) maxX = p->x;
    if (p->y > maxY) maxY = p->y;
    if (p->z > maxZ) maxZ = p->z;
  }
  m->boundsCenter.x = (minX + maxX) * 0.5f;
  m->boundsCenter.y = (minY + maxY) * 0.5f;
  m->boundsCenter.z = (minZ + maxZ) * 0.5f;
  float radius = 0;
  for (uint16_t vi = 0; vi < vc; vi++) {
    Vector3D* p = &m->vtx[vi].pos;
    float dx = p->x - m->boundsCenter.x;
    float dy = p->y - m->boundsCenter.y;
    float dz = p->z - m->boundsCenter.z;
    float d2 = dx*dx + dy*dy + dz*dz;
    if (d2 > radius) radius = d2;
  }
  m->boundsRadius = sqrtf(radius);
}

static bool buildMeshScratch3D(Mesh3D* m) {
  uint16_t vc = m->vertexCount;
  if (vc == 0) return false;
  m->vs = (ViewVertex3D*)heap_caps_aligned_alloc(64, viewVertsSpan3D(vc), MALLOC_CAP_SPIRAM);
  if (!m->vs) return false;
  return true;
}


typedef struct {
  int32_t vi, vti, vni;
  int32_t out; // merged vertex index, -1 when the slot is free
} HashEntry3D;

typedef struct {
  Mesh3D* mesh;
  float* rawV; uint32_t rawVCount, rawVCap;
  float* rawT; uint32_t rawTCount, rawTCap;
  float* rawN; uint32_t rawNCount, rawNCap;
  MeshVertex3D* vtx; float* uvs; uint8_t* hasNrm;
  uint32_t mergedCount, mergedCap;
  Face3D* faces; uint32_t faceCount, faceCap;
  HashEntry3D* hash; uint32_t hashCap, hashCount;
  int32_t* cornerBuf; uint32_t cornerCap; // scratch corner list for one face record
  bool hasUV;
  bool overflowWarned;
} ObjLoad3D;

static bool growRaw3D(float** arr, uint32_t* cap, uint32_t neededFloats) {
  if (neededFloats <= *cap) return true;
  uint32_t newCap = (*cap == 0) ? 256 : *cap * 2;
  while (newCap < neededFloats) newCap *= 2;
  float* np = (float*)grow3D(*arr, newCap * sizeof(float));
  if (!np) return false;
  *arr = np;
  *cap = newCap;
  return true;
}

static uint32_t hashKey3D(int32_t vi, int32_t vti, int32_t vni) {
  return ((uint32_t)vi * 73856093u) ^ ((uint32_t)vti * 19349663u) ^ ((uint32_t)vni * 83492791u);
}

static bool ensureHash3D(ObjLoad3D* ctx) {
  if (ctx->hash && ctx->hashCount * 2 < ctx->hashCap) return true;
  uint32_t newCap = ctx->hashCap ? ctx->hashCap * 2 : 1024;
  HashEntry3D* newTable = (HashEntry3D*)grow3D(nullptr, newCap * sizeof(HashEntry3D));
  if (!newTable) return false;
  for (uint32_t i = 0; i < newCap; i++) {
    newTable[i].vi = INT32_MIN;
    newTable[i].out = -1;
  }
  if (ctx->hash) {
    uint32_t mask = newCap - 1;
    for (uint32_t i = 0; i < ctx->hashCap; i++) {
      HashEntry3D* e = &ctx->hash[i];
      if (e->vi != INT32_MIN) {
        uint32_t h = hashKey3D(e->vi, e->vti, e->vni);
        while (newTable[h & mask].vi != INT32_MIN) h++;
        newTable[h & mask] = *e;
      }
    }
    free(ctx->hash);
  }
  ctx->hash = newTable;
  ctx->hashCap = newCap;
  return true;
}

static HashEntry3D* hashSlot3D(ObjLoad3D* ctx, int32_t vi, int32_t vti, int32_t vni) {
  if (!ensureHash3D(ctx)) return nullptr;
  uint32_t mask = ctx->hashCap - 1;
  uint32_t h = hashKey3D(vi, vti, vni);
  while (true) {
    HashEntry3D* e = &ctx->hash[h & mask];
    if (e->vi == INT32_MIN) return e;
    if (e->vi == vi && e->vti == vti && e->vni == vni) return e;
    h++;
  }
}

static int32_t getMergedVertex3D(ObjLoad3D* ctx, int32_t vi, int32_t vti, int32_t vni) {
  if (vi < 0 || vi * 3 + 2 >= (int32_t)ctx->rawVCount) return -1;
  HashEntry3D* slot = hashSlot3D(ctx, vi, vti, vni);
  if (!slot) return -1;
  if (slot->vi != INT32_MIN) return slot->out;
  if (ctx->mergedCount >= MESH3D_MAX_VERTICES) {
    if (!ctx->overflowWarned) {
      ctx->overflowWarned = true;
      Serial.println("engine3d: mesh exceeds MESH3D_MAX_VERTICES, model truncated!");
    }
    return -1;
  }
  if (ctx->mergedCount >= ctx->mergedCap) {
    uint32_t newCap = ctx->mergedCap ? ctx->mergedCap * 2 : 64;
    MeshVertex3D* nvtx = (MeshVertex3D*)grow3D(ctx->vtx, newCap * sizeof(MeshVertex3D));
    float* nuvs = (float*)grow3D(ctx->uvs, newCap * 2 * sizeof(float));
    uint8_t* nnrmF = (uint8_t*)grow3D(ctx->hasNrm, newCap);
    if (!nvtx || !nuvs || !nnrmF) return -1;
    ctx->vtx = nvtx; ctx->uvs = nuvs; ctx->hasNrm = nnrmF;
    ctx->mergedCap = newCap;
  }
  uint32_t idx = ctx->mergedCount;
  slot->vi = vi; slot->vti = vti; slot->vni = vni; slot->out = (int32_t)idx;
  ctx->hashCount++;
  ctx->vtx[idx].pos.x = ctx->rawV[vi*3];
  ctx->vtx[idx].pos.y = ctx->rawV[vi*3+1];
  ctx->vtx[idx].pos.z = ctx->rawV[vi*3+2];
  if (vni >= 0 && vni * 3 + 2 < (int32_t)ctx->rawNCount) {
    ctx->vtx[idx].nrm.x = ctx->rawN[vni*3];
    ctx->vtx[idx].nrm.y = ctx->rawN[vni*3+1];
    ctx->vtx[idx].nrm.z = ctx->rawN[vni*3+2];
    ctx->hasNrm[idx] = 1;
  } else {
    ctx->vtx[idx].nrm.x = 0; ctx->vtx[idx].nrm.y = 0; ctx->vtx[idx].nrm.z = 0;
    ctx->hasNrm[idx] = 0;
  }
  if (vti >= 0 && vti * 2 + 1 < (int32_t)ctx->rawTCount) {
    // OBJ v origin is bottom left, texture rows start at the top
    ctx->uvs[idx*2] = ctx->rawT[vti*2];
    ctx->uvs[idx*2+1] = 1.0f - ctx->rawT[vti*2+1];
    ctx->hasUV = true;
  } else {
    ctx->uvs[idx*2] = 0; ctx->uvs[idx*2+1] = 0;
  }
  ctx->mergedCount++;
  return (int32_t)idx;
}

static void addFace3D(ObjLoad3D* ctx, uint16_t a, uint16_t b, uint16_t c) {
  if (ctx->faceCount >= MESH3D_MAX_FACES) {
    if (!ctx->overflowWarned) {
      ctx->overflowWarned = true;
      Serial.println("engine3d: mesh exceeds MESH3D_MAX_FACES, model truncated!");
    }
    return;
  }
  if (ctx->faceCount >= ctx->faceCap) {
    uint32_t newCap = ctx->faceCap ? ctx->faceCap * 2 : 64;
    Face3D* nf = (Face3D*)grow3D(ctx->faces, newCap * sizeof(Face3D));
    if (!nf) return;
    ctx->faces = nf;
    ctx->faceCap = newCap;
  }
  ctx->faces[ctx->faceCount].a = a;
  ctx->faces[ctx->faceCount].b = b;
  ctx->faces[ctx->faceCount].c = c;
  ctx->faceCount++;
}

static char* nextObjToken3D() {
  return strtok(NULL, " \t\r\n");
}

static bool readObjFloat3D(char** tok, float* out) {
  if (!*tok) return false;
  *out = strtof(*tok, nullptr);
  *tok = nextObjToken3D();
  return true;
}

static void parseObj3D(ObjLoad3D* ctx, char* buf, char* mtllibName) {
  char* token = strtok(buf, " \t\r\n");
  while (token) {
    if (token[0] == 'v') {
      if (token[1] == 0) {
        token = nextObjToken3D();
        float x, y, z;
        bool ok = readObjFloat3D(&token, &x);
        ok = readObjFloat3D(&token, &y) && ok;
        ok = readObjFloat3D(&token, &z) && ok;
        if (ok && growRaw3D(&ctx->rawV, &ctx->rawVCap, ctx->rawVCount + 3)) {
          ctx->rawV[ctx->rawVCount++] = x;
          ctx->rawV[ctx->rawVCount++] = y;
          ctx->rawV[ctx->rawVCount++] = z;
        }
      } else if (token[1] == 't') {
        token = nextObjToken3D();
        float u, v;
        bool ok = readObjFloat3D(&token, &u);
        ok = readObjFloat3D(&token, &v) && ok;
        if (ok && growRaw3D(&ctx->rawT, &ctx->rawTCap, ctx->rawTCount + 2)) {
          ctx->rawT[ctx->rawTCount++] = u;
          ctx->rawT[ctx->rawTCount++] = v;
        }
      } else if (token[1] == 'n') {
        token = nextObjToken3D();
        float x, y, z;
        bool ok = readObjFloat3D(&token, &x);
        ok = readObjFloat3D(&token, &y) && ok;
        ok = readObjFloat3D(&token, &z) && ok;
        if (ok && growRaw3D(&ctx->rawN, &ctx->rawNCap, ctx->rawNCount + 3)) {
          ctx->rawN[ctx->rawNCount++] = x;
          ctx->rawN[ctx->rawNCount++] = y;
          ctx->rawN[ctx->rawNCount++] = z;
        }
      } else {
        token = nextObjToken3D(); // vc, vp and other unsupported records
      }
    } else if (token[0] == 'f' && token[1] == 0) {
      token = nextObjToken3D();
      int32_t* corners = ctx->cornerBuf;
      uint32_t cornerCap = ctx->cornerCap;
      uint32_t cornerCount = 0;
      while (token &&
             (isdigit((unsigned char)token[0]) || token[0] == '-' || token[0] == '+')) {
        int32_t vi = -1, vti = -1, vni = -1;
        bool hasVti = false, hasVni = false;
        char* p = token;
        vi = (int32_t)strtol(p, &p, 10);
        if (*p == '/') {
          p++;
          if (*p != '/' && *p != 0) {
            vti = (int32_t)strtol(p, &p, 10);
            hasVti = true;
          }
          if (*p == '/') {
            p++;
            if (*p != 0) {
              vni = (int32_t)strtol(p, &p, 10);
              hasVni = true;
            }
          }
        }
        if (vi < 0) {
          vi += (int32_t)ctx->rawVCount / 3;
        } else if (vi > 0) {
          vi--;  // OBJ face indices are 1-based
        }
        if (hasVti) {
          if (vti < 0) vti += (int32_t)ctx->rawTCount / 2;
          else if (vti > 0) vti--;
        } else vti = -1;
        if (hasVni) {
          if (vni < 0) vni += (int32_t)ctx->rawNCount / 3;
          else if (vni > 0) vni--;
        } else vni = -1;
        if (vti < 0) vti = -1;
        if (vni < 0) vni = -1;
        int32_t merged = getMergedVertex3D(ctx, vi, vti, vni);
        if (merged >= 0) {
          if (cornerCount >= cornerCap) {
            uint32_t newCap = cornerCap ? cornerCap * 2 : 32;
            int32_t* nc = (int32_t*)grow3D(ctx->cornerBuf, newCap * sizeof(int32_t));
            if (!nc) break;  // out of memory: fan-triangulate the corners kept so far
            ctx->cornerBuf = corners = nc;
            ctx->cornerCap = cornerCap = newCap;
          }
          corners[cornerCount++] = merged;
        }
        token = nextObjToken3D();
      }
      for (uint32_t i = 1; i + 1 < cornerCount; i++) {
        addFace3D(ctx, corners[0], corners[i], corners[i+1]);
      }
      // token already points at the next record
    } else if (strcmp(token, "mtllib") == 0) {
      token = nextObjToken3D();
      if (token && mtllibName[0] == 0) {
        strncpy(mtllibName, token, 255);
        mtllibName[255] = 0;
      }
      token = token ? nextObjToken3D() : NULL;
    } else {
      token = nextObjToken3D(); // o, g, s, usemtl, Ka/Kd/... and unknown records
    }
  }
}

static String parentDir3D(const String& path) {
  int16_t slash = path.lastIndexOf('/');
  if (slash < 0) return String("");
  return path.substring(0, slash + 1);
}

static void tryMtlTexture3D(const String& objPath, const char* mtlName, Mesh3D* m) {
  String dir = parentDir3D(objPath);
  String mtlPath = dir + String(mtlName);
  File mtl = SD_MMC.open(mtlPath);
  if (!mtl) {
    Serial.println("engine3d: failed to open material file " + mtlPath);
    return;
  }
  char line[512];
  uint16_t len = 0;
  char texFile[256] = "";
  bool found = false;
  while (mtl.available()) {
    char c = mtl.read();
    if (c == '\n' || c == '\r') {
      line[len] = 0;
      if (strncmp(line, "map_Kd", 6) == 0) {
        char* p = line + 6;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != 0) {
          strncpy(texFile, p, 255);
          texFile[255] = 0;
          char* end = texFile + strlen(texFile) - 1;
          while (end > texFile && (*end == ' ' || *end == '\t')) *end-- = 0;
          if (texFile[0] == '"' && end > texFile) {
            memmove(texFile, texFile + 1, strlen(texFile));
            end = texFile + strlen(texFile) - 1;
            if (*end == '"') *end = 0;
          }
          found = true;
          break;
        }
      }
      len = 0;
    } else if (len < 511) {
      line[len++] = c;
    }
  }
  mtl.close();
  if (!found || texFile[0] == 0) return;
  String texPath = parentDir3D(mtlPath) + String(texFile);
  int16_t texHandle = loadTexture3D(texPath);
  if (texHandle >= 0) {
    m->textureIndex = (int16_t)(texHandle - TEXTURE3D_HANDLE_BASE);
    Serial.println("engine3d: auto-textured " + objPath + " with " + texPath);
  }
}

int16_t loadMesh3D(String path) {
  if (!ensureWorld3D()) return -1;
  char* buf = readFileToNewPSBuffer(path.c_str());
  if (!buf) {
    Serial.println("engine3d: failed to read model file " + path);
    return -1;
  }
  int16_t slot = allocMeshSlot3D();
  if (slot < 0) {
    free(buf);
    return -1;
  }
  Mesh3D* m = &meshes3D[slot];
  ObjLoad3D ctx;
  memset(&ctx, 0, sizeof(ObjLoad3D));
  ctx.mesh = m;
  char mtllib[256] = "";
  parseObj3D(&ctx, buf, mtllib);
  free(buf);
  free(ctx.rawV);
  free(ctx.rawT);
  free(ctx.rawN);
  free(ctx.hash);
  free(ctx.cornerBuf);

  bool needSmoothedNormals = false;
  for (uint32_t i = 0; i < ctx.mergedCount; i++) {
    if (!ctx.hasNrm[i]) { needSmoothedNormals = true; break; }
  }

  m->vertexCount = (uint16_t)ctx.mergedCount;
  m->faceCount = (uint16_t)ctx.faceCount;
  m->vtx = ctx.vtx;
  m->faces = ctx.faces;
  if (ctx.hasUV && ctx.uvs) {
    m->uvQ = (int32_t*)heap_caps_malloc(sizeof(int32_t) * 2 * m->vertexCount, MALLOC_CAP_SPIRAM);
    if (m->uvQ) {
      for (uint16_t i = 0; i < m->vertexCount; i++) {
        float u = ctx.uvs[i*2], v = ctx.uvs[i*2+1];
        // Keep Q16 texture coords and their interpolation deltas well inside int32 range
        if (u > 16.0f) u = 16.0f; else if (u < -16.0f) u = -16.0f;
        if (v > 16.0f) v = 16.0f; else if (v < -16.0f) v = -16.0f;
        m->uvQ[i*2] = (int32_t)(u * 65536.0f);
        m->uvQ[i*2+1] = (int32_t)(v * 65536.0f);
      }
    }
  }
  free(ctx.uvs);
  m->facesDirty = true;  // split setup flushes faces/uvQ for the helper's face pass
  if (!m->vtx || !m->faces || m->vertexCount == 0 || m->faceCount == 0) {
    Serial.println("engine3d: no usable faces in model " + path);
    free(ctx.hasNrm);
    freeMeshArrays3D(m);
    return -1;
  }
  normalizeNormals3D(m, needSmoothedNormals ? ctx.hasNrm : nullptr);
  free(ctx.hasNrm);
  computeMeshBounds3D(m);
  if (!buildMeshScratch3D(m)) {
    Serial.println("engine3d: failed to allocate scratch buffers for model " + path);
    freeMeshArrays3D(m);
    return -1;
  }
  if (mtllib[0] != 0) {
    tryMtlTexture3D(path, mtllib, m);
  }
  Serial.print("engine3d: loaded model ");
  Serial.print(path);
  Serial.print(" (");
  Serial.print(m->vertexCount);
  Serial.print(" verts, ");
  Serial.print(m->faceCount);
  Serial.println(" faces)");
  return (int16_t)(MESH3D_HANDLE_BASE + slot);
}


// Texture pixel allocator: internal RAM preferred (random-access sampling must
// not touch the PSRAM bus the mesh streams/blit saturate), PSRAM fallback —
// matches the old setPsram(false) behaviour. gfx2d parses the BMP into this.
static void* allocTexturePixels(size_t bytes) {
  void* p = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL);
  // The PSRAM fallback feeds the tex cache legs: line-exact (see allocLeg64).
  if (!p) p = allocLeg64(bytes, MALLOC_CAP_SPIRAM);
  return p;
}

// Defined with the split-xf cache helpers; the texture load leg needs it here.
static inline bool xfCacheFlush3D(void* addr, size_t len, const char* what);

int16_t loadTexture3D(String path) {
  if (!ensureWorld3D()) return -1;
  for (int16_t i = 0; i < TEXTURE3D_LIMIT; i++) {
    if (textures3D[i].inUse) continue;
    // gfx2d parses the BMP into an internal-RAM-preferred buffer (no
    // fork sprite); mask 0x0000 matches the fork loadBmpAnim TFT_BLACK default.
    uint16_t* pixels = nullptr;
    int16_t w = 0, h = 0;
    if (!gfx2d::gfxLoadBmpPixels(path.c_str(), 0, 0x0000, allocTexturePixels,
                                 &pixels, &w, &h) || w < 1 || h < 1) {
      Serial.println("engine3d: failed to load texture " + path);
      return -1;
    }
    textures3D[i].pixels = pixels;
    textures3D[i].w = w;
    textures3D[i].h = h;
    textures3D[i].mask = (w == h && (w & (w - 1)) == 0) ? (w - 1) : -1;
    textures3D[i].inUse = true;
#if ENGINE3D_TEXCACHE
    texCacheFlush3D();
#endif
#if defined(ESP32) || defined(ESP_PLATFORM)
    // The replay-split helper refetches PSRAM texture ranges through the
    // shared texcache; write the parsed pixels back before it can read them.
    if (!esp_ptr_internal(pixels))
      xfCacheFlush3D(pixels, (size_t)w * h * sizeof(uint16_t), "tex C2M");
#endif
    Serial.print("engine3d: loaded texture ");
    Serial.println(path);
    return (int16_t)(TEXTURE3D_HANDLE_BASE + i);
  }
  Serial.println("engine3d: no free texture slot!");
  return -1;
}

bool freeTexture3D(int16_t handle) {
  if (handle < TEXTURE3D_HANDLE_BASE || handle >= TEXTURE3D_HANDLE_BASE + TEXTURE3D_LIMIT)
    return false;
  int16_t idx = handle - TEXTURE3D_HANDLE_BASE;
  if (!textures3D[idx].inUse) return false;
  if (textures3D[idx].pixels) heap_caps_free((void*)textures3D[idx].pixels);
  memset(&textures3D[idx], 0, sizeof(Texture3D));
  for (int16_t mi = 0; mi < MESH3D_LIMIT; mi++) {
    if (meshes3D[mi].inUse && meshes3D[mi].textureIndex == idx) {
      meshes3D[mi].textureIndex = -1;
    }
    if (meshes3D[mi].inUse && meshes3D[mi].normalTextureIndex == idx) {
      meshes3D[mi].normalTextureIndex = -1;
    }
  }
  for (int16_t ei = 0; ei < ENTITY3D_LIMIT; ei++) {
    if (entities3D[ei].inUse && entities3D[ei].textureIndex == idx) {
      entities3D[ei].textureIndex = -1;
    }
  }
  for (int16_t pi = 0; pi < PLANE3D_LIMIT; pi++) {
    if (planes3D[pi].inUse && planes3D[pi].normalTextureIndex == idx) {
      planes3D[pi].normalTextureIndex = -1;
    }
  }
  return true;
}



bool freeMesh3D(int16_t handle) {
  Mesh3D* m = meshFromHandle3D(handle);
  if (!m) return false;
  int16_t idx = handle - MESH3D_HANDLE_BASE;
  freeMeshArrays3D(m);
  for (int16_t ei = 0; ei < ENTITY3D_LIMIT; ei++) {
    if (entities3D[ei].inUse && entities3D[ei].meshIndex == idx) {
      entities3D[ei].meshIndex = -1;
    }
  }
  return true;
}

bool getMeshStats3D(int16_t handle, uint16_t* vertexCount, uint16_t* faceCount) {
  Mesh3D* m = meshFromHandle3D(handle);
  if (!m) return false;
  if (vertexCount) *vertexCount = m->vertexCount;
  if (faceCount) *faceCount = m->faceCount;
  return true;
}

void setMeshColor3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b) {
  Mesh3D* m = meshFromHandle3D(handle);
  if (!m) return;
  m->color[0] = r;
  m->color[1] = g;
  m->color[2] = b;
}

void setMeshEmissive3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b) {
  Mesh3D* m = meshFromHandle3D(handle);
  if (!m) return;
  m->emissive[0] = r;
  m->emissive[1] = g;
  m->emissive[2] = b;
}

void setMeshTexture3D(int16_t meshHandle, int16_t textureHandle) {
  Mesh3D* m = meshFromHandle3D(meshHandle);
  if (!m) return;
  if (textureHandle == -1) {
    m->textureIndex = -1;
    return;
  }
  if (textureHandle < TEXTURE3D_HANDLE_BASE || textureHandle >= TEXTURE3D_HANDLE_BASE + TEXTURE3D_LIMIT) return;
  int16_t idx = textureHandle - TEXTURE3D_HANDLE_BASE;
  if (!textures3D[idx].inUse) return;
  m->textureIndex = idx;
}

void setMeshFlipped3D(int16_t handle, bool flipped) {
  Mesh3D* m = meshFromHandle3D(handle);
  if (!m) return;
  m->flipped = flipped ? 1 : 0;
}

void setMeshNormalTexture3D(int16_t meshHandle, int16_t textureHandle) {
  Mesh3D* m = meshFromHandle3D(meshHandle);
  if (!m) return;
  if (textureHandle == -1) {
    m->normalTextureIndex = -1;
    return;
  }
  if (textureHandle < TEXTURE3D_HANDLE_BASE || textureHandle >= TEXTURE3D_HANDLE_BASE + TEXTURE3D_LIMIT) return;
  int16_t idx = textureHandle - TEXTURE3D_HANDLE_BASE;
  if (!textures3D[idx].inUse) return;
  /* The rasterizer walks the diffuse and normal maps with one shared index,
   * so the normal map must have the diffuse map's exact dimensions. */
  int16_t dti = m->textureIndex;
  if (dti >= 0 && dti < TEXTURE3D_LIMIT && textures3D[dti].inUse &&
      (textures3D[dti].w != textures3D[idx].w || textures3D[dti].h != textures3D[idx].h)) {
    Serial.println("engine3d: normal map must match the diffuse texture size!");
    return;
  }
  m->normalTextureIndex = idx;
}

void setPlaneNormalTexture3D(int16_t planeHandle, int16_t textureHandle) {
  Entity3D* e = entityFromHandle3D(planeHandle);
  if (!e || e->kind != ENTITY3D_KIND_PLANE || e->compIndex < 0) return;
  Plane3D* pl = &planes3D[e->compIndex];
  if (textureHandle == -1) {
    pl->normalTextureIndex = -1;
    return;
  }
  if (textureHandle < TEXTURE3D_HANDLE_BASE || textureHandle >= TEXTURE3D_HANDLE_BASE + TEXTURE3D_LIMIT) return;
  int16_t idx = textureHandle - TEXTURE3D_HANDLE_BASE;
  if (!textures3D[idx].inUse) return;
  int16_t dti = pl->textureIndex;
  if (dti >= 0 && dti < TEXTURE3D_LIMIT && textures3D[dti].inUse &&
      (textures3D[dti].w != textures3D[idx].w || textures3D[dti].h != textures3D[idx].h)) {
    Serial.println("engine3d: normal map must match the diffuse texture size!");
    return;
  }
  pl->normalTextureIndex = idx;
}

static bool setupPrimitiveMesh3D(Mesh3D* m, uint16_t vc, uint16_t fc) {
  m->vtx = (MeshVertex3D*)heap_caps_aligned_alloc(64, meshVtxSpan3D(vc), MALLOC_CAP_SPIRAM);
  m->uvQ = (int32_t*)heap_caps_malloc(sizeof(int32_t) * 2 * vc, MALLOC_CAP_SPIRAM);
  m->faces = (Face3D*)heap_caps_malloc(sizeof(Face3D) * fc, MALLOC_CAP_SPIRAM);
  if (!m->vtx || !m->uvQ || !m->faces) {
    freeMeshArrays3D(m);
    return false;
  }
  m->vertexCount = vc;
  m->faceCount = fc;
  m->facesDirty = true;  // split setup flushes faces/uvQ for the helper's face pass
  if (!buildMeshScratch3D(m)) {
    freeMeshArrays3D(m);
    return false;
  }
  return true;
}

// Quads wound so the cross product points outwards (OBJ front facing).
int16_t createMesh3DCube() {
  if (!ensureWorld3D()) return -1;
  int16_t slot = allocMeshSlot3D();
  if (slot < 0) return -1;
  Mesh3D* m = &meshes3D[slot];
  const uint16_t vc = 24, fc = 12;
  if (!setupPrimitiveMesh3D(m, vc, fc)) return -1;
  static const float quadPos[6][4][3] = {
    {{25,25,-25},{25,-25,-25},{-25,-25,-25},{-25,25,-25}},
    {{-25,-25,25},{25,-25,25},{25,25,25},{-25,25,25}},
    {{25,-25,-25},{25,25,-25},{25,25,25},{25,-25,25}},
    {{-25,25,-25},{-25,-25,-25},{-25,-25,25},{-25,25,25}},
    {{-25,25,25},{25,25,25},{25,25,-25},{-25,25,-25}},
    {{25,-25,25},{-25,-25,25},{-25,-25,-25},{25,-25,-25}}
  };
  static const float quadNrm[6][3] = {
    {0,0,-1},{0,0,1},{1,0,0},{-1,0,0},{0,1,0},{0,-1,0}
  };
  static const float quadUV[4][2] = {{0,0},{1,0},{1,1},{0,1}};
  for (int fi = 0; fi < 6; fi++) {
    uint16_t base = fi * 4;
    for (int qi = 0; qi < 4; qi++) {
      m->vtx[base+qi].pos.x = quadPos[fi][qi][0];
      m->vtx[base+qi].pos.y = quadPos[fi][qi][1];
      m->vtx[base+qi].pos.z = quadPos[fi][qi][2];
      m->vtx[base+qi].nrm.x = quadNrm[fi][0];
      m->vtx[base+qi].nrm.y = quadNrm[fi][1];
      m->vtx[base+qi].nrm.z = quadNrm[fi][2];
      m->uvQ[(base+qi)*2] = (int32_t)(quadUV[qi][0] * 65536.0f);
      m->uvQ[(base+qi)*2+1] = (int32_t)(quadUV[qi][1] * 65536.0f);
    }
    m->faces[fi*2] = {base, (uint16_t)(base+1), (uint16_t)(base+2)};
    m->faces[fi*2+1] = {base, (uint16_t)(base+2), (uint16_t)(base+3)};
  }
  computeMeshBounds3D(m);
  return (int16_t)(MESH3D_HANDLE_BASE + slot);
}

int16_t createMesh3DSphere(float radius, uint8_t segments) {
  if (!ensureWorld3D()) return -1;
  if (radius <= 0.0f) radius = 1.0f;
  if (segments < 4) segments = 4;
  if (segments > 30) segments = 30;
  uint16_t S = segments, L = segments;
  uint16_t vc = (S + 1) * (L + 1);
  uint16_t fc = 2 * S * L;
  if (vc > MESH3D_MAX_VERTICES || fc > MESH3D_MAX_FACES) return -1;
  int16_t slot = allocMeshSlot3D();
  if (slot < 0) return -1;
  Mesh3D* m = &meshes3D[slot];
  if (!setupPrimitiveMesh3D(m, vc, fc)) return -1;
  for (uint16_t i = 0; i <= L; i++) {
    float phi = (float)i * (M_PI / (float)L);
    float sinPhi = sinf(phi), cosPhi = cosf(phi);
    for (uint16_t j = 0; j <= S; j++) {
      float theta = (float)j * (2.0f * M_PI / (float)S);
      uint16_t idx = i * (S + 1) + j;
      m->vtx[idx].pos.x = radius * sinPhi * cosf(theta);
      m->vtx[idx].pos.y = radius * cosPhi;
      m->vtx[idx].pos.z = radius * sinPhi * sinf(theta);
      if (sinPhi > 1e-6f) {
        m->vtx[idx].nrm.x = sinPhi * cosf(theta);
        m->vtx[idx].nrm.y = cosPhi;
        m->vtx[idx].nrm.z = sinPhi * sinf(theta);
      } else {
        m->vtx[idx].nrm.x = 0;
        m->vtx[idx].nrm.y = cosPhi >= 0 ? 1 : -1;
        m->vtx[idx].nrm.z = 0;
      }
      m->uvQ[idx*2] = (int32_t)((float)j / (float)S * 65536.0f);
      m->uvQ[idx*2+1] = (int32_t)((float)i / (float)L * 65536.0f);
    }
  }
  uint16_t faceIdx = 0;
  for (uint16_t i = 0; i < L; i++) {
    for (uint16_t j = 0; j < S; j++) {
      uint16_t p0 = i * (S + 1) + j;
      uint16_t p1 = i * (S + 1) + j + 1;
      uint16_t p2 = (i + 1) * (S + 1) + j + 1;
      uint16_t p3 = (i + 1) * (S + 1) + j;
      m->faces[faceIdx++] = {p0, p1, p2};
      m->faces[faceIdx++] = {p0, p2, p3};
    }
  }
  computeMeshBounds3D(m);
  return (int16_t)(MESH3D_HANDLE_BASE + slot);
}

int16_t createMesh3DPlane(float width, float height) {
  if (!ensureWorld3D()) return -1;
  if (width <= 0.0f) width = 1.0f;
  if (height <= 0.0f) height = 1.0f;
  int16_t slot = allocMeshSlot3D();
  if (slot < 0) return -1;
  Mesh3D* m = &meshes3D[slot];
  if (!setupPrimitiveMesh3D(m, 4, 2)) return -1;
  float hw = width * 0.5f, hh = height * 0.5f;
  static const float cornerUV[4][2] = {{0,0},{1,0},{1,1},{0,1}};
  m->vtx[0].pos = {-hw, 0, hh};
  m->vtx[1].pos = {hw, 0, hh};
  m->vtx[2].pos = {hw, 0, -hh};
  m->vtx[3].pos = {-hw, 0, -hh};
  for (int i = 0; i < 4; i++) {
    m->vtx[i].nrm = {0, 1, 0};
    m->uvQ[i*2] = (int32_t)(cornerUV[i][0] * 65536.0f);
    m->uvQ[i*2+1] = (int32_t)(cornerUV[i][1] * 65536.0f);
  }
  m->faces[0] = {0, 1, 2};
  m->faces[1] = {0, 2, 3};
  computeMeshBounds3D(m);
  return (int16_t)(MESH3D_HANDLE_BASE + slot);
}



static int16_t allocEntitySlot3D() {
  for (int16_t i = 0; i < ENTITY3D_LIMIT; i++) {
    if (entities3D[i].inUse) continue;
    Entity3D* e = &entities3D[i];
    memset(e, 0, sizeof(Entity3D));
    e->inUse = true;
    e->meshIndex = -1;
    e->parentIndex = -1;
    e->compIndex = -1;
    e->textureIndex = -1;
    e->shading = -1;
    e->emissive[0] = -1; e->emissive[1] = -1; e->emissive[2] = -1;
    e->sx = 1.0f; e->sy = 1.0f; e->sz = 1.0f;
    e->color[0] = 255; e->color[1] = 255; e->color[2] = 255;
    return i;
  }
  return -1;
}

int16_t createEntity3D(int16_t meshHandle) {
  if (!ensureWorld3D()) return -1;
  if (!meshFromHandle3D(meshHandle)) {
    Serial.println("engine3d: CreateEntity got an invalid mesh handle!");
    return -1;
  }
  int16_t i = allocEntitySlot3D();
  if (i < 0) {
    Serial.println("engine3d: no free entity slot!");
    return -1;
  }
  entities3D[i].kind = ENTITY3D_KIND_MESH;
  entities3D[i].meshIndex = (int16_t)(meshHandle - MESH3D_HANDLE_BASE);
  return i;
}

int16_t createPivot3D() {
  if (!ensureWorld3D()) return -1;
  int16_t i = allocEntitySlot3D();
  if (i < 0) {
    Serial.println("engine3d: no free entity slot!");
    return -1;
  }
  entities3D[i].kind = ENTITY3D_KIND_PIVOT;
  return i;
}

static void freeEntityComponent3D(Entity3D* e) {
  if (e->compIndex < 0) return;
  if (e->kind == ENTITY3D_KIND_LIGHT) {
    memset(&lights3D[e->compIndex], 0, sizeof(Light3D));
  } else if (e->kind == ENTITY3D_KIND_CAMERA) {
    if (implicitCamera3D && e->compIndex == 0) implicitCamera3D = false;
    memset(&cameras3D[e->compIndex], 0, sizeof(Camera3D));
  } else if (e->kind == ENTITY3D_KIND_PLANE) {
    memset(&planes3D[e->compIndex], 0, sizeof(Plane3D));
  }
}

bool freeEntity3D(int16_t handle) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return false;
  freeEntityComponent3D(e);
  memset(e, 0, sizeof(Entity3D));
  for (int16_t i = 0; i < ENTITY3D_LIMIT; i++) {
    if (entities3D[i].inUse && entities3D[i].parentIndex == handle) {
      entities3D[i].parentIndex = -1;
    }
  }
  return true;
}

void moveEntity3D(int16_t handle, float mx, float my, float mz) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  Mat3 own;
  mat3FromEuler3D(e->pitch, e->yaw, e->roll, &own);
  e->x += own.m[0]*mx + own.m[1]*my + own.m[2]*mz;
  e->y += own.m[3]*mx + own.m[4]*my + own.m[5]*mz;
  e->z += own.m[6]*mx + own.m[7]*my + own.m[8]*mz;
}

void positionEntity3D(int16_t handle, float x, float y, float z) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  e->x = x;
  e->y = y;
  e->z = z;
}

void rotateEntity3D(int16_t handle, float pitch, float yaw, float roll) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  e->pitch = pitch;
  e->yaw = yaw;
  e->roll = roll;
}

void turnEntity3D(int16_t handle, float pitch, float yaw, float roll) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  e->pitch += pitch;
  e->yaw += yaw;
  e->roll += roll;
}

void scaleEntity3D(int16_t handle, float sx, float sy, float sz) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  e->sx = sx;
  e->sy = sy;
  e->sz = sz;
}

void entityColor3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  e->color[0] = r;
  e->color[1] = g;
  e->color[2] = b;
}

void entityEmissive3D(int16_t handle, int16_t r, int16_t g, int16_t b) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  e->emissive[0] = r;
  e->emissive[1] = g;
  e->emissive[2] = b;
}

void setEntityTexture3D(int16_t handle, int16_t textureHandle) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  if (textureHandle == -1) {
    e->textureIndex = -1;
    return;
  }
  if (textureHandle < TEXTURE3D_HANDLE_BASE || textureHandle >= TEXTURE3D_HANDLE_BASE + TEXTURE3D_LIMIT) return;
  int16_t idx = textureHandle - TEXTURE3D_HANDLE_BASE;
  if (!textures3D[idx].inUse) return;
  e->textureIndex = idx;
}

void hideEntity3D(int16_t handle, bool hidden) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  e->hidden = hidden ? 1 : 0;
}

bool linkEntity3D(int16_t childHandle, int16_t parentHandle) {
  Entity3D* child = entityFromHandle3D(childHandle);
  Entity3D* parent = entityFromHandle3D(parentHandle);
  if (!child || !parent) return false;
  if (childHandle == parentHandle) return false;
  child->parentIndex = parentHandle;
  return true;
}

void entityOrder3D(int16_t handle, int8_t order) {
  if (handle < 0 || handle >= ENTITY3D_LIMIT || !entities3D[handle].inUse) return;
  entities3D[handle].order = order;
}



// Cameras are entities with a camera component; position and rotation are
// entity transforms, zoom and clipping range are component settings.
int16_t createCamera3D() {
  if (!ensureWorld3D()) return -1;
  if (implicitCamera3D) freeEntity3D(ENTITY3D_HANDLE_BASE);
  int16_t ci = -1;
  for (int16_t i = 0; i < CAMERA3D_LIMIT; i++) {
    if (!cameras3D[i].inUse) { ci = i; break; }
  }
  int16_t ei = allocEntitySlot3D();
  if (ei < 0 || ci < 0) {
    if (ei >= 0) memset(&entities3D[ei], 0, sizeof(Entity3D));
    Serial.println("engine3d: no free camera slot!");
    return -1;
  }
  entities3D[ei].kind = ENTITY3D_KIND_CAMERA;
  entities3D[ei].compIndex = ci;
  entities3D[ei].z = -100;
  cameras3D[ci].inUse = true;
  cameras3D[ci].zoom = 1.0f;
  cameras3D[ci].nearPlane = 1.0f;
  cameras3D[ci].farPlane = 5000.0f;
  return ei;
}

static Entity3D* cameraEntityFromHandle3D(int16_t handle) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e || e->kind != ENTITY3D_KIND_CAMERA || e->compIndex < 0) return nullptr;
  return e;
}

bool freeCamera3D(int16_t handle) {
  if (!cameraEntityFromHandle3D(handle)) return false;
  return freeEntity3D(handle);
}

void positionCamera3D(int16_t handle, float x, float y, float z) {
  Entity3D* e = cameraEntityFromHandle3D(handle);
  if (!e) return;
  e->x = x;
  e->y = y;
  e->z = z;
}

void rotateCamera3D(int16_t handle, float pitch, float yaw, float roll) {
  Entity3D* e = cameraEntityFromHandle3D(handle);
  if (!e) return;
  e->pitch = pitch;
  e->yaw = yaw;
  e->roll = roll;
}

void turnCamera3D(int16_t handle, float pitch, float yaw, float roll) {
  Entity3D* e = cameraEntityFromHandle3D(handle);
  if (!e) return;
  e->pitch += pitch;
  e->yaw += yaw;
  e->roll += roll;
}

void cameraZoom3D(int16_t handle, float zoom) {
  Entity3D* e = cameraEntityFromHandle3D(handle);
  if (!e) return;
  if (zoom < 0.01f) zoom = 0.01f;
  cameras3D[e->compIndex].zoom = zoom;
}

void cameraRange3D(int16_t handle, float nearPlane, float farPlane) {
  Entity3D* e = cameraEntityFromHandle3D(handle);
  if (!e) return;
  if (nearPlane < 0.01f) nearPlane = 0.01f;
  if (farPlane <= nearPlane + 0.01f) farPlane = nearPlane + 100.0f;
  cameras3D[e->compIndex].nearPlane = nearPlane;
  cameras3D[e->compIndex].farPlane = farPlane;
}



void ambientLight3D(uint8_t r, uint8_t g, uint8_t b) {
  ambient3D[0] = (float)r / 255.0f;
  ambient3D[1] = (float)g / 255.0f;
  ambient3D[2] = (float)b / 255.0f;
}

void setShadingMode3D(int mode) {
  if (mode < SHADING3D_VERTEX || mode > SHADING3D_PERPIXEL_FP) return;
  shadingMode3D = (int8_t)mode;
}

int getShadingMode3D() {
  return (int)shadingMode3D;
}

void setWorld3DNormalFilter3D(bool nearest) {
  world3DNormalNearest3D = nearest;
}

void setEntityShadingMode3D(int16_t handle, int mode) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e) return;
  if (mode == -1) {
    e->shading = -1;
    return;
  }
  if (mode < SHADING3D_VERTEX || mode > SHADING3D_PERPIXEL_FP) return;
  e->shading = (int8_t)mode;
}

static void lightSetCone3D(Light3D* l, float innerDeg, float outerDeg) {
  if (innerDeg < 0.1f) innerDeg = 0.1f;
  if (outerDeg <= innerDeg + 0.1f) outerDeg = innerDeg + 0.1f;
  l->cosInner = cosf(innerDeg * DEG3D_TO_RAD);
  l->cosOuter = cosf(outerDeg * DEG3D_TO_RAD);
  float delta = l->cosInner - l->cosOuter;
  l->cosInvDelta = (delta > 1e-6f) ? (1.0f / delta) : 1000000.0f;
}

// Lights are entities with a light component. The entity's local +z axis is
// the beam direction, so RotateEntity/TurnEntity aim the light and parenting
// moves it with a rig. SetLightDirection aims the entity at a vector.
int16_t createLight3D(uint8_t r, uint8_t g, uint8_t b, float x, float y, float z, float range, uint8_t type) {
  if (!ensureWorld3D()) return -1;
  int16_t ci = -1;
  for (int16_t i = 0; i < LIGHT3D_LIMIT; i++) {
    if (!lights3D[i].inUse) { ci = i; break; }
  }
  int16_t ei = allocEntitySlot3D();
  if (ei < 0 || ci < 0) {
    if (ei >= 0) memset(&entities3D[ei], 0, sizeof(Entity3D));
    Serial.println("engine3d: no free light slot!");
    return -1;
  }
  entities3D[ei].kind = ENTITY3D_KIND_LIGHT;
  entities3D[ei].compIndex = ci;
  entities3D[ei].x = x; entities3D[ei].y = y; entities3D[ei].z = z;
  Light3D* l = &lights3D[ci];
  memset(l, 0, sizeof(Light3D));
  l->inUse = true;
  l->type = type;
  l->r = (float)r / 255.0f;
  l->g = (float)g / 255.0f;
  l->b = (float)b / 255.0f;
  if (range > 0.0f) {
    l->range = range;
    l->invRange = 1.0f / range;
    l->rangeSq = range * range;
  } else {
    l->range = 0;
    l->invRange = 0;
    l->rangeSq = LIGHT3D_MAX_RANGE;
  }
  lightSetCone3D(l, SPOT3D_DEFAULT_INNER_DEG, SPOT3D_DEFAULT_OUTER_DEG);
  return ei;
}

static Entity3D* lightEntityFromHandle3D(int16_t handle) {
  Entity3D* e = entityFromHandle3D(handle);
  if (!e || e->kind != ENTITY3D_KIND_LIGHT || e->compIndex < 0) return nullptr;
  return e;
}

bool freeLight3D(int16_t handle) {
  if (!lightEntityFromHandle3D(handle)) return false;
  return freeEntity3D(handle);
}

void setLightDirection3D(int16_t handle, float dx, float dy, float dz) {
  Entity3D* e = lightEntityFromHandle3D(handle);
  if (!e) return;
  float len = sqrtf(dx*dx + dy*dy + dz*dz);
  if (len < 1e-6f) return;
  float ny = dy / len;
  if (ny > 1.0f) ny = 1.0f;
  if (ny < -1.0f) ny = -1.0f;
  e->pitch = asinf(ny) * RAD3D_TO_DEG;
  e->yaw = atan2f(dx, dz) * RAD3D_TO_DEG;
  e->roll = 0.0f;
}

void setLightCone3D(int16_t handle, float innerAngleDeg, float outerAngleDeg) {
  Entity3D* e = lightEntityFromHandle3D(handle);
  if (!e) return;
  lightSetCone3D(&lights3D[e->compIndex], innerAngleDeg, outerAngleDeg);
}

void setLightColor3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b) {
  Entity3D* e = lightEntityFromHandle3D(handle);
  if (!e) return;
  Light3D* l = &lights3D[e->compIndex];
  l->r = (float)r / 255.0f;
  l->g = (float)g / 255.0f;
  l->b = (float)b / 255.0f;
}

void setLightRange3D(int16_t handle, float range) {
  Entity3D* e = lightEntityFromHandle3D(handle);
  if (!e) return;
  Light3D* l = &lights3D[e->compIndex];
  if (range > 0.0f) {
    l->range = range; l->invRange = 1.0f / range; l->rangeSq = range * range;
  } else {
    l->range = 0; l->invRange = 0; l->rangeSq = LIGHT3D_MAX_RANGE;
  }
}

static int16_t allocBillboardSlot3D() {
  for (int16_t i = 0; i < BILLBOARD3D_LIMIT; i++) {
    if (billboards3D[i].inUse) continue;
    Billboard3D* b = &billboards3D[i];
    memset(b, 0, sizeof(Billboard3D));
    b->inUse = true;
    b->keyColor = -1;
    b->sx = 1.0f; b->sy = 1.0f;
    b->sc = 1.0f;
    return i;
  }
  return -1;
}

int16_t createBillboard3D(int16_t textureHandle, int32_t keyColor, bool lit) {
  if (!ensureWorld3D()) return -1;
  if (textureHandle < TEXTURE3D_HANDLE_BASE || textureHandle >= TEXTURE3D_HANDLE_BASE + TEXTURE3D_LIMIT) {
    Serial.println("engine3d: CreateBillboard got an invalid texture handle!");
    return -1;
  }
  int16_t texIdx = textureHandle - TEXTURE3D_HANDLE_BASE;
  if (!textures3D[texIdx].inUse) {
    Serial.println("engine3d: CreateBillboard got a freed texture handle!");
    return -1;
  }
  int16_t i = allocBillboardSlot3D();
  if (i < 0) {
    Serial.println("engine3d: no free billboard slot!");
    return -1;
  }
  /* The key is compared against 16-bit texels, so a 24-bit color is accepted but
   * reduced to the RGB565 value a texture can actually hold. */
  billboards3D[i].keyColor = keyColor < 0 ? -1 :
      (keyColor > 0xFFFF ? (int32_t)rgbTo5653D((uint32_t)keyColor) : keyColor);
  billboards3D[i].textureIndex = texIdx;
  billboards3D[i].lit = lit ? 1 : 0;
  return (int16_t)(BILLBOARD3D_HANDLE_BASE + i);
}

bool freeBillboard3D(int16_t handle) {
  Billboard3D* bb = billboardFromHandle3D(handle);
  if (!bb) return false;
  memset(bb, 0, sizeof(Billboard3D));
  return true;
}

void positionBillboard3D(int16_t handle, float x, float y, float z) {
  Billboard3D* bb = billboardFromHandle3D(handle);
  if (!bb) return;
  bb->x = x; bb->y = y; bb->z = z;
}

void scaleBillboard3D(int16_t handle, float sx, float sy) {
  Billboard3D* bb = billboardFromHandle3D(handle);
  if (!bb) return;
  bb->sx = sx; bb->sy = sy;
}

/* Spin is rotation about the billboard's own normal, which always faces the
 * camera, so it stays a screen-plane angle. The cosine/sine are kept ready for
 * the draw pass: a particle pool that keeps its spin pays no trig per frame. */
void rotateBillboard3D(int16_t handle, float angleDeg) {
  Billboard3D* bb = billboardFromHandle3D(handle);
  if (!bb) return;
  bb->spin = angleDeg;
  float rad = angleDeg * DEG3D_TO_RAD;
  bb->sc = cosf(rad); bb->ss = sinf(rad);
}

void turnBillboard3D(int16_t handle, float deltaDeg) {
  Billboard3D* bb = billboardFromHandle3D(handle);
  if (!bb) return;
  bb->spin += deltaDeg;
  float rad = bb->spin * DEG3D_TO_RAD;
  bb->sc = cosf(rad); bb->ss = sinf(rad);
}

void setBillboardEmissive3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b) {
  Billboard3D* bb = billboardFromHandle3D(handle);
  if (!bb) return;
  bb->emissive[0] = r; bb->emissive[1] = g; bb->emissive[2] = b;
}

void hideBillboard3D(int16_t handle, bool hidden) {
  Billboard3D* bb = billboardFromHandle3D(handle);
  if (!bb) return;
  bb->hidden = hidden ? 1 : 0;
}

int16_t createPlane3D(int16_t textureHandle, int32_t keyColor, bool lit, int32_t vertexBudget) {
  if (!ensureWorld3D()) return -1;
  int16_t texIdx = -1;
  if (textureHandle >= 0) {
    if (textureHandle < TEXTURE3D_HANDLE_BASE || textureHandle >= TEXTURE3D_HANDLE_BASE + TEXTURE3D_LIMIT) {
      Serial.println("engine3d: CreatePlane got an invalid texture handle!");
      return -1;
    }
    texIdx = (int16_t)(textureHandle - TEXTURE3D_HANDLE_BASE);
    if (!textures3D[texIdx].inUse) {
      Serial.println("engine3d: CreatePlane got a freed texture handle!");
      return -1;
    }
  }
  int16_t pi = -1;
  for (int16_t i = 0; i < PLANE3D_LIMIT; i++) {
    if (!planes3D[i].inUse) { pi = i; break; }
  }
  if (pi < 0) {
    Serial.println("engine3d: no free plane slot!");
    return -1;
  }
  int16_t ei = allocEntitySlot3D();
  if (ei < 0) {
    Serial.println("engine3d: no free entity slot!");
    return -1;
  }
  /* The key is compared against 16-bit texels, so a 24-bit color is accepted but
   * reduced to the RGB565 value a texture can actually hold. */
  Plane3D* pl = &planes3D[pi];
  memset(pl, 0, sizeof(Plane3D));
  pl->inUse = true;
  pl->textureIndex = texIdx;
  pl->keyColor = keyColor < 0 ? -1 :
      (keyColor > 0xFFFF ? (int32_t)rgbTo5653D((uint32_t)keyColor) : keyColor);
  pl->lit = lit ? 1 : 0;
  pl->normalTextureIndex = -1;
  int32_t rings = vertexBudget / PLANE3D_WEDGES - 1;
  if (rings < 1) rings = 1;
  else if (rings > PLANE3D_MAX_RINGS) rings = PLANE3D_MAX_RINGS;
  pl->rings = (int8_t)rings;
  entities3D[ei].kind = ENTITY3D_KIND_PLANE;
  entities3D[ei].compIndex = pi;
  return ei;
}

void resetWorld3D() {
  w3dFrameDeferred3D = false;
  for (int16_t i = 0; i < MESH3D_LIMIT; i++) {
    if (world3DReady) freeMeshArrays3D(&meshes3D[i]);
    else memset(&meshes3D[i], 0, sizeof(Mesh3D));
  }
  if (world3DReady) {
    for (int16_t i = 0; i < TEXTURE3D_LIMIT; i++) {
      if (textures3D[i].pixels) heap_caps_free((void*)textures3D[i].pixels);
    }
  }
  memset(textures3D, 0, sizeof(textures3D));
  memset(entities3D, 0, sizeof(entities3D));
  memset(lights3D, 0, sizeof(lights3D));
  memset(billboards3D, 0, sizeof(billboards3D));
  memset(planes3D, 0, sizeof(planes3D));
  ambient3D[0] = 0.5f; ambient3D[1] = 0.5f; ambient3D[2] = 0.5f;
  drawCount3D = 0;
  shadeCount3D = 0;
  zBufEnabled3D = true;  // spec 4.5: early-Z defaults ON, re-armed per world reset
  world3DNormalNearest3D = false;  // nm sampler bilinear default, re-armed per world reset
  setWorld3DViewport3D(0, 0, 0, 0); // viewport is a per-game setting
  setupDefaultCamera3D();
}


static void entityWorldTransform3D(int16_t handle, float* rot9, float* pos3, uint8_t guard) {
  Entity3D* e = &entities3D[handle];
  Mat3 own;
  mat3FromEuler3D(e->pitch, e->yaw, e->roll, &own);
  memcpy(rot9, own.m, sizeof(own.m));
  pos3[0] = e->x;
  pos3[1] = e->y;
  pos3[2] = e->z;
  if (e->parentIndex >= 0 && e->parentIndex < ENTITY3D_LIMIT &&
      entities3D[e->parentIndex].inUse && guard < 8) {
    float prot[9], ppos[3];
    entityWorldTransform3D(e->parentIndex, prot, ppos, guard + 1);
    Mat3 parent, child, combined;
    memcpy(parent.m, prot, sizeof(parent.m));
    memcpy(child.m, own.m, sizeof(child.m));
    mat3Mul3D(&parent, &child, &combined);
    memcpy(rot9, combined.m, sizeof(combined.m));
    float nx = prot[0]*pos3[0] + prot[1]*pos3[1] + prot[2]*pos3[2] + ppos[0];
    float ny = prot[3]*pos3[0] + prot[4]*pos3[1] + prot[5]*pos3[2] + ppos[1];
    float nz = prot[6]*pos3[0] + prot[7]*pos3[1] + prot[8]*pos3[2] + ppos[2];
    pos3[0] = nx; pos3[1] = ny; pos3[2] = nz;
  }
}

static uint32_t lerpColor3D(uint32_t ca, uint32_t cb, float t) {
  int32_t ra = (ca >> 16) & 0xFF, ga = (ca >> 8) & 0xFF, ba = ca & 0xFF;
  int32_t rb = (cb >> 16) & 0xFF, gb = (cb >> 8) & 0xFF, bb = cb & 0xFF;
  int32_t r = clamp3DI(ra + (int32_t)((float)(rb - ra) * t), 0, 255);
  int32_t g = clamp3DI(ga + (int32_t)((float)(gb - ga) * t), 0, 255);
  int32_t b = clamp3DI(ba + (int32_t)((float)(bb - ba) * t), 0, 255);
  return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

// Sutherland-Hodgman near-plane clip; returns 3 or 4 clipped vertices.
static uint8_t clipTriangleNear3D(float nearPlane,
    const float* pa, const float* pb, const float* pc,
    uint32_t colA, uint32_t colB, uint32_t colC,
    int32_t uvA0, int32_t uvA1, int32_t uvB0, int32_t uvB1, int32_t uvC0, int32_t uvC1,
    float outPos[4][3], uint32_t outCol[4], int32_t outU[4], int32_t outV[4]) {
  float pos[3][3] = {
    {pa[0], pa[1], pa[2]},
    {pb[0], pb[1], pb[2]},
    {pc[0], pc[1], pc[2]}
  };
  uint32_t col[3] = {colA, colB, colC};
  int32_t us[3] = {uvA0, uvB0, uvC0};
  int32_t vs[3] = {uvA1, uvB1, uvC1};
  uint8_t outCount = 0;
  for (int edge = 0; edge < 3 && outCount < 4; edge++) {
    int a = edge;
    int b = (edge == 2) ? 0 : edge + 1;
    bool inA = pos[a][2] >= nearPlane;
    bool inB = pos[b][2] >= nearPlane;
    if (inA && outCount < 4) {
      outPos[outCount][0] = pos[a][0];
      outPos[outCount][1] = pos[a][1];
      outPos[outCount][2] = pos[a][2];
      outCol[outCount] = col[a];
      outU[outCount] = us[a];
      outV[outCount] = vs[a];
      outCount++;
    }
    if (inA != inB && outCount < 4) {
      float denom = pos[b][2] - pos[a][2];
      float t = (denom == 0.0f) ? 0.0f : (nearPlane - pos[a][2]) * fastRecip3D(denom);
      outPos[outCount][0] = pos[a][0] + (pos[b][0] - pos[a][0]) * t;
      outPos[outCount][1] = pos[a][1] + (pos[b][1] - pos[a][1]) * t;
      outPos[outCount][2] = nearPlane;
      outCol[outCount] = lerpColor3D(col[a], col[b], t);
      outU[outCount] = us[a] + (int32_t)((float)(us[b] - us[a]) * t);
      outV[outCount] = vs[a] + (int32_t)((float)(vs[b] - vs[a]) * t);
      outCount++;
    }
  }
  return outCount;
}

// scale carries projScale * (1/viewZ); the divide is hoisted to callers which
// need 1/z for texture coords anyway, and only call this at/beyond near plane.
static void projectClipPoint3D(const float* viewPos, float scale, float cx, float cy,
    int32_t* outX, int32_t* outY) {
  float sxf = viewPos[0] * scale;
  float syf = viewPos[1] * scale;
  if (sxf > 1024.0f) sxf = 1024.0f;
  else if (sxf < -1024.0f) sxf = -1024.0f;
  if (syf > 1024.0f) syf = 1024.0f;
  else if (syf < -1024.0f) syf = -1024.0f;
  *outX = (int32_t)((cx + sxf) * 256.0f);
  *outY = (int32_t)((cy - syf) * 256.0f);
}

void setWorld3DDebug3D(bool enabled) {
  perf3DEnabled = enabled;
  if (!enabled) return;
  resetWorld3DPerf3D();
  perf3DReportBase3D = perf3D;
  perf3DReportMs3D = millis() + 1000;
}

void getWorld3DPerf3D(World3DPerf3D* out) {
  if (out) *out = perf3D;
}

void getWorld3DOverdrawStats3D(World3DOverdrawStats3D* out) {
  if (!out) return;
  memset(out, 0, sizeof(*out));
#if ENGINE3D_OVERDRAW_STATS
  if (!overdrawBuf3D) return;
  const int slot3D = w3dRastSlot3D();
  int32_t n = fbW3D[slot3D] * fbH3D[slot3D];
  for (int32_t i = 0; i < n; i++) {
    uint8_t c = overdrawBuf3D[i];
    if (!c) continue;
    out->uniquePixels++;
    out->shadedWrites += c;
    if (c == 2) out->hist2++;
    else if (c == 3) out->hist3++;
    else if (c >= 4) out->hist4plus++;
  }
  out->overwrittenWrites = out->shadedWrites - out->uniquePixels;
#endif
}

void resetWorld3DPerf3D() {
  memset(&perf3D, 0, sizeof(perf3D));
  perf3DReportBase3D = perf3D;
  perf3DReportMs3D = 0;
  w3dPerfFrameT3D = 0;
}

void addWorld3DSensorUs3D(int32_t us) {
  if (!perf3DEnabled) return;
  perf3D.sensorUs += us;
}

void addWorld3DPartUs3D(int part, int32_t us) {
  if (!perf3DEnabled) return;
  switch (part) {
    case W3D_PART_LUA: perf3D.luaUs += us; break;
    case W3D_PART_BLOW: perf3D.blowUs += us; break;
    case W3D_PART_HUD: perf3D.hudUs += us; break;
    case W3D_PART_SYS: perf3D.sysUs += us; break;
    case W3D_PART_TASK: perf3D.taskUs += us; break;
    default: break;
  }
}

void reportWorld3DFrame3D(int32_t pushUs) {
  if (!perf3DEnabled) return;
  int64_t frameT = esp_timer_get_time();
  if (w3dPerfFrameT3D) perf3D.frameUs += (int32_t)(frameT - w3dPerfFrameT3D);
  w3dPerfFrameT3D = frameT;
  perf3D.frames++;
  perf3D.pushUs += pushUs;
  uint32_t now = millis();
  if (perf3DReportMs3D == 0) { perf3DReportMs3D = now + 1000; return; }
  if (now < perf3DReportMs3D) return;
  World3DPerf3D d = perf3D;
  d.updateUs -= perf3DReportBase3D.updateUs;
  d.drawUs -= perf3DReportBase3D.drawUs;
  d.pushUs -= perf3DReportBase3D.pushUs;
  d.replayUs -= perf3DReportBase3D.replayUs;
  d.rasterUs -= perf3DReportBase3D.rasterUs;
  d.presentUs -= perf3DReportBase3D.presentUs;
  d.xfUs -= perf3DReportBase3D.xfUs;
  d.faceUs -= perf3DReportBase3D.faceUs;
  d.bucketUs -= perf3DReportBase3D.bucketUs;
  d.billboardUs -= perf3DReportBase3D.billboardUs;
  d.planeUs -= perf3DReportBase3D.planeUs;
  d.sortUs -= perf3DReportBase3D.sortUs;
  d.chainUs -= perf3DReportBase3D.chainUs;
  d.texRebuildUs -= perf3DReportBase3D.texRebuildUs;
  d.flushUs -= perf3DReportBase3D.flushUs;
  d.invalUs -= perf3DReportBase3D.invalUs;
  d.fillUs -= perf3DReportBase3D.fillUs;
  d.texMissUs -= perf3DReportBase3D.texMissUs;
  d.texMissCount -= perf3DReportBase3D.texMissCount;
  d.texMissBytes -= perf3DReportBase3D.texMissBytes;
  d.vertsTransformed -= perf3DReportBase3D.vertsTransformed;
  d.trisSubmitted -= perf3DReportBase3D.trisSubmitted;
  d.trisClipped -= perf3DReportBase3D.trisClipped;
  d.spans -= perf3DReportBase3D.spans;
  d.pixels -= perf3DReportBase3D.pixels;
  d.frames -= perf3DReportBase3D.frames;
  d.sensorUs -= perf3DReportBase3D.sensorUs;
  d.frameUs -= perf3DReportBase3D.frameUs;
  d.luaUs -= perf3DReportBase3D.luaUs;
  d.blowUs -= perf3DReportBase3D.blowUs;
  d.hudUs -= perf3DReportBase3D.hudUs;
  d.sysUs -= perf3DReportBase3D.sysUs;
  d.taskUs -= perf3DReportBase3D.taskUs;
  d.gapUs -= perf3DReportBase3D.gapUs;
  d.gapPx -= perf3DReportBase3D.gapPx;
  perf3DReportBase3D = perf3D;
  double f = d.frames ? (double)d.frames : 1.0;
  double windowMs = (double)(now - perf3DReportMs3D + 1000) / 1000.0;
  double frameMs = d.frameUs / 1000.0 / f;
  // "other" is the part of the frame loop the engine timers do not cover:
  // Lua VM, HUD drawing, sprite fill, sensor reads, doSystemTasks delay.
  // push wraps draw on 3D frames (blit sync) and IS the engine cost on
  // 2D-only frames (draw stays 0), so subtract the larger, never both.
  double engMs = (d.drawUs > d.pushUs ? (double)d.drawUs : (double)d.pushUs) / 1000.0 / f;
  double otherMs = frameMs - d.updateUs / 1000.0 / f - engMs;
  Serial.printf("engine3d perf: %.1f fps  update=%.2fms  draw=%.2fms  blit=%.2fms(sync)"
                "  replay=%.2fms  raster=%.2fms  present=%.2fms  other=%.2fms  gap=%.2fms"
                "  update parts: xf=%.2f face=%.2f bucket=%.2f\n",
                f / windowMs, d.updateUs / 1000.0 / f, d.drawUs / 1000.0 / f, d.pushUs / 1000.0 / f,
                d.replayUs / 1000.0 / f, d.rasterUs / 1000.0 / f, d.presentUs / 1000.0 / f,
                otherMs, d.gapUs / 1000.0 / f,
                d.xfUs / 1000.0 / f, d.faceUs / 1000.0 / f, d.bucketUs / 1000.0 / f);
  Serial.printf("engine3d perf: bucket parts: billboard=%.2f plane=%.2f sort=%.2f chain=%.2f texrebuild=%.2f\n",
                d.billboardUs / 1000.0 / f, d.planeUs / 1000.0 / f, d.sortUs / 1000.0 / f,
                d.chainUs / 1000.0 / f, d.texRebuildUs / 1000.0 / f);
  Serial.printf("engine3d perf: draw parts: flush=%.2f inval=%.2f fill=%.2f\n",
                d.flushUs / 1000.0 / f, d.invalUs / 1000.0 / f, d.fillUs / 1000.0 / f);
  {
    // luaUs wraps the game-script run INCLUDING RenderWorld, while "other"
    // excludes update — report the lua part net of update so the parts sum
    // against "other" (rest = leftover idle/serial/loop overhead).
    double luaMs3D = (d.luaUs - d.updateUs) / 1000.0 / f;
    double blowMs3D = d.blowUs / 1000.0 / f;
    double hudMs3D = d.hudUs / 1000.0 / f, sysMs3D = d.sysUs / 1000.0 / f;
    double taskMs3D = d.taskUs / 1000.0 / f;
    Serial.printf("engine3d perf: other parts: lua=%.2f(net of update) blow=%.2f hud=%.2f"
                  " sys=%.2f task=%.2f(incl sensor) rest=%.2f\n",
                  luaMs3D, blowMs3D, hudMs3D, sysMs3D, taskMs3D,
                  otherMs - luaMs3D - blowMs3D - hudMs3D - sysMs3D - taskMs3D);
  }
  Serial.printf("engine3d perf: verts=%.0f  tris=%.0f  clipped=%.0f  spans=%.0f  px=%.0f  pairs=%.0f  gappx=%.0f  sensor=%.2fms  texmiss=%.0f  texbytes=%.0f  texus=%.2fms (per frame)\n",
                d.vertsTransformed / f, d.trisSubmitted / f, d.trisClipped / f, d.spans / f, d.pixels / f,
                (double)d.pairs, d.gapPx / f, d.sensorUs / 1000.0 / f,
                d.texMissCount / f, d.texMissBytes / f, d.texMissUs / 1000.0 / f);
  Serial.printf("engine3d diag: blkMode=%d b4simd=%u b4fall=%u\n",
            (int)g_blkMode3D, (unsigned)g_b4SimdBatches, (unsigned)g_b4ScalarBlocks);
  perf3DReportMs3D = now + 1000;
}

void presentStrip3D(int32_t y, int32_t h, const uint16_t* pixels) {
  gfx2d::gfxBackendPresentStrip(0, y, 320, h, pixels);
}

void blitWorld3DFrame3D() {
  // A deferred recorder frame (RenderWorld marked it) runs the 3D strip
  // loop; otherwise this is a 2D-only frame, strip-presented from the
  // recorder.
  if (w3dFrameDeferred3D) {
    // Deferred recorder frame: run the strip loop now — every 2D op
    // (UNDER + OVER) is recorded, and each strip presents with all layers
    // composited (spec 4.1).
    w3dFrameDeferred3D = false;
    int64_t perfT0 = perf3DEnabled ? esp_timer_get_time() : 0;
    drawWorld3D();
    if (perf3DEnabled) reportWorld3DFrame3D((int32_t)(esp_timer_get_time() - perfT0));
    return;
  }
  // No deferred 3D frame: 2D-only frame. Recorder-only present: strip-present
  // the recorded ops (no full framebuffer). A frame without RenderWorld is
  // single-layer, so the single record-order pass inside is the painter's order.
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  int64_t perfT0 = perf3DEnabled ? esp_timer_get_time() : 0;
  if (rec.pool && rec.cmdCount > 0) {
    presentRecordedFrame3D();
  }
  if (perf3DEnabled) reportWorld3DFrame3D((int32_t)(esp_timer_get_time() - perfT0));
}

/*
 * Split xf pass over both cores. A core 0 helper task transforms and lights
 * entities it claims from a shared queue (longest mesh first, so both cores
 * start on the big jobs and the tail of small meshes absorbs the imbalance);
 * core 1 claims the rest. The fused pass has no inter-entity dependencies.
 *
 * Because the split xf phase transforms every entity before any face pass
 * reads scratch, and mesh->vs is a single per-mesh buffer, entities sharing
 * one mesh (the 3ddemo car's four wheels reuse two wheel meshes) would
 * clobber each other's transforms. Every entity therefore gets its own
 * scratch slice each frame (first instance uses mesh->vs, extras get a
 * 64-byte aligned slice from a PSRAM pool), so no cache line is ever written
 * by both cores in one frame. Only the PSRAM streams get cache legs: vtx
 * write-back before the helper reads it, scratch invalidate before the helper
 * writes it, helper scratch write-back before done. Statics in internal DRAM
 * are not cached on the S3 at all and esp_cache_msync rejects them. M2C legs
 * reject the UNALIGNED flag, so every leg is an exact cache-line range that
 * never reaches into data it does not own.
 */
#define w3dXfCtx3D (w3dSplitShared3D.ctx)
#define w3dXfHelperRes3D (w3dSplitShared3D.res)
#define w3dXfScratch3D (w3dSplitShared3D.scratch)

/* (b)2: bucket params the game core publishes before the bucketGo give.
 * Internal DRAM (uncached, coherent): the semaphore orders the hand-off, no
 * cache leg. Both cores insert through ONE copy of the bucket math, so the
 * merged two-head chain walk sees a single sort. */
typedef struct {
  float zLo;            // frame-wide depth low (all passes merged)
  float bucketScale;    // 4095 / (zHi - zLo)
  float zLoP;           // unkeyed plane-quad depth low
  float planeBandScale; // (PLANE_BAND_SIZE - 1) / (zHiP - zLoP); 0 = planes share the scene sort
} W3dBucketParams3D;
static W3dBucketParams3D w3dXfParams3D;
// Helper per-strip chain counts, precomputed at the face tail (sy[] hot) and
// added into stripChainCnt3D post-done. Internal DRAM, done-ordered.
static int32_t w3dXfHelperStripCnt3D[STRIP3D_COUNT];
// True only on frames where the helper's inserts are referenced (chain build
// + raster fallback walk bucketHeadsHelper3D); false leaves the array
// unreferenced, so sequential/degraded frames need no clearing of it.
static bool w3dHelperChainsLive3D = false;

static bool w3dSplitXf3D = true;
static bool w3dSplitTried3D = false;
static SemaphoreHandle_t w3dXfStart3D = nullptr;
static SemaphoreHandle_t w3dXfDone3D = nullptr;
// (b)2: facesReady = helper's depth range + failure flag published; bucketGo
// = bucket params published, insert phase starts. Both pair 1:1 every split
// frame (the helper takes/gives them on every path, failure included).
static SemaphoreHandle_t w3dXfFacesReady3D = nullptr;
static SemaphoreHandle_t w3dXfBucketGo3D = nullptr;
static QueueHandle_t w3dXfQueue3D = nullptr;
static TaskHandle_t w3dXfTask3DHandle = nullptr;
static ViewVertex3D* w3dXfPool3D = nullptr;
static size_t w3dXfPoolVerts3D = 0;
static const size_t W3D_XF_POOL_MAX_VERTS = 8192; // PSRAM ceiling for shared-instance scratch

static bool xfCacheWarn3D(const char* what) {
  static bool warned3D = false;
  if (!warned3D) {
    warned3D = true;
    Serial.printf("engine3d split: cache sync failed at %s\n", what);
  }
  return false;
}
static inline bool xfCacheFlush3D(void* addr, size_t len, const char* what) {
  if (esp_cache_msync(addr, len, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED) == ESP_OK) return true;
  return xfCacheWarn3D(what);
}
static inline bool xfCacheInvalidate3D(void* addr, size_t len, const char* what) {
  if (esp_cache_msync(addr, len, ESP_CACHE_MSYNC_FLAG_DIR_M2C) == ESP_OK) return true;
  return xfCacheWarn3D(what);
}

// M2C rejects the UNALIGNED flag, so every invalidate leg is an exact
// cache-line range; C2M accepts unaligned ranges as-is.
static inline void* rpFloor64_3D(const void* p) {
  return (void*)((uintptr_t)p & ~(uintptr_t)63);
}
static inline size_t rpPad64_3D(const void* p, size_t len) {
  const uintptr_t a = (uintptr_t)p;
  return ((a + len + 63) & ~(uintptr_t)63) - (a & ~(uintptr_t)63);
}

// Writes into the entity's scratch slice; the culled bit lets the face loop
// skip exactly like the sequential fused loop did.
/*
 * Hybrid shading (mode 4) replaces the per-pixel light sum with one linear
 * term per channel: hyb[c][k] = sum over lights of color_c * attenuation *
 * (lightDir . basis_k), in light units Q6. A per-pixel tangent-space normal
 * n decoded at Q4 scale then gives light = (hyb[c] . n) >> 10 units. The
 * direction, attenuation, and cone factor of each light are sampled at the
 * quad corners and interpolated Gouraud-style per pixel; only the surface
 * normal varies per pixel.
 */
static void hybridQuadTerms3D(const XfFrameCtx3D* ctx, const float* ctr,
    const float* basis /* [T,B,N] rows */, int16_t hyb[3][3]) {
  float acc[3][3] = {{0}};
  for (int8_t la = 0; la < ctx->activeLightCount; la++) {
    const Light3D* l = &lights3D[ctx->activeLights[la]];
    float dx, dy, dz, attw;
    if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
      dx = l->tx; dy = l->ty; dz = l->tz;
      attw = 1.0f;
    } else {
      float ldx = l->vx - ctr[0], ldy = l->vy - ctr[1], ldz = l->vz - ctr[2];
      float d2 = ldx*ldx + ldy*ldy + ldz*ldz;
      if (d2 >= l->rangeSq) continue;
      float inv = (d2 < 1e-6f) ? 1000.0f : fastInvSqrt3D(d2);
      attw = 1.0f - d2 * inv * l->invRange;
      if (attw <= 0.0f) continue;
      dx = ldx * inv; dy = ldy * inv; dz = ldz * inv;
      if (l->type == LIGHT3D_TYPE_SPOT) {
        float ca = -(dx*l->bx + dy*l->by + dz*l->bz);
        if (ca <= l->cosOuter) continue;
        if (ca < l->cosInner) {
          float ct = (ca - l->cosOuter) * l->cosInvDelta;
          attw *= ct * ct * (3.0f - 2.0f * ct);
          if (attw <= 0.0f) continue;
        }
      }
    }
    float db0 = dx*basis[0] + dy*basis[1] + dz*basis[2];
    float db1 = dx*basis[3] + dy*basis[4] + dz*basis[5];
    float db2 = dx*basis[6] + dy*basis[7] + dz*basis[8];
    /* Colors enter as light units 0..255 to match hybAmb and the >>10 decode. */
    float cr = l->r * 255.0f, cg = l->g * 255.0f, cb = l->b * 255.0f;
    acc[0][0] += cr * attw * db0; acc[0][1] += cr * attw * db1; acc[0][2] += cr * attw * db2;
    acc[1][0] += cg * attw * db0; acc[1][1] += cg * attw * db1; acc[1][2] += cg * attw * db2;
    acc[2][0] += cb * attw * db0; acc[2][1] += cb * attw * db1; acc[2][2] += cb * attw * db2;
  }
  for (int c = 0; c < 3; c++)
    for (int k = 0; k < 3; k++) {
      float q = acc[c][k] * 64.0f;
      if (q > 32767.0f) q = 32767.0f; else if (q < -32768.0f) q = -32768.0f;
      hyb[c][k] = (int16_t)(q + (q >= 0.0f ? 0.5f : -0.5f));
    }
}

/*
 * Light slots that can possibly reach a quad: the per-pixel loop iterates
 * this mask instead of the active light list, so far lights cost nothing per
 * pixel. d2 > 2*(rangeSq + radiusSq) implies dist > range + radius (Cauchy),
 * which rejects with two float multiplies and no sqrt.
 */
static uint8_t quadLightMask3D(const XfFrameCtx3D* ctx, const float* ctr, float radSq) {
  uint8_t mask = 0;
  for (int8_t la = 0; la < ctx->activeLightCount; la++) {
    const Light3D* l = &lights3D[ctx->activeLights[la]];
    if (l->type == LIGHT3D_TYPE_DIRECTIONAL) { mask |= 1u << ctx->activeLights[la]; continue; }
    float dx = l->vx - ctr[0], dy = l->vy - ctr[1], dz = l->vz - ctr[2];
    float d2 = dx*dx + dy*dy + dz*dz;
    if (d2 > 2.0f * (l->rangeSq + radSq)) continue;
    mask |= 1u << ctx->activeLights[la];
  }
  return mask;
}

static inline float quadRadiusSq3D(const float* ctr, const ViewVertex3D* vs, uint16_t a, uint16_t b, uint16_t c) {
  float best = 0.0f;
  const ViewVertex3D* p[3] = {&vs[a], &vs[b], &vs[c]};
  for (int i = 0; i < 3; i++) {
    float dx = p[i]->x - ctr[0], dy = p[i]->y - ctr[1], dz = p[i]->z - ctr[2];
    float d2 = dx*dx + dy*dy + dz*dz;
    if (d2 > best) best = d2;
  }
  return best;
}

/*
 * Fixed-point light sum at a view-space point for a view-space Q10 normal.
 * acc comes back in Q10 light units (ambient included). The fixed-point
 * per-pixel mode (raster 6) calls this; raster 5 carries the same sum inline.
 */
static inline void w3dLightQ10(int32_t xQ5, int32_t yQ5, int32_t zQ5,
    int32_t nvx, int32_t nvy, int32_t nvz, uint32_t lm, const int16_t amb[3], int32_t acc[3]) {
  acc[0] = (int32_t)amb[0] << 10;
  acc[1] = (int32_t)amb[1] << 10;
  acc[2] = (int32_t)amb[2] << 10;
  while (lm) {
    int32_t slot = __builtin_ctz(lm);
    lm &= lm - 1;
    const Light3D* l = &lights3D[slot];
    if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
      int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
      if (ndl <= 0) continue;
      if (ndl > 1024) ndl = 1024;
      acc[0] += l->rQ * ndl; acc[1] += l->gQ * ndl; acc[2] += l->bQ * ndl;
      continue;
    }
    int32_t dx = l->vxQ5 - xQ5;
    if (dx > l->rangeQ5 || dx < -l->rangeQ5) continue;
    int32_t dy = l->vyQ5 - yQ5;
    if (dy > l->rangeQ5 || dy < -l->rangeQ5) continue;
    int32_t dz = l->vzQ5 - zQ5;
    if (dz > l->rangeQ5 || dz < -l->rangeQ5) continue;
    uint32_t d2Q10 = (uint32_t)(dx*dx) + (uint32_t)(dy*dy) + (uint32_t)(dz*dz);
    if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
    uint32_t rs = w3dRsqrtQ24(d2Q10);
    int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
    int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
    if (att <= 0) continue;
    if (l->type == LIGHT3D_TYPE_SPOT) {
      int64_t db = (int64_t)dx * l->bwxQ10 + (int64_t)dy * l->bwyQ10 + (int64_t)dz * l->bwzQ10;
      int32_t ca = (int32_t)((-db * rs) >> 24); // (d.b)/dist as a Q10 cosine
      if (ca <= l->cosOuterQ10) continue;
      if (ca < l->cosInnerQ10) {
        int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
        if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
        int32_t ct2 = (ct * ct) >> 10;
        att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
        if (att <= 0) continue;
      }
    }
    int32_t dot = nvx * dx + nvy * dy + nvz * dz;
    int32_t ndl = (int32_t)(((int64_t)dot * rs) >> 24);
    if (ndl <= 0) continue;
    if (ndl > 1024) ndl = 1024;
    int32_t w = (ndl * att) >> 10;
    acc[0] += l->rQ * w; acc[1] += l->gQ * w; acc[2] += l->bQ * w;
  }
}

static const Texture3D* matchedNormalTexture3D(int16_t idx, const Texture3D* diffuse) {
  if (idx < 0 || idx >= TEXTURE3D_LIMIT) return nullptr;
  const Texture3D* n = &textures3D[idx];
  if (!n->inUse || !n->pixels) return nullptr;
  if (!diffuse->pixels || n->w != diffuse->w || n->h != diffuse->h) return nullptr;
  return n;
}

/* View-space tangent basis for a mesh face with a normal map: uv deltas pick
 * the texture directions, the winding normal fixes orientation so the shading
 * normal agrees with backface culling. Returns false for degenerate uv. */
static bool faceTangentBasis3D(const ViewVertex3D* pa, const ViewVertex3D* pb, const ViewVertex3D* pc,
    int32_t ua, int32_t va, int32_t ub, int32_t vb, int32_t uc, int32_t vc,
    float nx, float ny, float nz, float out[3][3]) {
  float invN = fastInvSqrt3D(nx*nx + ny*ny + nz*nz);
  if (!(invN > 0.0f)) return false;
  nx *= invN; ny *= invN; nz *= invN;
  float du1 = (float)(ub - ua), dv1 = (float)(vb - va);
  float du2 = (float)(uc - ua), dv2 = (float)(vc - va);
  float det = du1 * dv2 - du2 * dv1;
  if (det > -1e-6f && det < 1e-6f) return false;
  float invDet = fastRecip3D(det);
  float tx = ((pb->x - pa->x) * dv2 - (pc->x - pa->x) * dv1) * invDet;
  float ty = ((pb->y - pa->y) * dv2 - (pc->y - pa->y) * dv1) * invDet;
  float tz = ((pb->z - pa->z) * dv2 - (pc->z - pa->z) * dv1) * invDet;
  float invT = fastInvSqrt3D(tx*tx + ty*ty + tz*tz);
  if (!(invT > 0.0f)) return false;
  tx *= invT; ty *= invT; tz *= invT;
  float td = tx*nx + ty*ny + tz*nz;
  tx -= nx * td; ty -= ny * td; tz -= nz * td;
  invT = fastInvSqrt3D(tx*tx + ty*ty + tz*tz);
  if (!(invT > 0.0f)) return false;
  tx *= invT; ty *= invT; tz *= invT;
  out[0][0] = tx; out[0][1] = ty; out[0][2] = tz;
  out[1][0] = ny*tz - nz*ty; out[1][1] = nz*tx - nx*tz; out[1][2] = nx*ty - ny*tx; // N x T, right-handed
  out[2][0] = nx; out[2][1] = ny; out[2][2] = nz;
  return true;
}

static inline void quantizeBasisQ10(const float basis[3][3], int16_t out[3][3]) {
  for (int r = 0; r < 3; r++) {
    out[r][0] = (int16_t)w3dQ10(basis[r][0]);
    out[r][1] = (int16_t)w3dQ10(basis[r][1]);
    out[r][2] = (int16_t)w3dQ10(basis[r][2]);
  }
}

/*
 * Billboards are camera-facing quads, so all four corners share one viewZ and
 * the perspective-correct uv path reduces to plain uv. The light term is
 * evaluated once per billboard with the normal pointing back at the camera, and
 * the key color is the RGB565 texel value left transparent. Billboards get a
 * negative order bias because a keyed quad must land after the opaque geometry
 * at its depth, otherwise it would be painted over by whatever shares its bucket.
 */
static uint32_t xfEntityPass3D(int16_t ei, const XfFrameCtx3D* ctx, uint64_t* culledBits, ViewVertex3D* vs) {
  Entity3D* e = &entities3D[ei];
  if (!e->inUse || e->hidden) return 0;
  if (e->meshIndex < 0 || e->meshIndex >= MESH3D_LIMIT || !meshes3D[e->meshIndex].inUse) return 0;
  Mesh3D* mesh = &meshes3D[e->meshIndex];
  uint16_t vertexCount = mesh->vertexCount;

  float rot[9], epos[3];
  entityWorldTransform3D(ei, rot, epos, 0);
  Mat3 rotMat, basisMat, cMat;
  memcpy(rotMat.m, rot, sizeof(rotMat.m));
  memcpy(basisMat.m, ctx->basis.m, sizeof(basisMat.m));
  mat3Mul3D(&basisMat, &rotMat, &cMat);
  const float* c = cMat.m;
  const float* basis = ctx->basis.m;
  float ex = epos[0] - ctx->camX, ey = epos[1] - ctx->camY, ez = epos[2] - ctx->camZ;
  float tx = basis[0]*ex + basis[1]*ey + basis[2]*ez;
  float ty = basis[3]*ex + basis[4]*ey + basis[5]*ez;
  float tz = basis[6]*ex + basis[7]*ey + basis[8]*ez;

  float maxScale = fabsf(e->sx);
  if (fabsf(e->sy) > maxScale) maxScale = fabsf(e->sy);
  if (fabsf(e->sz) > maxScale) maxScale = fabsf(e->sz);
  const Vector3D* bc = &mesh->boundsCenter;
  float ccx = c[0]*bc->x*e->sx + c[1]*bc->y*e->sy + c[2]*bc->z*e->sz + tx;
  float ccy = c[3]*bc->x*e->sx + c[4]*bc->y*e->sy + c[5]*bc->z*e->sz + ty;
  float ccz = c[6]*bc->x*e->sx + c[7]*bc->y*e->sy + c[8]*bc->z*e->sz + tz;
  float boundsRadius = mesh->boundsRadius * maxScale;
  if (ccz + boundsRadius < ctx->nearPlane) { culledBits[ei >> 6] |= 1ULL << (ei & 63); return 0; }
  if (ccz - boundsRadius > ctx->farPlane) { culledBits[ei >> 6] |= 1ULL << (ei & 63); return 0; }
  if (ccz - boundsRadius > ctx->nearPlane) {
    if (fabsf(ccx) > (ccz - boundsRadius) * ctx->tanHalfX + boundsRadius) { culledBits[ei >> 6] |= 1ULL << (ei & 63); return 0; }
    if (fabsf(ccy) > (ccz - boundsRadius) * ctx->tanHalfY + boundsRadius) { culledBits[ei >> 6] |= 1ULL << (ei & 63); return 0; }
  }

  uint32_t baseR = ((uint32_t)e->color[0] * mesh->color[0] + 128) / 255;
  uint32_t baseG = ((uint32_t)e->color[1] * mesh->color[1] + 128) / 255;
  uint32_t baseB = ((uint32_t)e->color[2] * mesh->color[2] + 128) / 255;
  const float lightBaseR = ctx->ambient[0] + emissiveLight3D(e->emissive[0], mesh->emissive[0]);
  const float lightBaseG = ctx->ambient[1] + emissiveLight3D(e->emissive[1], mesh->emissive[1]);
  const float lightBaseB = ctx->ambient[2] + emissiveLight3D(e->emissive[2], mesh->emissive[2]);

  /* Fused transform+project+light loop: the PSRAM scratch streams far exceed
   * the S3 data cache, so separate loops would reload nearly every vertex. */
  const bool dynamicLighting = ctx->dynamicLighting;
  const float nearPlane = ctx->nearPlane;
  /* Must match faceEntityPass3D's mode 4/5/6 selection exactly: those modes
   * shade per-pixel and never read the vertex colors filled here. */
  bool pixelShading = false;
  {
    const int8_t sm = e->shading >= 0 ? e->shading : shadingMode3D;
    if (dynamicLighting && mesh->uvQ && sm >= SHADING3D_HYBRID) {
      int16_t texIndex = e->textureIndex >= 0 ? e->textureIndex : mesh->textureIndex;
      if (texIndex >= 0 && texIndex < TEXTURE3D_LIMIT && textures3D[texIndex].inUse &&
          textures3D[texIndex].pixels &&
          (sm == SHADING3D_PERPIXEL || sm == SHADING3D_PERPIXEL_FP ||
           matchedNormalTexture3D(mesh->normalTextureIndex, &textures3D[texIndex]))) {
        pixelShading = true;
      }
    }
  }
  for (uint16_t vi = 0; vi < vertexCount; vi++) {
    const MeshVertex3D* mv = &mesh->vtx[vi];
    const Vector3D* p = &mv->pos;
    float px = p->x * e->sx, py = p->y * e->sy, pz = p->z * e->sz;
    float vpX = c[0]*px + c[1]*py + c[2]*pz + tx;
    float vpY = c[3]*px + c[4]*py + c[5]*pz + ty;
    float vpZ = c[6]*px + c[7]*py + c[8]*pz + tz;
    ViewVertex3D* v = &vs[vi];
    v->x = vpX; v->y = vpY; v->z = vpZ;
    if (vpZ >= nearPlane) {
      v->iz = fastRecip3D(vpZ);
      projectClipPoint3D(&v->x, ctx->projScale * v->iz, ctx->vpCx, ctx->vpCy, &v->sx, &v->sy);
    }
    if (dynamicLighting && !pixelShading) {
      const Vector3D* n = &mv->nrm;
      float nx = c[0]*n->x + c[1]*n->y + c[2]*n->z;
      float ny = c[3]*n->x + c[4]*n->y + c[5]*n->z;
      float nz = c[6]*n->x + c[7]*n->y + c[8]*n->z;
      float lr = lightBaseR, lg = lightBaseG, lb = lightBaseB;
      for (int8_t la = 0; la < ctx->activeLightCount; la++) {
        const Light3D* l = &lights3D[ctx->activeLights[la]];
        if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
          float ndl = nx*l->tx + ny*l->ty + nz*l->tz;
          if (ndl > 0.0f) {
            lr += l->r * ndl;
            lg += l->g * ndl;
            lb += l->b * ndl;
          }
        } else {
          float ldx = l->vx - vpX, ldy = l->vy - vpY, ldz = l->vz - vpZ;
          float d2 = ldx*ldx + ldy*ldy + ldz*ldz;
          if (d2 >= l->rangeSq) continue;
          // dist feeds an 8-bit light term and a cone test: the approximate
          // reciprocal square root replaces a sqrtf call and a float divide.
          float inv = (d2 < 1e-6f) ? 1000.0f : fastInvSqrt3D(d2);
          float dist = d2 * inv;
          float ndl = (nx*ldx + ny*ldy + nz*ldz) * inv;
          if (ndl <= 0.0f) continue;
          float att = 1.0f - dist * l->invRange;
          if (att <= 0.0f) continue;
          if (l->type == LIGHT3D_TYPE_SPOT) {
            float ca = -(ldx*l->bx + ldy*l->by + ldz*l->bz) * inv;
            if (ca <= l->cosOuter) continue;
            if (ca < l->cosInner) {
              float ct = (ca - l->cosOuter) * l->cosInvDelta;
              att *= ct * ct * (3.0f - 2.0f * ct);
              if (att <= 0.0f) continue;
            }
          }
          lr += l->r * ndl * att;
          lg += l->g * ndl * att;
          lb += l->b * ndl * att;
        }
      }
      if (lr > 1.0f) lr = 1.0f; else if (lr < 0.0f) lr = 0.0f;
      if (lg > 1.0f) lg = 1.0f; else if (lg < 0.0f) lg = 0.0f;
      if (lb > 1.0f) lb = 1.0f; else if (lb < 0.0f) lb = 0.0f;
      uint32_t cr = clamp3DI((int32_t)(lr * baseR), 0, 255);
      uint32_t cg = clamp3DI((int32_t)(lg * baseG), 0, 255);
      uint32_t cb = clamp3DI((int32_t)(lb * baseB), 0, 255);
      vs[vi].color = (cr << 16) | (cg << 8) | cb;
    }
  }
  return vertexCount;
}

// Builds draw records from the xf scratch slice into the caller's arena half
// (game core or xf helper; FaceOut3D picks the half).
static void faceEntityPass3D(int16_t ei, const XfFrameCtx3D* ctx, ViewVertex3D* vs, float* zLo, float* zHi, const FaceOut3D* out) {
  Entity3D* e = &entities3D[ei];
  if (!e->inUse || e->hidden) return;
  if (e->meshIndex < 0 || e->meshIndex >= MESH3D_LIMIT || !meshes3D[e->meshIndex].inUse) return;
  Mesh3D* mesh = &meshes3D[e->meshIndex];
  uint16_t vertexCount = mesh->vertexCount;
  const float nearPlane = ctx->nearPlane;
  const bool dynamicLighting = ctx->dynamicLighting;

  uint32_t baseR = ((uint32_t)e->color[0] * mesh->color[0] + 128) / 255;
  uint32_t baseG = ((uint32_t)e->color[1] * mesh->color[1] + 128) / 255;
  uint32_t baseB = ((uint32_t)e->color[2] * mesh->color[2] + 128) / 255;
  /* Emissive surfaces still receive light but never fall below their own
   * emission; the term is capped at 1.0 so a surface can't exceed base color,
   * matching the per-vertex path. */
  float lightR = ctx->ambient[0] + emissiveLight3D(e->emissive[0], mesh->emissive[0]);
  float lightG = ctx->ambient[1] + emissiveLight3D(e->emissive[1], mesh->emissive[1]);
  float lightB = ctx->ambient[2] + emissiveLight3D(e->emissive[2], mesh->emissive[2]);
  if (lightR > 1.0f) lightR = 1.0f;
  if (lightG > 1.0f) lightG = 1.0f;
  if (lightB > 1.0f) lightB = 1.0f;
  uint32_t uniformR = clamp3DI((int32_t)(lightR * baseR + 0.5f), 0, 255);
  uint32_t uniformG = clamp3DI((int32_t)(lightG * baseG + 0.5f), 0, 255);
  uint32_t uniformB = clamp3DI((int32_t)(lightB * baseB + 0.5f), 0, 255);
  uint32_t uniformColor = (uniformR << 16) | (uniformG << 8) | uniformB;

  const int32_t* uvQ = mesh->uvQ;
  const Texture3D* tex = nullptr;
  int16_t texIndex = e->textureIndex >= 0 ? e->textureIndex : mesh->textureIndex;
  if (texIndex >= 0 && texIndex < TEXTURE3D_LIMIT &&
      textures3D[texIndex].inUse && uvQ) {
    tex = &textures3D[texIndex];
  }
  uint8_t mode = tex ? (dynamicLighting ? 2 : 3) : (dynamicLighting ? 1 : 0);
  /* Per-entity shading overrides the world default; the pixel modes need a
   * textured surface and live lights, and hybrid additionally needs a normal
   * map of the diffuse texture's exact size. */
  const int8_t sm = e->shading >= 0 ? e->shading : shadingMode3D;
  const Texture3D* normTex = nullptr;
  if (tex && tex->pixels && dynamicLighting && sm >= SHADING3D_HYBRID) {
    normTex = matchedNormalTexture3D(mesh->normalTextureIndex, tex);
    if (sm == SHADING3D_PERPIXEL) mode = 5;
    else if (sm == SHADING3D_PERPIXEL_FP) mode = 6;
    else if (sm == SHADING3D_HYBRID && normTex) mode = 4;
  }
  const uint16_t* normPix = normTex ? normTex->pixels : nullptr;
  int16_t ambU8[3];
  ambU8[0] = (int16_t)clamp3DI((int32_t)(lightR * 255.0f + 0.5f), 0, 255);
  ambU8[1] = (int16_t)clamp3DI((int32_t)(lightG * 255.0f + 0.5f), 0, 255);
  ambU8[2] = (int16_t)clamp3DI((int32_t)(lightB * 255.0f + 0.5f), 0, 255);

  for (uint16_t fi = 0; fi < mesh->faceCount; fi++) {
    if (*out->drawCount >= out->drawCap) break;
    const Face3D* f = &mesh->faces[fi];
    uint16_t ia = f->a;
    uint16_t ib = mesh->flipped ? f->c : f->b;
    uint16_t ic = mesh->flipped ? f->b : f->c;
    if (ia >= vertexCount || ib >= vertexCount || ic >= vertexCount) continue;
    const ViewVertex3D* pa = &vs[ia];
    const ViewVertex3D* pb = &vs[ib];
    const ViewVertex3D* pc = &vs[ic];
    float za = pa->z, zb = pb->z, zc = pc->z;
    if (za < nearPlane && zb < nearPlane && zc < nearPlane) continue;
    float e1x = pb->x-pa->x, e1y = pb->y-pa->y, e1z = pb->z-pa->z;
    float e2x = pc->x-pa->x, e2y = pc->y-pa->y, e2z = pc->z-pa->z;
    float nx = e1y*e2z - e1z*e2y;
    float ny = e1z*e2x - e1x*e2z;
    float nz = e1x*e2y - e1y*e2x;
    // Front facing when the winding normal points towards the camera (origin)
    if (nx*(pa->x+pb->x+pc->x) + ny*(pa->y+pb->y+pc->y) + nz*(pa->z+pb->z+pc->z) >= 0.0f) continue;
    /* Screen bbox reject, only on the unclipped fast path: perspective maps
     * a triangle that stays behind the near plane exactly onto the triangle
     * of its projected vertices, so an entirely outside bbox cannot re-enter
     * the viewport through near-plane clipping later. */
    if (za >= nearPlane && zb >= nearPlane && zc >= nearPlane) {
      int32_t sminx = pa->sx, smaxx = pa->sx, sminy = pa->sy, smaxy = pa->sy;
      if (pb->sx < sminx) sminx = pb->sx; else if (pb->sx > smaxx) smaxx = pb->sx;
      if (pc->sx < sminx) sminx = pc->sx; else if (pc->sx > smaxx) smaxx = pc->sx;
      if (pb->sy < sminy) sminy = pb->sy; else if (pb->sy > smaxy) smaxy = pb->sy;
      if (pc->sy < sminy) sminy = pc->sy; else if (pc->sy > smaxy) smaxy = pc->sy;
      if (smaxx <= (vpL3D << 8) || sminx >= (vpR3D << 8)
          || smaxy <= (vpT3D << 8) || sminy >= (vpB3D << 8)) continue;
    }

    TriDraw3D* d = &out->drawBase[*out->drawCount];
    uint32_t colA = dynamicLighting ? pa->color : uniformColor;
    uint32_t colB = dynamicLighting ? pb->color : uniformColor;
    uint32_t colC = dynamicLighting ? pc->color : uniformColor;
    int32_t uvA0 = uvQ ? uvQ[ia*2] : 0;
    int32_t uvA1 = uvQ ? uvQ[ia*2+1] : 0;
    int32_t uvB0 = uvQ ? uvQ[ib*2] : 0;
    int32_t uvB1 = uvQ ? uvQ[ib*2+1] : 0;
    int32_t uvC0 = uvQ ? uvQ[ic*2] : 0;
    int32_t uvC1 = uvQ ? uvQ[ic*2+1] : 0;
    uint8_t faceMode = mode;
    int16_t hybC[4][3][3] = {{{0}}};
    int16_t tbasQ10[3][3] = {{0}};
    int16_t nrmQ10[3] = {0};
    uint8_t lightMask = 0;
    const uint16_t* faceNormPix = nullptr;
    float basis[3][3] = {{0}};
    bool haveBasis = false;
    if (faceMode >= 4) {
      float ctr[3] = {(pa->x + pb->x + pc->x) * 0.3333333f,
                      (pa->y + pb->y + pc->y) * 0.3333333f,
                      (pa->z + pb->z + pc->z) * 0.3333333f};
      lightMask = quadLightMask3D(ctx, ctr, quadRadiusSq3D(ctr, vs, ia, ib, ic));
      if (!lightMask) {
        faceMode = 3;
      } else {
        haveBasis = normPix ? faceTangentBasis3D(pa, pb, pc,
            uvA0, uvA1, uvB0, uvB1, uvC0, uvC1, nx, ny, nz, basis) : false;
        if (haveBasis) {
          faceNormPix = normPix;
          quantizeBasisQ10(basis, tbasQ10);
        } else {
          float invN = fastInvSqrt3D(nx*nx + ny*ny + nz*nz);
          basis[2][0] = nx * invN; basis[2][1] = ny * invN; basis[2][2] = nz * invN;
          nrmQ10[0] = (int16_t)w3dQ10(basis[2][0]);
          nrmQ10[1] = (int16_t)w3dQ10(basis[2][1]);
          nrmQ10[2] = (int16_t)w3dQ10(basis[2][2]);
        }
        if (faceMode == 4) {
          const ViewVertex3D* cp[3] = {pa, pb, pc};
          for (int k = 0; k < 3; k++) {
            float pos[3] = {cp[k]->x, cp[k]->y, cp[k]->z};
            hybridQuadTerms3D(ctx, pos, basis[0], hybC[k]);
          }
        }
      }
    }
    /* Payload slots are claimed per submission path, after the clip-fail
     * continue, so per core the shade count never exceeds the draw count —
     * the arena bound follows the draw-list bound (each half: W3D_DRAW_HALF3D
     * slots, shadeIdxBase keeps the helper's slots arena-absolute). */
    int16_t shadeSlot = -1;
    Shade3D* shd = nullptr;
    float zAvg;
    if (za >= nearPlane && zb >= nearPlane && zc >= nearPlane) {
      if (faceMode >= 4) shadeSlot = (int16_t)(out->shadeIdxBase + (*out->shadeCount)++);
      shd = shadeSlot >= 0 ? &shade3D[shadeSlot] : nullptr;
      d->vertexCount = 3;
      d->sx[0] = pa->sx; d->sy[0] = pa->sy;
      d->sx[1] = pb->sx; d->sy[1] = pb->sy;
      d->sx[2] = pc->sx; d->sy[2] = pc->sy;
      float izA = pa->iz, izB = pb->iz, izC = pc->iz;
      d->ru[0] = uvA0 * izA; d->rv[0] = uvA1 * izA; d->rz[0] = izA;
      d->ru[1] = uvB0 * izB; d->rv[1] = uvB1 * izB; d->rz[1] = izB;
      d->ru[2] = uvC0 * izC; d->rv[2] = uvC1 * izC; d->rz[2] = izC;
      d->color[0] = colA;
      d->color[1] = colB;
      d->color[2] = colC;
      if (faceMode >= 5) {
        shd->wpos[0][0] = pa->x * pa->iz; shd->wpos[0][1] = pa->y * pa->iz;
        shd->wpos[1][0] = pb->x * pb->iz; shd->wpos[1][1] = pb->y * pb->iz;
        shd->wpos[2][0] = pc->x * pc->iz; shd->wpos[2][1] = pc->y * pc->iz;
      }
      if (faceMode == 4) {
        for (int k = 0; k < 3; k++)
          for (int ch = 0; ch < 3; ch++)
            for (int kk = 0; kk < 3; kk++) shd->hybV[k][ch][kk] = hybC[k][ch][kk];
      }
      zAvg = (za + zb + zc) * 0.3333333f;
    } else {
      float clipPos[4][3];
      uint32_t clipCol[4];
      int32_t clipU[4], clipV[4];
      uint8_t clipCount = clipTriangleNear3D(nearPlane, &pa->x, &pb->x, &pc->x,
          colA, colB, colC, uvA0, uvA1, uvB0, uvB1, uvC0, uvC1,
          clipPos, clipCol, clipU, clipV);
      if (clipCount < 3) continue;
      if (faceMode >= 4) shadeSlot = (int16_t)(out->shadeIdxBase + (*out->shadeCount)++);
      shd = shadeSlot >= 0 ? &shade3D[shadeSlot] : nullptr;
      d->vertexCount = clipCount;
      zAvg = 0.0f;
      for (uint8_t ci = 0; ci < clipCount; ci++) {
        float izc = fastRecip3D(clipPos[ci][2]);
        projectClipPoint3D(clipPos[ci], ctx->projScale * izc, ctx->vpCx, ctx->vpCy, &d->sx[ci], &d->sy[ci]);
        d->ru[ci] = clipU[ci] * izc;
        d->rv[ci] = clipV[ci] * izc;
        d->rz[ci] = izc;
        d->color[ci] = clipCol[ci];
        if (faceMode >= 5) {
          shd->wpos[ci][0] = clipPos[ci][0] * izc;
          shd->wpos[ci][1] = clipPos[ci][1] * izc;
        }
        if (faceMode == 4) hybridQuadTerms3D(ctx, clipPos[ci], basis[0], shd->hybV[ci]);
        zAvg += clipPos[ci][2];
      }
      zAvg *= (clipCount == 3) ? 0.3333333f : 0.25f;
    }
    d->tex = tex ? tex->pixels : nullptr;
    d->texW = tex ? tex->w : 0;
    d->texH = tex ? tex->h : 0;
    d->texMask = tex ? tex->mask : -1;
    d->mode = faceMode;
    d->shadeIdx = shadeSlot;
    d->flatColor = uniformColor;
    d->keyColor = -1;
    if (faceMode >= 4) {
      shd->normPix = faceNormPix;
      shd->hybAmb[0] = ambU8[0]; shd->hybAmb[1] = ambU8[1]; shd->hybAmb[2] = ambU8[2];
      shd->lightMask = lightMask;
      if (faceMode != 4) {
        for (int c = 0; c < 3; c++) { shd->nrmQ10[c] = nrmQ10[c]; shd->tbasQ10[c][0] = tbasQ10[c][0]; shd->tbasQ10[c][1] = tbasQ10[c][1]; shd->tbasQ10[c][2] = tbasQ10[c][2]; }
      }
    }
    d->zKey = zAvg;
    d->orderOff = e->order;
    d->zBand = 0;
    if (zAvg < *zLo) *zLo = zAvg;
    if (zAvg > *zHi) *zHi = zAvg;
    if (perf3DEnabled) {
      perf3D.trisSubmitted++;
      if (d->vertexCount >= 4) perf3D.trisClipped++;
    }
    (*out->drawCount)++;
  }
}

/*
 * Light collected at one view-space point for a view-space surface normal,
 * clamped to 1.0 per channel. The billboard and plane passes shade whole quads
 * and so have no per-mesh vertex loop to fuse the lighting into.
 */
static inline void lightAtPoint3D(const XfFrameCtx3D* ctx, float nx, float ny, float nz,
    float px, float py, float pz, float* lr, float* lg, float* lb) {
  for (int8_t la = 0; la < ctx->activeLightCount; la++) {
    const Light3D* l = &lights3D[ctx->activeLights[la]];
    if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
      float ndl = nx*l->tx + ny*l->ty + nz*l->tz;
      if (ndl > 0.0f) { *lr += l->r * ndl; *lg += l->g * ndl; *lb += l->b * ndl; }
      continue;
    }
    float ldx = l->vx - px, ldy = l->vy - py, ldz = l->vz - pz;
    float d2 = ldx*ldx + ldy*ldy + ldz*ldz;
    if (d2 >= l->rangeSq) continue;
    float inv = (d2 < 1e-6f) ? 1000.0f : fastInvSqrt3D(d2);
    float dist = d2 * inv;
    float ndl = (nx*ldx + ny*ldy + nz*ldz) * inv;
    if (ndl <= 0.0f) continue;
    float att = 1.0f - dist * l->invRange;
    if (att <= 0.0f) continue;
    if (l->type == LIGHT3D_TYPE_SPOT) {
      float ca = -(ldx*l->bx + ldy*l->by + ldz*l->bz) * inv;
      if (ca <= l->cosOuter) continue;
      if (ca < l->cosInner) {
        float ct = (ca - l->cosOuter) * l->cosInvDelta;
        att *= ct * ct * (3.0f - 2.0f * ct);
        if (att <= 0.0f) continue;
      }
    }
    *lr += l->r * ndl * att;
    *lg += l->g * ndl * att;
    *lb += l->b * ndl * att;
  }
  if (*lr > 1.0f) *lr = 1.0f; else if (*lr < 0.0f) *lr = 0.0f;
  if (*lg > 1.0f) *lg = 1.0f; else if (*lg < 0.0f) *lg = 0.0f;
  if (*lb > 1.0f) *lb = 1.0f; else if (*lb < 0.0f) *lb = 0.0f;
}

static void billboardPass3D(const XfFrameCtx3D* ctx, float* zLo, float* zHi) {
  static const int8_t cornerUV[4][2] = {{0,0},{1,0},{1,1},{0,1}};
  static const int8_t cornerTri[2][3] = {{0,1,2},{0,2,3}};
  const float nearPlane = ctx->nearPlane;
  const float* basis = ctx->basis.m;

  for (int32_t i = 0; i < BILLBOARD3D_LIMIT; i++) {
    Billboard3D* b = &billboards3D[i];
    if (!b->inUse || b->hidden) continue;
    const Texture3D* tex = &textures3D[b->textureIndex];
    if (!tex->inUse || !tex->pixels) continue;

    float ex = b->x - ctx->camX, ey = b->y - ctx->camY, ez = b->z - ctx->camZ;
    float vx = basis[0]*ex + basis[1]*ey + basis[2]*ez;
    float vy = basis[3]*ex + basis[4]*ey + basis[5]*ez;
    float vz = basis[6]*ex + basis[7]*ey + basis[8]*ez;
    if (vz < nearPlane || vz > ctx->farPlane) continue;

    float rr = (fabsf(b->sx) > fabsf(b->sy) ? fabsf(b->sx) : fabsf(b->sy)) * 0.5f;
    if (vz - rr > nearPlane) {
      if (fabsf(vx) > (vz - rr) * ctx->tanHalfX + rr) continue;
      if (fabsf(vy) > (vz - rr) * ctx->tanHalfY + rr) continue;
    }
    float iz = fastRecip3D(vz);

    float lr = ctx->ambient[0] + emissiveLevel3D(b->emissive[0]);
    float lg = ctx->ambient[1] + emissiveLevel3D(b->emissive[1]);
    float lb = ctx->ambient[2] + emissiveLevel3D(b->emissive[2]);
    // View-space normal of a camera-facing quad is -z.
    if (b->lit) lightAtPoint3D(ctx, 0.0f, 0.0f, -1.0f, vx, vy, vz, &lr, &lg, &lb);
    uint32_t uniformColor = (clamp3DI((int32_t)(lr * 255.0f + 0.5f), 0, 255) << 16)
                          | (clamp3DI((int32_t)(lg * 255.0f + 0.5f), 0, 255) << 8)
                          | clamp3DI((int32_t)(lb * 255.0f + 0.5f), 0, 255);

    float hwpx = ctx->projScale * b->sx * 0.5f * iz;
    float hhpx = ctx->projScale * b->sy * 0.5f * iz;
    float csx = ctx->vpCx + ctx->projScale * vx * iz;
    float csy = ctx->vpCy - ctx->projScale * vy * iz;
    float sc = b->sc, ss = b->ss;

    int32_t cornerX[4], cornerY[4];
    for (int32_t k = 0; k < 4; k++) {
      float fu = ((float)cornerUV[k][0] - 0.5f) * 2.0f * hwpx;
      float fv = ((float)cornerUV[k][1] - 0.5f) * 2.0f * hhpx;
      // Screen axes point right and down, so a counter-clockwise spin negates the sine on y.
      cornerX[k] = (int32_t)((csx + fu * sc + fv * ss) * 256.0f);
      cornerY[k] = (int32_t)((csy - (fu * ss + fv * sc)) * 256.0f);
    }

    for (int32_t t = 0; t < 2; t++) {
      if (drawCount3D >= w3dDrawCap3D) return;
      TriDraw3D* d = &drawList3D[drawCount3D++];
      d->shadeIdx = -1;
      d->vertexCount = 3;
      for (int32_t k = 0; k < 3; k++) {
        int32_t ci = cornerTri[t][k];
        d->sx[k] = cornerX[ci];
        d->sy[k] = cornerY[ci];
        d->ru[k] = (float)(cornerUV[ci][0] * 65536) * iz;
        d->rv[k] = (float)(cornerUV[ci][1] * 65536) * iz;
        d->rz[k] = iz;
        d->color[k] = uniformColor;
      }
      d->tex = tex->pixels;
      d->texW = tex->w;
      d->texH = tex->h;
      d->texMask = tex->mask;
      d->mode = 3;
      d->flatColor = uniformColor;
      d->keyColor = b->keyColor;
      d->zKey = vz;
      d->orderOff = -1;
      d->zBand = 0;
      if (vz < *zLo) *zLo = vz;
      if (vz > *zHi) *zHi = vz;
      if (perf3DEnabled) perf3D.trisSubmitted += 1;
    }
  }
}

typedef struct {
  float x, y, z, iz;
  float u, v;          // plane-local position in texture tiles
  uint32_t color;
  int32_t sx, sy;      // Q8 screen projection, meaningful only when z >= near plane
} PlaneVert3D;

typedef struct {
  const Texture3D* tex;
  uint32_t flatColor;
  int32_t keyColor;
  int8_t mode;
  int8_t orderOff;
  // Shading 4/5 payload, prepared once per plane per frame.
  const uint16_t* normPix;  // null = constant plane normal
  float tbas[3][3];         // view-space [T,B,N] rows from the plane rotation
  int16_t tbasQ10[3][3];
  int16_t nrmQ10[3];        // view-space plane normal, Q10
  int16_t ambU8[3];         // ambient+emissive in light units 0..255
} PlaneStyle3D;

/* uv stays absolute in tile units so the texture never swims with the LOD grid,
 * but a far ring spans many tiles: reducing to the quad's own tile keeps the
 * magnitude inside the int32 range sampleTexel3D multiplies it into, and matches
 * the +-16 tile convention of loaded mesh uv. */
static inline int32_t planeUVQ3D(float u, float mean) {
  float m = (float)(int32_t)(mean + (mean >= 0.0f ? 0.5f : -0.5f));
  float r = u - m;
  if (r > 16.0f) r = 16.0f;
  else if (r < -16.0f) r = -16.0f;
  return (int32_t)(r * 65536.0f);
}

typedef struct {
  const XfFrameCtx3D* ctx;
  const float* c;      // plane-local -> view rotation
  float ox, oy, oz;    // plane origin in view space
  float nx, ny, nz;    // unit plane normal in view space
  float invTileU, invTileV;
  float projScale, vpCx, vpCy;
  float lightBase[3];
  uint32_t base[3];
  bool lit;
} PlaneFrame3D;

static inline void planeBuildVert3D(const PlaneFrame3D* fr, float lu, float lv, PlaneVert3D* v) {
  v->x = fr->c[0]*lu + fr->c[2]*lv + fr->ox;
  v->y = fr->c[3]*lu + fr->c[5]*lv + fr->oy;
  v->z = fr->c[6]*lu + fr->c[8]*lv + fr->oz;
  v->iz = fastRecip3D(v->z);
  v->u = lu * fr->invTileU;
  v->v = lv * fr->invTileV;
  projectClipPoint3D(&v->x, fr->projScale * v->iz, fr->vpCx, fr->vpCy, &v->sx, &v->sy);
  if (!fr->lit) { v->color = 0; return; }
  float lr = fr->lightBase[0], lg = fr->lightBase[1], lb = fr->lightBase[2];
  lightAtPoint3D(fr->ctx, fr->nx, fr->ny, fr->nz, v->x, v->y, v->z, &lr, &lg, &lb);
  uint32_t cr = clamp3DI((int32_t)(lr * fr->base[0]), 0, 255);
  uint32_t cg = clamp3DI((int32_t)(lg * fr->base[1]), 0, 255);
  uint32_t cb = clamp3DI((int32_t)(lb * fr->base[2]), 0, 255);
  v->color = (cr << 16) | (cg << 8) | cb;
}

static inline void planeFinishTri3D(const PlaneStyle3D* st, TriDraw3D* d, Shade3D* shd, float zAvg,
    float* zLo, float* zHi, float* zLoP, float* zHiP, uint8_t faceMode,
    const int16_t hybC[4][3][3], uint8_t lightMask) {
  d->tex = st->tex ? st->tex->pixels : nullptr;
  d->texW = st->tex ? st->tex->w : 0;
  d->texH = st->tex ? st->tex->h : 0;
  d->texMask = st->tex ? st->tex->mask : -1;
  d->mode = faceMode;
  d->flatColor = st->flatColor;
  d->keyColor = st->keyColor;
  if (faceMode >= 4) {
    shd->normPix = st->normPix;
    shd->hybAmb[0] = st->ambU8[0]; shd->hybAmb[1] = st->ambU8[1]; shd->hybAmb[2] = st->ambU8[2];
    shd->lightMask = lightMask;
    if (faceMode == 4) {
      for (uint8_t k = 0; k < d->vertexCount; k++)
        for (int c = 0; c < 3; c++)
          for (int kk = 0; kk < 3; kk++) shd->hybV[k][c][kk] = hybC[k][c][kk];
    } else {
      for (int c = 0; c < 3; c++) { shd->nrmQ10[c] = st->nrmQ10[c]; shd->tbasQ10[c][0] = st->tbasQ10[c][0]; shd->tbasQ10[c][1] = st->tbasQ10[c][1]; shd->tbasQ10[c][2] = st->tbasQ10[c][2]; }
    }
  }
  d->zKey = zAvg;
  d->orderOff = st->orderOff;
  d->zBand = 1;
  if (zAvg < *zLo) *zLo = zAvg;
  if (zAvg > *zHi) *zHi = zAvg;
  if (st->keyColor < 0) {
    if (zAvg < *zLoP) *zLoP = zAvg;
    if (zAvg > *zHiP) *zHiP = zAvg;
  }
  if (perf3DEnabled) perf3D.trisSubmitted++;
}

/* Vertices arrive in fan order: rasterTri3D splits them as {0,1,2} and {0,2,3},
 * and the clipped path splits on that same diagonal so both paths wind alike. */
static void planeFace3D(const XfFrameCtx3D* ctx, const PlaneStyle3D* st, const PlaneVert3D* p0,
    const PlaneVert3D* p1, const PlaneVert3D* p2, const PlaneVert3D* p3, float* zLo, float* zHi,
    float* zLoP, float* zHiP) {
  const PlaneVert3D* pts[4] = {p0, p1, p2, p3};
  const uint8_t nv = p3 ? 4 : 3;
  const float nearPlane = ctx->nearPlane;
  float zmin = p0->z, zmax = p0->z;
  for (uint8_t k = 1; k < nv; k++) {
    if (pts[k]->z < zmin) zmin = pts[k]->z;
    if (pts[k]->z > zmax) zmax = pts[k]->z;
  }
  if (zmax < nearPlane || zmin > ctx->farPlane) return;
  if (drawCount3D >= w3dDrawCap3D) return;
  float sumU = p0->u + p1->u + p2->u + (p3 ? p3->u : 0.0f);
  float sumV = p0->v + p1->v + p2->v + (p3 ? p3->v : 0.0f);
  float invN = (nv == 3) ? 0.3333333f : 0.25f;
  float meanU = sumU * invN, meanV = sumV * invN;

  uint8_t faceMode = st->mode;
  int16_t hybC[4][3][3] = {{{0}}};
  uint8_t lightMask = 0;
  if (faceMode >= 4) {
    float ctr[3] = {(p0->x + p1->x + p2->x + (p3 ? p3->x : 0.0f)) * invN,
                    (p0->y + p1->y + p2->y + (p3 ? p3->y : 0.0f)) * invN,
                    (p0->z + p1->z + p2->z + (p3 ? p3->z : 0.0f)) * invN};
    float radSq = 0.0f;
    for (uint8_t k = 0; k < nv; k++) {
      float dx = pts[k]->x - ctr[0], dy = pts[k]->y - ctr[1], dz = pts[k]->z - ctr[2];
      float d2 = dx*dx + dy*dy + dz*dz;
      if (d2 > radSq) radSq = d2;
    }
    lightMask = quadLightMask3D(ctx, ctr, radSq);
    if (!lightMask) faceMode = 3;
    else if (faceMode == 4) {
      for (uint8_t k = 0; k < nv; k++) {
        float pos[3] = {pts[k]->x, pts[k]->y, pts[k]->z};
        hybridQuadTerms3D(ctx, pos, st->tbas[0], hybC[k]);
      }
    }
  }

  if (zmin >= nearPlane) {
    int32_t minx = p0->sx, maxx = p0->sx, miny = p0->sy, maxy = p0->sy;
    for (uint8_t k = 1; k < nv; k++) {
      if (pts[k]->sx < minx) minx = pts[k]->sx; else if (pts[k]->sx > maxx) maxx = pts[k]->sx;
      if (pts[k]->sy < miny) miny = pts[k]->sy; else if (pts[k]->sy > maxy) maxy = pts[k]->sy;
    }
    if (maxx <= (vpL3D << 8) || minx >= (vpR3D << 8)
        || maxy <= (vpT3D << 8) || miny >= (vpB3D << 8)) return;
    TriDraw3D* d = &drawList3D[drawCount3D++];
    int16_t shadeSlot = -1;
    Shade3D* shd = nullptr;
    if (faceMode >= 4) { shadeSlot = (int16_t)shadeCount3D++; shd = &shade3D[shadeSlot]; }
    d->shadeIdx = shadeSlot;
    d->vertexCount = nv;
    float zAvg = 0.0f;
    for (uint8_t k = 0; k < nv; k++) {
      const PlaneVert3D* p = pts[k];
      d->sx[k] = p->sx; d->sy[k] = p->sy;
      d->ru[k] = (float)planeUVQ3D(p->u, meanU) * p->iz;
      d->rv[k] = (float)planeUVQ3D(p->v, meanV) * p->iz;
      d->rz[k] = p->iz;
      d->color[k] = p->color;
      if (faceMode >= 5) {
        shd->wpos[k][0] = p->x * p->iz;
        shd->wpos[k][1] = p->y * p->iz;
      }
      zAvg += p->z;
    }
    planeFinishTri3D(st, d, shd, zAvg * invN, zLo, zHi, zLoP, zHiP, faceMode, hybC, lightMask);
    return;
  }

  uint8_t parts = (nv == 4) ? 2 : 1;
  for (uint8_t part = 0; part < parts; part++) {
    const PlaneVert3D* a = pts[0];
    const PlaneVert3D* b = pts[part == 0 ? 1 : 2];
    const PlaneVert3D* c = pts[part == 0 ? 2 : 3];
    float clipPos[4][3];
    uint32_t clipCol[4];
    int32_t clipU[4], clipV[4];
    uint8_t cc = clipTriangleNear3D(nearPlane, &a->x, &b->x, &c->x, a->color, b->color, c->color,
        planeUVQ3D(a->u, meanU), planeUVQ3D(a->v, meanV),
        planeUVQ3D(b->u, meanU), planeUVQ3D(b->v, meanV),
        planeUVQ3D(c->u, meanU), planeUVQ3D(c->v, meanV),
        clipPos, clipCol, clipU, clipV);
    if (cc < 3) continue;
    TriDraw3D* d = &drawList3D[drawCount3D++];
    int16_t shadeSlot = -1;
    Shade3D* shd = nullptr;
    if (faceMode >= 4) { shadeSlot = (int16_t)shadeCount3D++; shd = &shade3D[shadeSlot]; }
    d->shadeIdx = shadeSlot;
    d->vertexCount = cc;
    float zAvg = 0.0f;
    for (uint8_t k = 0; k < cc; k++) {
      float izc = fastRecip3D(clipPos[k][2]);
      projectClipPoint3D(clipPos[k], ctx->projScale * izc, ctx->vpCx, ctx->vpCy, &d->sx[k], &d->sy[k]);
      d->ru[k] = clipU[k] * izc;
      d->rv[k] = clipV[k] * izc;
      d->rz[k] = izc;
      d->color[k] = clipCol[k];
      if (faceMode >= 5) {
        shd->wpos[k][0] = clipPos[k][0] * izc;
        shd->wpos[k][1] = clipPos[k][1] * izc;
      }
      if (faceMode == 4) hybridQuadTerms3D(ctx, clipPos[k], st->tbas[0], hybC[k]);
      zAvg += clipPos[k][2];
    }
    planeFinishTri3D(st, d, shd, zAvg * ((cc == 3) ? 0.3333333f : 0.25f), zLo, zHi, zLoP, zHiP, faceMode, hybC, lightMask);
    if (drawCount3D >= w3dDrawCap3D) return;
  }
}

/*
 * Ground and cloud layers. The grid is centred on the camera's orthogonal
 * projection onto the plane, ring radii grow geometrically from the camera's own
 * height above the plane out to the far plane, and every ring uses the same
 * wedge count so neighbouring rings share their edges: no T-junction cracks
 * between detail levels. A ring is as wide as it is far out, which holds each
 * quad to a fixed fraction of its distance from the camera and keeps the vertex
 * count inside the budget the plane was created with.
 */
static void planePass3D(const XfFrameCtx3D* ctx, float* zLo, float* zHi, float* zLoP, float* zHiP) {
  static PlaneVert3D ringA[PLANE3D_WEDGES], ringB[PLANE3D_WEDGES];
  static PlaneVert3D hub;
  const float nearPlane = ctx->nearPlane;
  const float* basis = ctx->basis.m;
  const float step = 6.28318530718f / (float)PLANE3D_WEDGES;
  const float stepCos = cosf(step), stepSin = sinf(step);

  for (int16_t ei = 0; ei < ENTITY3D_LIMIT; ei++) {
    Entity3D* e = &entities3D[ei];
    if (!e->inUse || e->hidden || e->kind != ENTITY3D_KIND_PLANE || e->compIndex < 0) continue;
    const Plane3D* pl = &planes3D[e->compIndex];
    if (!pl->inUse) continue;
    const Texture3D* tex = nullptr;
    if (pl->textureIndex >= 0 && pl->textureIndex < TEXTURE3D_LIMIT &&
        textures3D[pl->textureIndex].inUse && textures3D[pl->textureIndex].pixels) {
      tex = &textures3D[pl->textureIndex];
    }

    float rot[9], epos[3];
    entityWorldTransform3D(ei, rot, epos, 0);
    Mat3 rotMat, basisMat, combined;
    memcpy(rotMat.m, rot, sizeof(rotMat.m));
    memcpy(basisMat.m, basis, sizeof(basisMat.m));
    mat3Mul3D(&basisMat, &rotMat, &combined);
    const float* c = combined.m;
    float ex = epos[0] - ctx->camX, ey = epos[1] - ctx->camY, ez = epos[2] - ctx->camZ;
    float ox = basis[0]*ex + basis[1]*ey + basis[2]*ez;
    float oy = basis[3]*ex + basis[4]*ey + basis[5]*ez;
    float oz = basis[6]*ex + basis[7]*ey + basis[8]*ez;
    const float nx = c[1], ny = c[4], nz = c[7]; // plane normal (local +y) in view space
    /* Plane-local camera position: (lu, lv) is the LOD centre and lh the height
     * above the plane, which is also the one-sided visibility test. */
    const float lh = -(c[1]*ox + c[4]*oy + c[7]*oz);
    if (lh <= 0.0f || lh > ctx->farPlane) continue;
    /* A view ray reaches the plane only where the normal leans away from it, and
     * the pyramid's extreme rays decide whether any ray does at all. */
    if (nz - fabsf(nx) * ctx->tanHalfX - fabsf(ny) * ctx->tanHalfY >= 0.0f) continue;
    const float lu = -(c[0]*ox + c[3]*oy + c[6]*oz);
    const float lv = -(c[2]*ox + c[5]*oy + c[8]*oz);

    const bool lit = pl->lit != 0;
    const int8_t sm = e->shading >= 0 ? e->shading : shadingMode3D;
    const Texture3D* normTex = nullptr;
    uint8_t pmode = tex ? (lit ? 2 : 3) : (lit ? 1 : 0);
    if (tex && lit && ctx->activeLightCount > 0 && sm >= SHADING3D_HYBRID) {
      normTex = matchedNormalTexture3D(pl->normalTextureIndex, tex);
      if (sm == SHADING3D_PERPIXEL) pmode = 5;
      else if (sm == SHADING3D_PERPIXEL_FP) pmode = 6;
      else if (sm == SHADING3D_HYBRID && normTex) pmode = 4;
    }
    PlaneFrame3D fr;
    fr.ctx = ctx;
    fr.c = c; fr.ox = ox; fr.oy = oy; fr.oz = oz;
    fr.nx = nx; fr.ny = ny; fr.nz = nz;
    float tileU = fabsf(e->sx), tileV = fabsf(e->sz);
    if (tileU < 1e-3f) tileU = 1e-3f;
    if (tileV < 1e-3f) tileV = 1e-3f;
    fr.invTileU = fastRecip3D(tileU);
    fr.invTileV = fastRecip3D(tileV);
    fr.projScale = ctx->projScale; fr.vpCx = ctx->vpCx; fr.vpCy = ctx->vpCy;
    fr.lit = lit && pmode < 4;
    fr.base[0] = e->color[0]; fr.base[1] = e->color[1]; fr.base[2] = e->color[2];
    fr.lightBase[0] = ctx->ambient[0] + emissiveLight3D(e->emissive[0], 0);
    fr.lightBase[1] = ctx->ambient[1] + emissiveLight3D(e->emissive[1], 0);
    fr.lightBase[2] = ctx->ambient[2] + emissiveLight3D(e->emissive[2], 0);

    PlaneStyle3D st;
    st.tex = tex;
    st.keyColor = pl->keyColor;
    /* A keyed quad has to land after the opaque geometry that shares its depth,
     * otherwise the gap fill paints over its transparent texels. */
    st.orderOff = pl->keyColor >= 0 ? -1 : e->order;
    st.mode = pmode;
    st.flatColor = 0;
    if (pmode >= 4) {
      st.normPix = normTex ? normTex->pixels : nullptr;
      st.tbas[0][0] = c[0]; st.tbas[0][1] = c[3]; st.tbas[0][2] = c[6];
      st.tbas[1][0] = c[2]; st.tbas[1][1] = c[5]; st.tbas[1][2] = c[8];
      st.tbas[2][0] = c[1]; st.tbas[2][1] = c[4]; st.tbas[2][2] = c[7];
      quantizeBasisQ10(st.tbas, st.tbasQ10);
      st.nrmQ10[0] = st.tbasQ10[2][0]; st.nrmQ10[1] = st.tbasQ10[2][1]; st.nrmQ10[2] = st.tbasQ10[2][2];
      for (int ch = 0; ch < 3; ch++)
        st.ambU8[ch] = (int16_t)clamp3DI((int32_t)(fr.lightBase[ch] * 255.0f + 0.5f), 0, 255);
      /* A quad with no light in range downgrades to mode 3 per quad, which
       * paints flatColor: it must carry the ambient term the pixel would have. */
      st.flatColor = ((uint32_t)clamp3DI((int32_t)(fr.lightBase[0] * fr.base[0] + 0.5f), 0, 255) << 16)
                   | ((uint32_t)clamp3DI((int32_t)(fr.lightBase[1] * fr.base[1] + 0.5f), 0, 255) << 8)
                   | (uint32_t)clamp3DI((int32_t)(fr.lightBase[2] * fr.base[2] + 0.5f), 0, 255);
    }
    if (!lit) {
      float lr = fr.lightBase[0], lg = fr.lightBase[1], lb = fr.lightBase[2];
      if (lr > 1.0f) lr = 1.0f; if (lg > 1.0f) lg = 1.0f; if (lb > 1.0f) lb = 1.0f;
      st.flatColor = ((uint32_t)clamp3DI((int32_t)(lr * fr.base[0] + 0.5f), 0, 255) << 16)
                   | ((uint32_t)clamp3DI((int32_t)(lg * fr.base[1] + 0.5f), 0, 255) << 8)
                   | (uint32_t)clamp3DI((int32_t)(lb * fr.base[2] + 0.5f), 0, 255);
    }

    /* Per-pixel light/normal sampling is tessellation-invariant on a flat
     * plane, so the rings only buy smooth vertex-light interpolation the
     * gouraud modes need: collapse to the near fan + ONE quad band to the
     * outer radius — the same ground disk, 1/16th the submits. The band must
     * NOT fan from the hub vertex: the hub sits at view-z ~ 0, its 1/z is
     * degenerate, and long faces through it shade the whole ground wrong
     * (host parity caught exactly that). Keyed planes keep the full rings so
     * their per-face depth still interleaves with scene geometry in the
     * shared sort; lit untextured planes keep them for per-vertex light. */
    const int8_t rings3D = ((sm == SHADING3D_PERPIXEL || sm == SHADING3D_PERPIXEL_FP) &&
                            pl->keyColor < 0 &&
                            (pmode != 1 || ctx->activeLightCount == 0))
                           ? 1 : pl->rings;

    const float r0 = (lh > nearPlane ? lh : nearPlane) * 0.5f;
    const float ratio = powf(ctx->farPlane * fastRecip3D(r0), 1.0f / (float)rings3D);
    /* Wedge 0 points along the camera's forward direction projected onto the
     * plane, so the finest quads sit in front of the camera; stepping the
     * direction by a fixed rotation costs no trig per vertex and needs no table. */
    float startU = c[6], startV = c[8];
    float dl = sqrtf(startU*startU + startV*startV);
    if (dl < 1e-4f) { startU = 1.0f; startV = 0.0f; }
    else { startU *= fastRecip3D(dl); startV *= fastRecip3D(dl); }

    planeBuildVert3D(&fr, lu, lv, &hub);
    PlaneVert3D* prev = ringA;
    PlaneVert3D* cur = ringB;
    float r = r0;
    for (int32_t k = 0; k <= rings3D; k++) {
      if (drawCount3D >= w3dDrawCap3D) return;
      float du = startU, dv = startV;   // reset so every ring uses identical wedges
      for (int32_t j = 0; j < PLANE3D_WEDGES; j++) {
        planeBuildVert3D(&fr, lu + r*du, lv + r*dv, &cur[j]);
        float nu = du * stepCos - dv * stepSin;
        dv = du * stepSin + dv * stepCos;
        du = nu;
      }
      for (int32_t j = 0; j < PLANE3D_WEDGES; j++) {
        int32_t jn = (j + 1) & (PLANE3D_WEDGES - 1);
        if (k == 0) planeFace3D(ctx, &st, &hub, &cur[jn], &cur[j], nullptr, zLo, zHi, zLoP, zHiP);
        else planeFace3D(ctx, &st, &prev[j], &prev[jn], &cur[jn], &cur[j], zLo, zHi, zLoP, zHiP);
      }
      PlaneVert3D* swap = prev; prev = cur; cur = swap;
      r *= ratio;
    }
  }
}

/* Row span of a tri in screen rows, clamped like rasterTriPart3D's band clamp
 * (ceil of the top vertex, floor of the bottom vertex, viewport edges) so a
 * tri lands in a chain exactly when some part of it can paint a row of that
 * strip; the raster entry re-checks per part, so over-inclusion is harmless. */
static inline bool triStripRows3D(const TriDraw3D* d, int32_t* row0, int32_t* row1) {
  int32_t ymin = d->sy[0], ymax = d->sy[0];
  for (uint8_t k = 1; k < d->vertexCount; k++) {
    if (d->sy[k] < ymin) ymin = d->sy[k];
    if (d->sy[k] > ymax) ymax = d->sy[k];
  }
  *row0 = (ymin + 255) >> 8;
  if (*row0 < vpT3D) *row0 = vpT3D;
  *row1 = ymax >> 8;
  if (*row1 >= vpB3D) *row1 = vpB3D - 1;
  return *row0 <= *row1;
}

/* (b)2: ONE insert body for both cores — the bucket math is the old sequential
 * walk verbatim (same clamps, same orderOff sub-banding), so a split frame
 * sorts into exactly the buckets a serial frame would. Each core inserts
 * through its own heads + used bitmap (no shared word, no atomics); the merge
 * is a post-done bitmap OR plus the two-head chain walk. Within a bucket the
 * two chains sit at the same depth, so their relative order is the same
 * freedom the within-chain insertion order always had (opaque, z-tested). */
static void bucketInsertDraw3D(int32_t i, int16_t* heads, uint32_t* used, const W3dBucketParams3D* p) {
  TriDraw3D* d = &drawList3D[i];
  int32_t bucket;
  if (d->zBand && d->keyColor < 0) {
    if (p->planeBandScale > 0.0f) {
      bucket = BUCKET3D_COUNT - 1 - (int32_t)((d->zKey - p->zLoP) * p->planeBandScale);
      if (bucket < SCENE_BAND3D) bucket = SCENE_BAND3D;
      else if (bucket >= BUCKET3D_COUNT) bucket = BUCKET3D_COUNT - 1;
    } else {
      bucket = SCENE_BAND3D;
    }
  } else {
    bucket = (int32_t)((d->zKey - p->zLo) * p->bucketScale) + (int32_t)d->orderOff * 32;
    if (bucket < 0) bucket = 0;
    else if (bucket >= SCENE_BAND3D) bucket = SCENE_BAND3D - 1;
  }
  d->next = heads[bucket];
  heads[bucket] = (int16_t)i;
  used[bucket >> 5] |= 1u << (bucket & 31);
}

static void w3dXfTaskLoop3D(void*) {
  for (;;) {
    xSemaphoreTake(w3dXfStart3D, portMAX_DELAY);
    const int64_t busyT0 = esp_timer_get_time();
    uint64_t culled[2] = {0, 0};
    int32_t verts = 0;
    bool failed3D = false;
    int16_t ei;
    /* Face-tail split: each claimed entity is face-passed right after its xf
     * — the scratch slice is hot in this core's cache, and the upper arena
     * half belongs to this core alone, so no append races and the core-0
     * tail (face-passing the helper's entities while this core idles) is
     * gone. zLo/zHi and the slot counts stay task-local and ride the result
     * struct past the done semaphore. */
    float zLo = 1e30f, zHi = -1e30f;
    int32_t hDraws = 0, hShades = 0;
    FaceOut3D out = {&hDraws, drawList3D + W3D_DRAW_HALF3D, W3D_DRAW_HALF3D,
                     &hShades, shade3D + W3D_DRAW_HALF3D, W3D_DRAW_HALF3D};
    while (xQueueReceive(w3dXfQueue3D, &ei, 0) == pdTRUE) {
      Mesh3D* m = &meshes3D[entities3D[ei].meshIndex];
      ViewVertex3D* sc = w3dXfScratch3D[ei];
      // Core 1's vtx write-back may still sit in its private cache; drop the
      // stale copy before streaming from PSRAM.
      if (m->vtx && !xfCacheInvalidate3D(m->vtx, meshVtxSpan3D(m->vertexCount), "helper vtx M2C")) { failed3D = true; break; }
      uint32_t n = xfEntityPass3D(ei, &w3dXfCtx3D, culled, sc);
      verts += (int32_t)n;
      if (n && !xfCacheFlush3D(sc, viewVertsSpan3D(m->vertexCount), "helper scratch C2M")) { failed3D = true; break; } // leave the rest to core 1
      if (culled[ei >> 6] & (1ULL << (ei & 63))) continue;
      // faces/uvQ are PSRAM the game core wrote at load/reload; drop this
      // core's stale copies so the face pass streams the flushed data (the
      // split setup flushes them C2M while facesDirty is set).
      if (m->faces && m->faceCount &&
          !xfCacheInvalidate3D(rpFloor64_3D(m->faces), rpPad64_3D(m->faces, (size_t)m->faceCount * sizeof(Face3D)), "helper faces M2C")) { failed3D = true; break; }
      if (m->uvQ &&
          !xfCacheInvalidate3D(rpFloor64_3D(m->uvQ), rpPad64_3D(m->uvQ, (size_t)m->vertexCount * 2 * sizeof(int32_t)), "helper uvQ M2C")) { failed3D = true; break; }
      faceEntityPass3D(ei, &w3dXfCtx3D, sc, &zLo, &zHi, &out);
    }
    /* (b)2: strip counts ride the face tail while sy[] is cache-hot here —
     * they need no frame z range, so they predate the bucket params. */
    if (!failed3D) {
      memset(w3dXfHelperStripCnt3D, 0, sizeof(w3dXfHelperStripCnt3D));
      for (int32_t i = W3D_DRAW_HALF3D; i < W3D_DRAW_HALF3D + hDraws; i++) {
        int32_t row0, row1;
        if (triStripRows3D(&drawList3D[i], &row0, &row1)) {
          for (int32_t s = row0 / H_STRIP3D, sEnd = row1 / H_STRIP3D; s <= sEnd; s++) {
            w3dXfHelperStripCnt3D[s]++;
          }
        }
      }
    }
    /* Phase-1 publish: the depth range + failure flag the game core folds
     * into the bucket params; the facesReady give orders its read. */
    w3dXfHelperRes3D.verts = verts;
    w3dXfHelperRes3D.culledLo = culled[0];
    w3dXfHelperRes3D.culledHi = culled[1];
    w3dXfHelperRes3D.failed = failed3D ? 1 : 0;
    w3dXfHelperRes3D.draws = failed3D ? 0 : hDraws;
    w3dXfHelperRes3D.shades = failed3D ? 0 : hShades;
    w3dXfHelperRes3D.zLo = zLo;
    w3dXfHelperRes3D.zHi = zHi;
    xSemaphoreGive(w3dXfFacesReady3D);
    /* The game core has now published the frame's bucket params (final merged
     * zLo/zHi + scales) and started its own half's inserts; this core runs the
     * other half against the same params, in parallel with it. */
    xSemaphoreTake(w3dXfBucketGo3D, portMAX_DELAY);
    if (!failed3D) {
      memset(bucketHeadsHelper3D, 0xFF, sizeof(int16_t) * BUCKET3D_COUNT);
      memset(bucketUsedHelper3D, 0, sizeof(bucketUsedHelper3D));
      for (int32_t i = W3D_DRAW_HALF3D; i < W3D_DRAW_HALF3D + hDraws; i++) {
        bucketInsertDraw3D(i, bucketHeadsHelper3D, bucketUsedHelper3D, &w3dXfParams3D);
      }
      /* One C2M pass covers the face-pass writes AND the insert's next links
       * (same lines); the done give below orders the game core's M2C legs,
       * and the rp task shares this core's cache so it needs no leg. On
       * failure the counts republish as failed: the half stays unreferenced
       * and the game core skips the helper's entities, the same degradation
       * as a failed xf drain. */
      if (hDraws && !xfCacheFlush3D(drawList3D + W3D_DRAW_HALF3D, (size_t)hDraws * sizeof(TriDraw3D), "helper draws C2M")) failed3D = true;
      if (hShades && !xfCacheFlush3D(shade3D + W3D_DRAW_HALF3D, (size_t)hShades * sizeof(Shade3D), "helper shades C2M")) failed3D = true;
    }
    w3dXfHelperRes3D.failed = failed3D ? 1 : 0;
    w3dXfHelperRes3D.draws = failed3D ? 0 : hDraws;
    w3dXfHelperRes3D.shades = failed3D ? 0 : hShades;
    w3dXfHelperRes3D.busyUs = (int32_t)(esp_timer_get_time() - busyT0);
    xSemaphoreGive(w3dXfDone3D);
  }
}

// Created on the first split frame so single-core builds pay nothing.
static bool w3dSplitReady3D() {
  if (w3dXfTask3DHandle) return true;
  if (w3dSplitTried3D) return false;
  w3dSplitTried3D = true;
  w3dXfStart3D = xSemaphoreCreateBinary();
  w3dXfDone3D = xSemaphoreCreateBinary();
  w3dXfFacesReady3D = xSemaphoreCreateBinary();
  w3dXfBucketGo3D = xSemaphoreCreateBinary();
  w3dXfQueue3D = xQueueCreate(ENTITY3D_LIMIT, sizeof(int16_t));
  if (!w3dXfStart3D || !w3dXfDone3D || !w3dXfFacesReady3D || !w3dXfBucketGo3D || !w3dXfQueue3D) {
    Serial.println("engine3d split: semaphore/queue creation failed");
    return false;
  }
  if (xTaskCreatePinnedToCore(w3dXfTaskLoop3D, "w3dxf", 6144, nullptr, 1,
                              &w3dXfTask3DHandle, 0) != pdPASS) {
    w3dXfTask3DHandle = nullptr;
    Serial.println("engine3d split: helper task creation failed");
    return false;
  }
  return true;
}

void setWorld3DSplitXf3D(bool enabled) {
  w3dSplitXf3D = enabled;
}

/* Reverse chains (insertion order, the early-Z near->far opaque walk) and the
 * per-strip painter chains in ONE chase walk over the bucket chains. The old
 * split (rev walk + count walk + fill walk) paid the PSRAM pointer-chase cost
 * three times per frame; strip counts arrive from the bucket passes in
 * updateWorld3D (this core's walk + the helper's published counts). Fill
 * order = walk order = buckets far->near, within-bucket the game core's chain
 * then the helper's ((b)2; both at the same depth, so their relative order is
 * the same freedom insertion order always had) — chain contents match the old
 * pass-2 entry for entry on sequential frames, and the per-bucket nextRev
 * assignment sequence is unchanged. */
static void buildRevAndStripChains3D() {
  stripChainsReady3D = false;
  uint32_t total3D = 0;
  for (int32_t s = 0; s < STRIP3D_COUNT; s++) total3D += stripChainCnt3D[s];
  perf3D.pairs = total3D;
  const bool chainsOk3D = stripChain3D != nullptr &&
                          total3D <= (uint32_t)WORLD3D_MAX_TRIANGLES * STRIP3D_COUNT;
  if (chainsOk3D) {
    uint32_t off3D = 0;
    for (int32_t s = 0; s < STRIP3D_COUNT; s++) {
      const uint32_t cnt3D = stripChainCnt3D[s];
      stripChainOff3D[s] = off3D;
      stripChainCnt3D[s] = off3D;  // cursor seeds at the offset, ends at the end offset
      off3D += cnt3D;
    }
  }
  for (int32_t w = BUCKET3D_COUNT / 32 - 1; w >= 0; w--) {
    uint32_t bits = bucketUsed3D[w];
    while (bits) {
      const int32_t msb = 31 - __builtin_clz(bits);
      const int32_t b = (w << 5) + msb;
      bits &= ~(1u << msb);
      int16_t revHead = -1;
      /* Two-head walk (b)2: the game core's chain, then the helper's — the
       * helper bitmap was OR-merged into bucketUsed3D post-done, so its
       * buckets land here too. w3dHelperChainsLive3D gates the second array:
       * on sequential/degraded frames it stays null and the helper's stale
       * contents are never referenced (nothing has to clear them). */
      const int16_t* headSets3D[2] = {bucketHeads3D,
                                      w3dHelperChainsLive3D ? bucketHeadsHelper3D : nullptr};
      for (int32_t h = 0; h < 2; h++) {
        const int16_t* heads3D = headSets3D[h];
        if (!heads3D) continue;
        int16_t idx = heads3D[b];
        while (idx >= 0) {
          drawList3D[idx].nextRev = revHead;
          revHead = idx;
          if (chainsOk3D) {
            int32_t row0, row1;
            if (triStripRows3D(&drawList3D[idx], &row0, &row1)) {
              for (int32_t s = row0 / H_STRIP3D, sEnd = row1 / H_STRIP3D; s <= sEnd; s++) {
                stripChain3D[stripChainCnt3D[s]++] = (uint16_t)idx;
              }
            }
          }
          idx = drawList3D[idx].next;
        }
      }
      bucketRevHeads3D[b] = revHead;
    }
  }
  stripChainsReady3D = chainsOk3D;
}

void updateWorld3D() {
  if (!ensureWorld3D()) return;
  int64_t perfT0 = perf3DEnabled ? esp_timer_get_time() : 0;
  int64_t perfSub3D = perfT0;
  drawCount3D = 0;
  shadeCount3D = 0;
  w3dHelperChainsLive3D = false;
  int16_t camEnt = -1;
  for (int16_t i = 0; i < ENTITY3D_LIMIT; i++) {
    if (entities3D[i].inUse && !entities3D[i].hidden &&
        entities3D[i].kind == ENTITY3D_KIND_CAMERA && entities3D[i].compIndex >= 0) {
      camEnt = i;
      break;
    }
  }
  if (camEnt < 0) return;
  Camera3D* cam = &cameras3D[entities3D[camEnt].compIndex];
  if (cam->nearPlane < 0.01f) cam->nearPlane = 0.01f;
  if (cam->farPlane <= cam->nearPlane) cam->farPlane = cam->nearPlane + 100.0f;
  if (cam->zoom < 0.01f) cam->zoom = 0.01f;
  resolveViewport3D(SCREEN_WIDTH, SCREEN_HEIGHT);
  float screenH = (float)SCREEN_HEIGHT;
  // Projection scale stays tied to the full display height, so a viewport of
  // unchanged size just shifts the image; the frustum window is the viewport's
  // angular extent at this scale.
  float projScale = cam->zoom * screenH * PROJ3D_FACTOR;
  float tanHalfX = (vpR3D - vpL3D) * 0.5f / projScale;
  float tanHalfY = (vpB3D - vpT3D) * 0.5f / projScale;

  float camWrot[9], camWpos[3];
  entityWorldTransform3D(camEnt, camWrot, camWpos, 0);
  Mat3 camRot, basis;
  memcpy(camRot.m, camWrot, sizeof(camRot.m));
  mat3Transpose3D(&camRot, &basis); // rows are the camera axes in world space

  int8_t activeLights[LIGHT3D_LIMIT];
  int activeLightCount = 0;
  for (int16_t ei = 0; ei < ENTITY3D_LIMIT && activeLightCount < LIGHT3D_LIMIT; ei++) {
    Entity3D* le = &entities3D[ei];
    if (!le->inUse || le->hidden || le->kind != ENTITY3D_KIND_LIGHT || le->compIndex < 0) continue;
    Light3D* l = &lights3D[le->compIndex];
    float wrot[9], wpos[3];
    entityWorldTransform3D(ei, wrot, wpos, 0); // beam aim comes from the entity's local +z axis
    float lx = wpos[0] - camWpos[0], ly = wpos[1] - camWpos[1], lz = wpos[2] - camWpos[2];
    l->vx = basis.m[0]*lx + basis.m[1]*ly + basis.m[2]*lz;
    l->vy = basis.m[3]*lx + basis.m[4]*ly + basis.m[5]*lz;
    l->vz = basis.m[6]*lx + basis.m[7]*ly + basis.m[8]*lz;
    l->bx = basis.m[0]*wrot[2] + basis.m[1]*wrot[5] + basis.m[2]*wrot[8];
    l->by = basis.m[3]*wrot[2] + basis.m[4]*wrot[5] + basis.m[5]*wrot[8];
    l->bz = basis.m[6]*wrot[2] + basis.m[7]*wrot[5] + basis.m[8]*wrot[8];
    l->tx = -l->bx;
    l->ty = -l->by;
    l->tz = -l->bz;
    if (l->r + l->g + l->b <= 0.001f) continue;
    activeLights[activeLightCount++] = le->compIndex;
    l->rQ = (int32_t)(l->r * 255.0f + 0.5f); if (l->rQ > 255) l->rQ = 255;
    l->gQ = (int32_t)(l->g * 255.0f + 0.5f); if (l->gQ > 255) l->gQ = 255;
    l->bQ = (int32_t)(l->b * 255.0f + 0.5f); if (l->bQ > 255) l->bQ = 255;
    l->vxQ5 = w3dClampQ5(l->vx);
    l->vyQ5 = w3dClampQ5(l->vy);
    l->vzQ5 = w3dClampQ5(l->vz);
    int32_t rq5 = (l->range > 0.0f) ? (int32_t)(l->range * 32.0f + 0.5f) : W3D_PIX_RANGE_Q5 + 1;
    if (rq5 > W3D_PIX_RANGE_Q5) rq5 = W3D_PIX_RANGE_Q5;
    if (rq5 < 1) rq5 = 1;
    l->rangeQ5 = rq5;
    l->rangeSqQ10 = rq5 * rq5;
    l->invRangeQ15 = (1048576 + (rq5 >> 1)) / rq5; // round(2^20 / rangeQ5) == round(2^15 / range)
    l->bwxQ10 = w3dQ10(l->bx);
    l->bwyQ10 = w3dQ10(l->by);
    l->bwzQ10 = w3dQ10(l->bz);
    l->cosInnerQ10 = w3dQ10(l->cosInner);
    l->cosOuterQ10 = w3dQ10(l->cosOuter);
    float cidf = l->cosInvDelta;
    if (!(cidf < 32.0f)) cidf = 32.0f; // also maps inf/nan (degenerate cone)
    l->cosInvDeltaQ10 = (int32_t)(cidf * 1024.0f + 0.5f);
  }
  bool dynamicLighting = activeLightCount > 0;

  memset(bucketHeads3D, 0xFF, sizeof(int16_t) * BUCKET3D_COUNT);
  memset(bucketRevHeads3D, 0xFF, sizeof(int16_t) * BUCKET3D_COUNT);
  memset(bucketUsed3D, 0, sizeof(bucketUsed3D));
  // Buckets span the actually-drawn depth range, not near..far: with a large
  // farPlane the bucket width exceeds the gap between adjacent surfaces and
  // small view rotations flip draw order (flicker).
  float zLo = 1e30f, zHi = -1e30f;
  float zLoP = 1e30f, zHiP = -1e30f;   // depth range of unkeyed plane quads (see PLANE_BAND_SIZE)

  XfFrameCtx3D* ctx = &w3dXfCtx3D;
  memcpy(ctx->basis.m, basis.m, sizeof(ctx->basis.m));
  ctx->camX = camWpos[0]; ctx->camY = camWpos[1]; ctx->camZ = camWpos[2];
  ctx->nearPlane = cam->nearPlane; ctx->farPlane = cam->farPlane;
  ctx->projScale = projScale; ctx->vpCx = vpCx3D; ctx->vpCy = vpCy3D;
  ctx->tanHalfX = tanHalfX; ctx->tanHalfY = tanHalfY;
  ctx->ambient[0] = ambient3D[0]; ctx->ambient[1] = ambient3D[1]; ctx->ambient[2] = ambient3D[2];
  memcpy(ctx->activeLights, activeLights, sizeof(activeLights));
  ctx->activeLightCount = (int8_t)activeLightCount;
  ctx->dynamicLighting = dynamicLighting;

  uint64_t xfCulled3D[2] = {0, 0};
  uint64_t xfClaimed3D[2] = {0, 0};
  static int16_t xfQueued3D[ENTITY3D_LIMIT];
  int16_t xfQueuedCount3D = 0;
  int32_t xfVerts3D = 0;
  bool splitXf3D = false;

  if (perf3DEnabled) perfSub3D = esp_timer_get_time();

  if (w3dSplitXf3D && w3dSplitReady3D()) {
    // Longest mesh first: both cores start on the big jobs and the tail of
    // small meshes absorbs the imbalance. Culling stays inside the passes so
    // both cores decide alike.
    for (int16_t ei = 0; ei < ENTITY3D_LIMIT; ei++) {
      Entity3D* e = &entities3D[ei];
      if (!e->inUse || e->hidden) continue;
      if (e->meshIndex < 0 || e->meshIndex >= MESH3D_LIMIT || !meshes3D[e->meshIndex].inUse) continue;
      uint16_t vc = meshes3D[e->meshIndex].vertexCount;
      int16_t pos = xfQueuedCount3D++;
      while (pos > 0 &&
             meshes3D[entities3D[xfQueued3D[pos - 1]].meshIndex].vertexCount < vc) {
        xfQueued3D[pos] = xfQueued3D[pos - 1];
        pos--;
      }
      xfQueued3D[pos] = ei;
    }
    /* Each instance past the first gets its own pooled slice because the split
     * xf transforms every instance before any face pass reads scratch; when
     * the pool cannot cover the scene this frame runs sequentially instead
     * (interleaved xf/face is safe with shared scratch). */
    static int8_t instSeen3D[MESH3D_LIMIT];
    size_t poolVerts = 0;
    memset(instSeen3D, 0, sizeof(instSeen3D));
    for (int16_t qi = 0; qi < xfQueuedCount3D; qi++) {
      Mesh3D* m = &meshes3D[entities3D[xfQueued3D[qi]].meshIndex];
      if (instSeen3D[m - meshes3D]++) poolVerts += (m->vertexCount + 1) & ~1;
    }
    bool poolOk = poolVerts <= w3dXfPoolVerts3D;
    if (!poolOk && poolVerts <= W3D_XF_POOL_MAX_VERTS) {
      heap_caps_free(w3dXfPool3D);
      w3dXfPool3D = (ViewVertex3D*)allocLeg64((size_t)poolVerts * sizeof(ViewVertex3D), MALLOC_CAP_SPIRAM);
      w3dXfPoolVerts3D = w3dXfPool3D ? poolVerts : 0;
      poolOk = w3dXfPool3D != nullptr;
    }
    if (poolOk) {
      size_t poolOff = 0;
      memset(instSeen3D, 0, sizeof(instSeen3D));
      for (int16_t qi = 0; qi < xfQueuedCount3D; qi++) {
        int16_t ei = xfQueued3D[qi];
        Mesh3D* m = &meshes3D[entities3D[ei].meshIndex];
        if (instSeen3D[m - meshes3D]++) {
          w3dXfScratch3D[ei] = w3dXfPool3D + poolOff;
          poolOff += (m->vertexCount + 1) & ~1;
        } else {
          w3dXfScratch3D[ei] = m->vs;
        }
      }
      bool synced = true;  // the shared statics need no leg; vtx and scratch do
      for (int16_t qi = 0; synced && qi < xfQueuedCount3D; qi++) {
        Mesh3D* m = &meshes3D[entities3D[xfQueued3D[qi]].meshIndex];
        synced = m->vtx && m->vertexCount
          ? xfCacheFlush3D(m->vtx, meshVtxSpan3D(m->vertexCount), "vtx C2M")
          : true;
        // The helper face-passes faces/uvQ from its own core: push this
        // core's load/reload writes out once (facesDirty) so its PSRAM reads
        // see them; the flag stays set until the flush succeeds.
        if (synced && m->facesDirty) {
          bool ok = !m->faces || !m->faceCount ||
                    xfCacheFlush3D(m->faces, (size_t)m->faceCount * sizeof(Face3D), "faces C2M");
          if (ok && m->uvQ && m->vertexCount)
            ok = xfCacheFlush3D(m->uvQ, (size_t)m->vertexCount * 2 * sizeof(int32_t), "uvQ C2M");
          if (ok) m->facesDirty = false;
          else synced = false;  // retry next split frame
        }
      }
      // Whichever core claims a slice, core 1's previous-frame copies must be
      // gone from its cache before the helper writes them. Invalidate only.
      for (int16_t qi = 0; synced && qi < xfQueuedCount3D; qi++) {
        int16_t ei = xfQueued3D[qi];
        Mesh3D* m = &meshes3D[entities3D[ei].meshIndex];
        synced = w3dXfScratch3D[ei] && m->vertexCount
          ? xfCacheInvalidate3D(w3dXfScratch3D[ei], viewVertsSpan3D(m->vertexCount), "scratch M2C")
          : true;
      }
      if (synced && xQueueReset(w3dXfQueue3D) == pdTRUE) {
        for (int16_t qi = 0; qi < xfQueuedCount3D; qi++)
          if (xQueueSend(w3dXfQueue3D, &xfQueued3D[qi], 0) != pdTRUE) { synced = false; break; }
        if (synced) synced = (xSemaphoreGive(w3dXfStart3D) == pdTRUE);
      }
      if (!synced) w3dSplitXf3D = false; // drop permanently to the single-core path
      splitXf3D = synced;
    }
  }

  // Split frames append into the game-core half only; the sequential path
  // (and host builds, where the helper task never runs) keeps the full arena.
  w3dDrawCap3D = splitXf3D ? W3D_DRAW_HALF3D : WORLD3D_MAX_TRIANGLES;
  FaceOut3D gameOut = {&drawCount3D, drawList3D, w3dDrawCap3D,
                       &shadeCount3D, shade3D, 0};
  int32_t helperDraws3D = 0;
  int32_t helperVerts3D = 0;
  int32_t drainUs3D = 0;

  bool splitResOk3D = false;
  int32_t faceSplitUs3D = 0;
  if (splitXf3D) {
    const int64_t drainT0 = esp_timer_get_time();
    int16_t ei;
    while (xQueueReceive(w3dXfQueue3D, &ei, 0) == pdTRUE) {
      xfClaimed3D[ei >> 6] |= 1ULL << (ei & 63);
      xfVerts3D += (int32_t)xfEntityPass3D(ei, ctx, xfCulled3D, w3dXfScratch3D[ei]);
    }
    drainUs3D = (int32_t)(esp_timer_get_time() - drainT0);
    /* Face-pass the entities this core claimed while the helper still runs:
     * their scratch was written by this core and is final, so core 1 stays
     * busy through the facesReady wait instead of idling on core 0's slowness. */
    {
      const int64_t faceT0 = perf3DEnabled ? esp_timer_get_time() : 0;
      for (int16_t ei2 = 0; ei2 < ENTITY3D_LIMIT; ei2++) {
        if (!(xfClaimed3D[ei2 >> 6] & (1ULL << (ei2 & 63)))) continue;
        if (xfCulled3D[ei2 >> 6] & (1ULL << (ei2 & 63))) continue;
        faceEntityPass3D(ei2, ctx, w3dXfScratch3D[ei2], &zLo, &zHi, &gameOut);
      }
      if (perf3DEnabled) faceSplitUs3D = (int32_t)(esp_timer_get_time() - faceT0);
    }
    /* (b)2: the helper publishes its depth range + failure flag here, then
     * waits for the bucket-params give instead of the frame's done — its
     * bucket insert now runs parallel to this core's own insert below. The
     * merge stays here because the bucket params need the full z range. */
    xSemaphoreTake(w3dXfFacesReady3D, portMAX_DELAY);
    // Internal DRAM is shared directly; the semaphore orders the read.
    splitResOk3D = (w3dXfHelperRes3D.failed == 0);
    if (splitResOk3D) {
      helperVerts3D = w3dXfHelperRes3D.verts;
      xfCulled3D[0] |= w3dXfHelperRes3D.culledLo;
      xfCulled3D[1] |= w3dXfHelperRes3D.culledHi;
      xfVerts3D += helperVerts3D;
      if (w3dXfHelperRes3D.zLo < zLo) zLo = w3dXfHelperRes3D.zLo;
      if (w3dXfHelperRes3D.zHi > zHi) zHi = w3dXfHelperRes3D.zHi;
    } else {
      w3dSplitXf3D = false;
    }
    if (perf3DEnabled) {
      perf3D.vertsTransformed += xfVerts3D;
      perf3D.xfUs += (int32_t)(esp_timer_get_time() - perfSub3D) - faceSplitUs3D;
      perfSub3D = esp_timer_get_time();
    }
  } else {
    // Sequential fallback keeps the original fused order: xf and face
    // interleave per entity, where shared mesh scratch is safe.
    for (int16_t ei = 0; ei < ENTITY3D_LIMIT; ei++) {
      Entity3D* e = &entities3D[ei];
      if (!e->inUse || e->hidden) continue;
      if (e->meshIndex < 0 || e->meshIndex >= MESH3D_LIMIT || !meshes3D[e->meshIndex].inUse) continue;
      ViewVertex3D* vs = meshes3D[e->meshIndex].vs;
      if (perf3DEnabled) perfSub3D = esp_timer_get_time();
      uint32_t n = xfEntityPass3D(ei, ctx, xfCulled3D, vs);
      if (perf3DEnabled) {
        perf3D.vertsTransformed += (int32_t)n;
        perf3D.xfUs += (int32_t)(esp_timer_get_time() - perfSub3D);
        perfSub3D = esp_timer_get_time();
      }
      if (xfCulled3D[ei >> 6] & (1ULL << (ei & 63))) continue;
      faceEntityPass3D(ei, ctx, vs, &zLo, &zHi, &gameOut);
      if (perf3DEnabled) {
        perf3D.faceUs += (int32_t)(esp_timer_get_time() - perfSub3D);
        perfSub3D = esp_timer_get_time();
      }
    }
  }

  if (splitXf3D) {
    // Success: the helper face-passed its own claims into the upper half —
    // nothing unclaimed remains. Failure (or a failed post-done invalidate):
    // helper-owned scratch is untrusted and its half unreferenced, so its
    // entities are skipped this frame — the same degradation as before the
    // face-tail split.
    if (perf3DEnabled) {
      perf3D.faceUs += faceSplitUs3D;
      perf3D.faceUs += (int32_t)(esp_timer_get_time() - perfSub3D);
      perfSub3D = esp_timer_get_time();
    }
  }

  int64_t bpT0 = perf3DEnabled ? esp_timer_get_time() : 0;
  billboardPass3D(ctx, &zLo, &zHi);
  if (perf3DEnabled) {
    perf3D.billboardUs += (int32_t)(esp_timer_get_time() - bpT0);
    bpT0 = esp_timer_get_time();
  }
  planePass3D(ctx, &zLo, &zHi, &zLoP, &zHiP);
  if (perf3DEnabled) {
    perf3D.planeUs += (int32_t)(esp_timer_get_time() - bpT0);
    bpT0 = esp_timer_get_time();
  }

  float span = zHi - zLo;
  if (span < 1e-4f) span = 1e-4f;
  float bucketScale = 4095.0f * fastRecip3D(span);
  /* Unkeyed plane quads are an infinite ground/cloud layer: their own depth
   * average can be nearer than a scene object that stands on them, so a shared
   * depth sort lets a far ring paint over that object. The draw walk visits
   * buckets high -> low (far first), so they get the reserved HIGH bucket band:
   * planes are painted before every opaque quad, and the opaque quads sort among
   * themselves in the low band. Keyed planes keep the shared sort: they must
   * composite at their depth with the geometry behind them. */
  float planeBandScale = (zHiP > zLoP) ? (float)(PLANE_BAND_SIZE - 1) * fastRecip3D(zHiP - zLoP) : 0.0f;
  /* (b)2: one params struct serves both roles — the hand-off copy the helper
   * inserts its half with (same math, own heads + bitmap) and the local copy
   * this core's walk uses. Filling it unconditionally keeps the sequential
   * path bit-identical to the old inline walk. */
  w3dXfParams3D.zLo = zLo;
  w3dXfParams3D.bucketScale = bucketScale;
  w3dXfParams3D.zLoP = zLoP;
  w3dXfParams3D.planeBandScale = planeBandScale;
  if (splitXf3D) xSemaphoreGive(w3dXfBucketGo3D);
  memset(stripChainCnt3D, 0, sizeof(stripChainCnt3D));
  /* This core's draws only: on split frames the helper bucket-inserts its own
   * half in parallel (the two arena halves never share a bucket word); the
   * gap between the halves is never referenced, so the walks compose exactly
   * as the old two-range walk did. */
  for (int32_t i = 0; i < drawCount3D; i++) {
    bucketInsertDraw3D(i, bucketHeads3D, bucketUsed3D, &w3dXfParams3D);
    // Strip counts ride this pass: the sy[] reads stay cache-warm here, so
    // the chain walk below is the frame's only PSRAM pointer chase.
    int32_t row0, row1;
    if (triStripRows3D(&drawList3D[i], &row0, &row1)) {
      for (int32_t s = row0 / H_STRIP3D, sEnd = row1 / H_STRIP3D; s <= sEnd; s++) {
        stripChainCnt3D[s]++;
      }
    }
  }
  if (splitXf3D) {
    /* (b)2 phase 2: the helper's inserts + C2M legs are done-ordered. Its
     * head array was flushed by its own core before the give — drop this
     * core's clean copies and refetch. The helper republishes .failed if its
     * insert phase failed, so this re-read covers both failure windows. A
     * failed leg degrades like a failed helper: its entities are skipped this
     * frame (the half stays unreferenced) and the split drops permanently. */
    xSemaphoreTake(w3dXfDone3D, portMAX_DELAY);
    bool helperUsable3D = (w3dXfHelperRes3D.failed == 0);
    if (helperUsable3D && w3dXfHelperRes3D.draws &&
        !xfCacheInvalidate3D(rpFloor64_3D(drawList3D + W3D_DRAW_HALF3D),
                             rpPad64_3D(drawList3D + W3D_DRAW_HALF3D,
                                        (size_t)w3dXfHelperRes3D.draws * sizeof(TriDraw3D)),
                             "split helper draws M2C"))
      helperUsable3D = false;
    if (helperUsable3D && w3dXfHelperRes3D.shades &&
        !xfCacheInvalidate3D(rpFloor64_3D(shade3D + W3D_DRAW_HALF3D),
                             rpPad64_3D(shade3D + W3D_DRAW_HALF3D,
                                        (size_t)w3dXfHelperRes3D.shades * sizeof(Shade3D)),
                             "split helper shades M2C"))
      helperUsable3D = false;
    if (helperUsable3D &&
        !xfCacheInvalidate3D(rpFloor64_3D(bucketHeadsHelper3D),
                             rpPad64_3D(bucketHeadsHelper3D, sizeof(int16_t) * BUCKET3D_COUNT),
                             "split helper heads M2C"))
      helperUsable3D = false;
    if (helperUsable3D) {
      helperDraws3D = w3dXfHelperRes3D.draws;
      for (int32_t s = 0; s < STRIP3D_COUNT; s++) stripChainCnt3D[s] += w3dXfHelperStripCnt3D[s];
      // Internal DRAM bitmap: the merge is a plain OR, no cache leg.
      for (int32_t w = 0; w < BUCKET3D_COUNT / 32; w++) bucketUsed3D[w] |= bucketUsedHelper3D[w];
      w3dHelperChainsLive3D = true;
    } else {
      w3dSplitXf3D = false;
    }
    static uint32_t splitFrames3D = 0;
    splitFrames3D++;
    if (helperVerts3D > 0 && splitFrames3D % 240 == 3) {
      Serial.printf("engine3d split: core1=%d/%ldus helper=%d/%ldus draws=%d queued=%d\n",
                    (int)(xfVerts3D - helperVerts3D), (long)drainUs3D,
                    (int)helperVerts3D, (long)w3dXfHelperRes3D.busyUs,
                    (int)helperDraws3D, (int)xfQueuedCount3D);
    }
  }
  if (perf3DEnabled) {
    perf3D.sortUs += (int32_t)(esp_timer_get_time() - bpT0);
    bpT0 = esp_timer_get_time();
  }
  buildRevAndStripChains3D();
  if (perf3DEnabled) {
    perf3D.chainUs += (int32_t)(esp_timer_get_time() - bpT0);
    bpT0 = esp_timer_get_time();
  }
#if ENGINE3D_TEXCACHE
  texCacheRebuild3D();
#endif
  if (perf3DEnabled) perf3D.texRebuildUs += (int32_t)(esp_timer_get_time() - bpT0);
  /* Early-Z normalization range: zLo/zHi already span every drawn quad,
   * billboard and plane vertex average. Empty frame -> scale 0 (zq pins to 0;
   * nothing rasterizes anyway). */
  if (zHi > zLo) {
    zScaleFrame3D = 65534.0f / (zHi - zLo);
    zOffFrame3D = -zLo * zScaleFrame3D;
  } else {
    zScaleFrame3D = 0.0f;
    zOffFrame3D = 0.0f;
  }
  if (perf3DEnabled) {
    int64_t perfT1 = esp_timer_get_time();
    perf3D.bucketUs += (int32_t)(perfT1 - perfSub3D);
    perf3D.updateUs += (int32_t)(perfT1 - perfT0);
  }
}
static inline uint16_t sampleTexel3D(const uint16_t* tex, int32_t tw, int32_t th,
    int32_t mask, int32_t uQ16, int32_t vQ16) {
  // uvQ is normalized (1.0 == one texture repeat, clamped to +-16 at load),
  // so scale by texture size before wrapping; otherwise u=0..1 would only ever
  // hit texels 0..1.
  int32_t tx = (uQ16 * tw) >> 16;
  int32_t ty = (vQ16 * th) >> 16;
  if (mask >= 0) {
    tx &= mask;
    ty &= mask;
  } else {
    tx %= tw;
    if (tx < 0) tx += tw;
    ty %= th;
    if (ty < 0) ty += th;
  }
  // The fork's 16bpp sprite buffers hold RGB565 byteswapped (as stored by loadBmp
  // and the sprite draw calls in gfxHandler) — unswap before channel math
  return __builtin_bswap16(tex[ty * tw + tx]);
}

/* Phase 3.5 early-Z (spec 4.5): f is the interpolated view-Z; the zbuf entry
 * is the stored nearest depth, 0xFFFF = untouched (valid zq tops out at
 * 65534 so the sentinel stays distinct). Opaque fragments (write) use a
 * STRICT test — equal depth loses to the already-stored fragment, which the
 * near->far insertion-order walk draws first, matching the painter's
 * last-drawn-wins tie rule. The keyed pass (read-only) keeps the lenient
 * test: equal depth composites over opaque as the painter does. */
static inline bool zPass3D(uint16_t* zrow, int32_t x, float f, bool write) {
  int32_t zq = (int32_t)((f + zOffFrame3D) * zScaleFrame3D);
  if (zq < 0) zq = 0; else if (zq > 65534) zq = 65534;
  if (write ? (zq >= (int32_t)zrow[x]) : (zq > (int32_t)zrow[x])) return false;
  if (write) zrow[x] = (uint16_t)zq;
  return true;
}

/* Normal-map texel for a sample point, world filter flag deciding the sampler:
 * nearest takes the single texel, the default bilinear blends the 4 texels
 * around it. The blend lerps the encoded RGB565 channel codes (the bias encoding
 * is linear in the normal components), so one decode follows the blend. The +1
 * texel clamps at the map edge instead of wrapping: a seam blend would pull
 * the edge texel towards whatever the map stores on the far side. tx/ty
 * arrive pre-wrapped exactly as the diffuse fetch computes them; uu/vv are the
 * Q16 sample coordinates the fractions come from. */
static inline uint32_t nmTexel3D(const uint16_t* nPix, int32_t texW, int32_t texH,
    int32_t texMask, int32_t tx, int32_t ty, int32_t uu, int32_t vv) {
  if (world3DNormalNearest3D) return __builtin_bswap16(nPix[ty * texW + tx]);
  int32_t fx = ((uu * texW) >> 8) & 255, fy = ((vv * texH) >> 8) & 255;
  int32_t tx1 = tx + 1, ty1 = ty + 1;
  if (texMask >= 0) { if (tx1 > texMask) tx1 = texMask; if (ty1 > texMask) ty1 = texMask; }
  else { if (tx1 >= texW) tx1 = texW - 1; if (ty1 >= texH) ty1 = texH - 1; }
  uint32_t n00 = __builtin_bswap16(nPix[ty * texW + tx]);
  uint32_t n10 = __builtin_bswap16(nPix[ty * texW + tx1]);
  uint32_t n01 = __builtin_bswap16(nPix[ty1 * texW + tx]);
  uint32_t n11 = __builtin_bswap16(nPix[ty1 * texW + tx1]);
  int32_t gx = 256 - fx, gy = 256 - fy;
  uint32_t r = (uint32_t)((((n00 >> 11) & 31) * gx * gy + ((n10 >> 11) & 31) * fx * gy +
                           ((n01 >> 11) & 31) * gx * fy + ((n11 >> 11) & 31) * fx * fy + 32768) >> 16);
  uint32_t g = (uint32_t)((((n00 >> 5) & 63) * gx * gy + ((n10 >> 5) & 63) * fx * gy +
                           ((n01 >> 5) & 63) * gx * fy + ((n11 >> 5) & 63) * fx * fy + 32768) >> 16);
  uint32_t b = (uint32_t)(((n00 & 31) * gx * gy + (n10 & 31) * fx * gy +
                           (n01 & 31) * gx * fy + (n11 & 31) * fx * fy + 32768) >> 16);
  return (r << 11) | (g << 5) | b;
}

/* Context for the hardcoded block-lighting fills. The block paths live in
 * separate noinline functions so rasterTriPart3D keeps its small per-pixel
 * code footprint — with the fills inlined the function grew 14.8 -> 31.9 KB
 * and the case-5 hot loop regressed ~20% (register-allocation pressure;
 * 2026-12-26 device captures). */
struct BlkCtx5 {
  TriDraw3D* t;
  int slot;
  const uint16_t* texPix;
  const uint16_t* nPix;
  int32_t texW, texH, texMask;
  bool keyed;
  int32_t key;
  int32_t syStart, syEnd, syMid, syV0, syV1;
  int32_t x0, x1, sAx, sBx, sCx;
  float u0, v0, w0, u1, v1, w1;
  float sAu, sAv, sAw, sBu, sBv, sBw, sCu, sCv, sCw;
  float gx0, gy0, gx1, gy1;
  float sAgx, sAgy, sBgx, sBgy, sCgx, sCgy;
  float stepUpU, stepUpV, stepUpW, stepUpPX, stepUpPY;
  float stepDnU, stepDnV, stepDnW, stepDnPX, stepDnPY;
};

/* ---- B4 SIMD light phase (ESP32-S3 PIE) ----
 * One QACC session per call — the only pattern this silicon handles reliably
 * (multiple zero->vmulas->srcmb sessions inside ONE call corrupt
 * deterministically; see TASK_INFO 15-perf-recovery v7/v8). Consumes BlkL5
 * directly: int32 fields, 28-byte stride, every value fits s16 so EE.VLDBC.16
 * reads the low half at the field's byte offset (att@0 ux@4 uy@8 uz@12
 * rQ@16 gQ@20 bQ@24). VLDBC.16 does NOT auto-increment on the S3, so each
 * broadcast carries its own explicit address. Ambient enters QACC as
 * hybAmb*1024 via one VMULAS (bit-exact with scalar acc=amb; acc+=col*wgt).
 * phase1: dots -> ndl (clamp 0..1024) -> wgt -> scratch[]. color8: ambient +
 * per-light color*wgt accumulation -> srcmb >>10 -> clamp 0..255 -> out[]. */
#if defined(ESP32)
extern "C" {
void w3dPhase1(const int16_t* nvBase, const void* blkL, int nl, int16_t* scratch, const int16_t* consts);
void w3dColor8(const int16_t* scratch, const void* blkLc, int nl, const int16_t* ambPtr, const int16_t* consts, int16_t* out);
}
__asm__(
".text\n"
".align 4\n"
".globl w3dPhase1\n"
".type w3dPhase1, @function\n"
"w3dPhase1:\n"
"    entry   sp, 16\n"
"    movi    a8, 10\n"
"    wsr.sar a8\n"
"    ee.vld.128.ip q0, a2, 16\n"
"    ee.vld.128.ip q1, a2, 16\n"
"    ee.vld.128.ip q2, a2, 16\n"
"    ee.vld.128.ip q4, a6, 16\n"
"    ee.zero.q q6\n"
"    beqz    a4, 2f\n"
"1:  ee.zero.qacc\n"
"    addi    a9, a3, 4\n"
"    ee.vldbc.16 q3, a9\n"
"    ee.vmulas.s16.qacc q0, q3\n"
"    addi    a9, a9, 4\n"
"    ee.vldbc.16 q3, a9\n"
"    ee.vmulas.s16.qacc q1, q3\n"
"    addi    a9, a9, 4\n"
"    ee.vldbc.16 q3, a9\n"
"    ee.vmulas.s16.qacc q2, q3\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmul.s16 q5, q3, q7\n"
"    ee.vst.128.ip q5, a5, 16\n"
"    addi    a3, a3, 28\n"
"    addi    a4, a4, -1\n"
"    bnez    a4, 1b\n"
"2:  retw\n"
".align 4\n"
".globl w3dColor8\n"
".type w3dColor8, @function\n"
"w3dColor8:\n"
"    entry   sp, 16\n"
"    movi    a8, 10\n"
"    wsr.sar a8\n"
"    ee.zero.q q6\n"
"    addi    a9, a6, 16\n"
"    ee.vld.128.ip q4, a9, 16\n"
"    ee.vldbc.16 q3, a5\n"
"    ee.vldbc.16 q7, a6\n"
"    ee.zero.qacc\n"
"    ee.vmulas.s16.qacc q3, q7\n"
"    beqz    a4, 2f\n"
"1:  ee.vld.128.ip q5, a2, 16\n"
"    ee.vldbc.16 q3, a3\n"
"    ee.vmulas.s16.qacc q5, q3\n"
"    addi    a3, a3, 28\n"
"    addi    a4, a4, -1\n"
"    bnez    a4, 1b\n"
"2:  ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a7, 16\n"
"    retw\n"
);
static const int16_t w3dSimdConsts[16] __attribute__((aligned(16))) = {
  1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024,
  255, 255, 255, 255, 255, 255, 255, 255
};
#endif


static __attribute__((noinline)) void fillBlock2x2Sum5(const BlkCtx5& c) {
  /* 2x2 block fill — whole light sum shared per block (block-representative
   * normal). Self-contained: literal block size, walker attributes, head/
   * block/tail ranges; row/column bodies run as xtensa hardware loops. */
  TriDraw3D* t = c.t;
  const Shade3D* shd = (t->shadeIdx >= 0) ? &shade3D[t->shadeIdx] : nullptr;
  const int slot = c.slot;
  const uint16_t* texPix = c.texPix;
  const uint16_t* nPix = c.nPix;
  const int32_t texW = c.texW, texH = c.texH, texMask = c.texMask;
  const bool keyed = c.keyed;
  const int32_t key = c.key;
  const int32_t syStart = c.syStart, syEnd = c.syEnd, syMid = c.syMid, syV0 = c.syV0, syV1 = c.syV1;
  const int32_t x0 = c.x0, x1 = c.x1, sAx = c.sAx, sBx = c.sBx, sCx = c.sCx;
  const float u0 = c.u0, v0 = c.v0, w0 = c.w0, u1 = c.u1, v1 = c.v1, w1 = c.w1;
  const float sAu = c.sAu, sAv = c.sAv, sAw = c.sAw, sBu = c.sBu, sBv = c.sBv, sBw = c.sBw;
  const float sCu = c.sCu, sCv = c.sCv, sCw = c.sCw;
  const float gx0 = c.gx0, gy0 = c.gy0, gx1 = c.gx1, gy1 = c.gy1;
  const float sAgx = c.sAgx, sAgy = c.sAgy, sBgx = c.sBgx, sBgy = c.sBgy, sCgx = c.sCgx, sCgy = c.sCgy;
  const float stepUpU = c.stepUpU, stepUpV = c.stepUpV, stepUpW = c.stepUpW;
  const float stepUpPX = c.stepUpPX, stepUpPY = c.stepUpPY;
  const float stepDnU = c.stepDnU, stepDnV = c.stepDnV, stepDnW = c.stepDnW;
  const float stepDnPX = c.stepDnPX, stepDnPY = c.stepDnPY;

  auto rowState5 = [&](int32_t syR, int32_t* px0o, int32_t* px1o,
                       uint16_t** rowo, uint16_t** zrowo,
                       float* seed, float* delta) {
    bool lower = (syR >= syMid);
    int32_t kA = syR - syV0;
    int32_t kB = lower ? (syR - syV1) : (syR - syV0);
    int32_t xA = x0 + sAx * kA;
    int32_t xB = lower ? (x1 + sCx * kB) : (x0 + sBx * kB);
    bool bIsLeft = (xB < xA);
    int32_t xL = bIsLeft ? xB : xA;
    int32_t xR = bIsLeft ? xA : xB;
    int32_t px0 = (xL + 255) >> 8;
    if (px0 < vpL3D) px0 = vpL3D;
    int32_t px1 = xR >> 8;
    if (px1 >= vpR3D) px1 = vpR3D - 1;
    *px0o = px0;
    *px1o = px1;
    *rowo = fb3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot];
    *zrowo = zTest3D[slot] ? (stripZBuf3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot]) : nullptr;
    if (px0 > px1) return;
    float kaF = (float)kA, kbF = (float)kB;
    float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
    float auB, avB, awB, paxA, payA, paxB, payB;
    if (lower) {
      auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF;
      paxB = gx1 + sCgx * kbF; payB = gy1 + sCgy * kbF;
    } else {
      auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF;
      paxB = gx0 + sBgx * kbF; payB = gy0 + sBgy * kbF;
    }
    paxA = gx0 + sAgx * kaF; payA = gy0 + sAgy * kaF;
    float dUw = lower ? stepDnU : stepUpU;
    float dVw = lower ? stepDnV : stepUpV;
    float dW = lower ? stepDnW : stepUpW;
    float dPX = lower ? stepDnPX : stepUpPX;
    float dPY = lower ? stepDnPY : stepUpPY;
    int32_t span = xR - xL;
    int32_t dist = px0 * 256 - xL;
    if (dist < 0) dist = 0;
    if (span > 0 && dist > span) dist = span;
    float distF = (float)dist * 0.00390625f;
    seed[0] = (bIsLeft ? auB : auA) + dUw * distF;
    seed[1] = (bIsLeft ? avB : avA) + dVw * distF;
    seed[2] = (bIsLeft ? awB : awA) + dW * distF;
    seed[3] = (bIsLeft ? paxB : paxA) + dPX * distF;
    seed[4] = (bIsLeft ? payB : payA) + dPY * distF;
    delta[0] = dUw; delta[1] = dVw; delta[2] = dW; delta[3] = dPX; delta[4] = dPY;
  };

  /* Full per-pixel shading for rows/columns outside full blocks: the case-5
   * body with a shared walker (cur in/out, advanced in place). */
  auto fillFull5 = [&](uint16_t* rowP, uint16_t* zrowP, int32_t x0F, int32_t x1F,
                       float* cur, const float* delta) {
    for (int32_t x = x0F; x <= x1F; x++) {
      float f = (cur[2] > 1e-12f) ? fastRecip3D(cur[2]) : 0.0f;
      if (!zTest3D[slot] || zPass3D(zrowP, x, f, zWrite3D[slot])) {
        int32_t uu = (int32_t)(cur[0] * f), vv = (int32_t)(cur[1] * f);
        int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
        if (texMask >= 0) { tx &= texMask; ty &= texMask; }
        else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
        uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
        if (!keyed || smp != key) {
          int32_t xQ5 = clamp3DI((int32_t)(cur[3] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t yQ5 = clamp3DI((int32_t)(cur[4] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t zQ5 = clamp3DI((int32_t)(f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t nvx, nvy, nvz;
          if (nPix) {
            uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
            int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
            int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
            int32_t nz = ((nrm & 31) - 15) << 6;
            const int16_t (*tb)[3] = shd->tbasQ10;
            nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
            nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
            nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
          } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
          int32_t accR = shd->hybAmb[0] << 10, accG = shd->hybAmb[1] << 10, accB = shd->hybAmb[2] << 10;
          uint32_t lm = shd->lightMask;
          while (lm) {
            int32_t sl = __builtin_ctz(lm);
            lm &= lm - 1;
            const Light3D* l = &lights3D[sl];
            if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
              int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
              if (ndl <= 0) continue;
              if (ndl > 1024) ndl = 1024;
              accR += l->rQ * ndl; accG += l->gQ * ndl; accB += l->bQ * ndl;
              continue;
            }
            int32_t dx = l->vxQ5 - xQ5;
            if (dx > l->rangeQ5 || dx < -l->rangeQ5) continue;
            int32_t dy = l->vyQ5 - yQ5;
            if (dy > l->rangeQ5 || dy < -l->rangeQ5) continue;
            int32_t dz = l->vzQ5 - zQ5;
            if (dz > l->rangeQ5 || dz < -l->rangeQ5) continue;
            uint32_t d2Q10 = (uint32_t)(dx*dx) + (uint32_t)(dy*dy) + (uint32_t)(dz*dz);
            if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
            uint32_t rs = w3dRsqrtQ24(d2Q10);
            int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
            int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
            if (att <= 0) continue;
            if (l->type == LIGHT3D_TYPE_SPOT) {
              int64_t db = (int64_t)dx * l->bwxQ10 + (int64_t)dy * l->bwyQ10 + (int64_t)dz * l->bwzQ10;
              int32_t ca = (int32_t)((-db * rs) >> 24);
              if (ca <= l->cosOuterQ10) continue;
              if (ca < l->cosInnerQ10) {
                int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
                if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
                int32_t ct2 = (ct * ct) >> 10;
                att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
                if (att <= 0) continue;
              }
            }
            int32_t dot = nvx * dx + nvy * dy + nvz * dz;
            int32_t ndl = (int32_t)(((int64_t)dot * rs) >> 24);
            if (ndl <= 0) continue;
            if (ndl > 1024) ndl = 1024;
            int32_t wgt = (ndl * att) >> 10;
            accR += l->rQ * wgt; accG += l->gQ * wgt; accB += l->bQ * wgt;
          }
          int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
          if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
          if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
          if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
          rowP[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
          OVERDRAW_COUNT(rowP, x);
        }
      }
      cur[0] += delta[0]; cur[1] += delta[1]; cur[2] += delta[2];
      cur[3] += delta[3]; cur[4] += delta[4];
    }
  };

  /* 2x2, whole light sum shared per block. */
  int32_t sy = syStart;
  while (sy <= syEnd) {
    if ((sy & 1) != 0 || sy + 1 > syEnd) {
      int32_t px0, px1;
      uint16_t* rowP;
      uint16_t* zrowP;
      float seed[5], delta[5];
      rowState5(sy, &px0, &px1, &rowP, &zrowP, seed, delta);
      if (px0 <= px1) {
        if (perf3DEnabled) { perf3D.spans++; perf3D.pixels += (uint32_t)(px1 - px0 + 1); }
        float cur[5] = {seed[0], seed[1], seed[2], seed[3], seed[4]};
        fillFull5(rowP, zrowP, px0, px1, cur, delta);
      }
      sy++;
      continue;
    }
    int32_t px0[2], px1[2];
    uint16_t* rowP[2];
    uint16_t* zrowP[2];
    float seed[2][5], delta[2][5];
    bool coreOk = true;
    for (int32_t r = 0; r < 2; r++) {
      rowState5(sy + r, &px0[r], &px1[r], &rowP[r], &zrowP[r], seed[r], delta[r]);
      if (px0[r] > px1[r]) {
        coreOk = false;
      } else if (perf3DEnabled) {
        perf3D.spans++; perf3D.pixels += (uint32_t)(px1[r] - px0[r] + 1);
      }
    }
    int32_t coreL = 0, coreR = -1;
    if (coreOk) {
      coreL = px0[0] > px0[1] ? px0[0] : px0[1];
      coreR = px1[0] < px1[1] ? px1[0] : px1[1];
    }
    int32_t xb0 = coreOk ? ((coreL + 1) & ~1) : 1;
    int32_t xbN = coreOk ? (((coreR - 1) >> 1) << 1) : 0;
    if (!coreOk || xb0 > xbN) {
      for (int32_t r = 0; r < 2; r++) {
        if (px0[r] <= px1[r]) {
          float cur[5] = {seed[r][0], seed[r][1], seed[r][2], seed[r][3], seed[r][4]};
          fillFull5(rowP[r], zrowP[r], px0[r], px1[r], cur, delta[r]);
        }
      }
      sy += 2;
      continue;
    }
    float cur[2][5];
    for (int32_t r = 0; r < 2; r++) {
      cur[r][0] = seed[r][0]; cur[r][1] = seed[r][1]; cur[r][2] = seed[r][2];
      cur[r][3] = seed[r][3]; cur[r][4] = seed[r][4];
      if (px0[r] < xb0) fillFull5(rowP[r], zrowP[r], px0[r], xb0 - 1, cur[r], delta[r]);
    }
    int32_t xb = xb0;
    while (xb <= xbN) {
      float f0 = (cur[0][2] > 1e-12f) ? fastRecip3D(cur[0][2]) : 0.0f;
      int32_t xQ5 = clamp3DI((int32_t)(cur[0][3] * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t yQ5 = clamp3DI((int32_t)(cur[0][4] * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t zQ5 = clamp3DI((int32_t)(f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t uu0 = (int32_t)(cur[0][0] * f0), vv0 = (int32_t)(cur[0][1] * f0);
      int32_t tx0 = (uu0 * texW) >> 16, ty0 = (vv0 * texH) >> 16;
      if (texMask >= 0) { tx0 &= texMask; ty0 &= texMask; }
      else { tx0 %= texW; if (tx0 < 0) tx0 += texW; ty0 %= texH; if (ty0 < 0) ty0 += texH; }
      int32_t nvx, nvy, nvz;
      if (nPix) {
        uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx0, ty0, uu0, vv0);
        int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
        int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
        int32_t nz = ((nrm & 31) - 15) << 6;
        const int16_t (*tb)[3] = shd->tbasQ10;
        nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
        nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
        nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
      } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
      int32_t accR = shd->hybAmb[0] << 10, accG = shd->hybAmb[1] << 10, accB = shd->hybAmb[2] << 10;
      uint32_t lm = shd->lightMask;
      while (lm) {
        int32_t sl = __builtin_ctz(lm);
        lm &= lm - 1;
        const Light3D* l = &lights3D[sl];
        if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
          int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
          if (ndl <= 0) continue;
          if (ndl > 1024) ndl = 1024;
          accR += l->rQ * ndl; accG += l->gQ * ndl; accB += l->bQ * ndl;
          continue;
        }
        int32_t dx = l->vxQ5 - xQ5;
        if (dx > l->rangeQ5 || dx < -l->rangeQ5) continue;
        int32_t dy = l->vyQ5 - yQ5;
        if (dy > l->rangeQ5 || dy < -l->rangeQ5) continue;
        int32_t dz = l->vzQ5 - zQ5;
        if (dz > l->rangeQ5 || dz < -l->rangeQ5) continue;
        uint32_t d2Q10 = (uint32_t)(dx*dx) + (uint32_t)(dy*dy) + (uint32_t)(dz*dz);
        if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
        uint32_t rs = w3dRsqrtQ24(d2Q10);
        int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
        int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
        if (att <= 0) continue;
        if (l->type == LIGHT3D_TYPE_SPOT) {
          int64_t db = (int64_t)dx * l->bwxQ10 + (int64_t)dy * l->bwyQ10 + (int64_t)dz * l->bwzQ10;
          int32_t ca = (int32_t)((-db * rs) >> 24);
          if (ca <= l->cosOuterQ10) continue;
          if (ca < l->cosInnerQ10) {
            int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
            if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
            int32_t ct2 = (ct * ct) >> 10;
            att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
            if (att <= 0) continue;
          }
        }
        int32_t dot = nvx * dx + nvy * dy + nvz * dz;
        int32_t ndl = (int32_t)(((int64_t)dot * rs) >> 24);
        if (ndl <= 0) continue;
        if (ndl > 1024) ndl = 1024;
        int32_t wgt = (ndl * att) >> 10;
        accR += l->rQ * wgt; accG += l->gQ * wgt; accB += l->bQ * wgt;
      }
      int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
      if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
      if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
      if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
      for (int32_t r = 0; r < 2; r++) {
        uint16_t* row = rowP[r];
        uint16_t* zrow = zrowP[r];
        float cu0 = cur[r][0], cu1 = cur[r][1], cu2 = cur[r][2], cu3 = cur[r][3], cu4 = cur[r][4];
        float cd0 = delta[r][0], cd1 = delta[r][1], cd2 = delta[r][2], cd3 = delta[r][3], cd4 = delta[r][4];
        /* One interleaved pair = the whole row (W=2): two independent
         * attribute->recip->fetch->modulate chains share issue slots. */
        int32_t x0 = xb, x1 = xb + 1;
        float fa = (cu2 > 1e-12f) ? fastRecip3D(cu2) : 0.0f;
        float bu0 = cu0 + cd0, bv0 = cu1 + cd1, bw0 = cu2 + cd2;
        float fb = (bw0 > 1e-12f) ? fastRecip3D(bw0) : 0.0f;
        bool zokA = !zTest3D[slot] || zPass3D(zrow, x0, fa, zWrite3D[slot]);
        bool zokB = !zTest3D[slot] || zPass3D(zrow, x1, fb, zWrite3D[slot]);
        int32_t uua = (int32_t)(cu0 * fa), vva = (int32_t)(cu1 * fa);
        int32_t uub = (int32_t)(bu0 * fb), vvb = (int32_t)(bv0 * fb);
        int32_t txa = (uua * texW) >> 16, tya = (vva * texH) >> 16;
        int32_t txb = (uub * texW) >> 16, tyb = (vvb * texH) >> 16;
        if (texMask >= 0) { txa &= texMask; tya &= texMask; txb &= texMask; tyb &= texMask; }
        else {
          txa %= texW; if (txa < 0) txa += texW; tya %= texH; if (tya < 0) tya += texH;
          txb %= texW; if (txb < 0) txb += texW; tyb %= texH; if (tyb < 0) tyb += texH;
        }
        uint32_t smpA = __builtin_bswap16(texPix[tya * texW + txa]);
        uint32_t smpB = __builtin_bswap16(texPix[tyb * texW + txb]);
        if (zokA && (!keyed || smpA != key)) {
          uint32_t r5 = (((smpA >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smpA >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smpA & 31) * (uint32_t)lb + 128) >> 8;
          row[x0] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
          OVERDRAW_COUNT(row, x0);
        }
        if (zokB && (!keyed || smpB != key)) {
          uint32_t r5 = (((smpB >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smpB >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smpB & 31) * (uint32_t)lb + 128) >> 8;
          row[x1] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
          OVERDRAW_COUNT(row, x1);
        }
        cur[r][0] = cu0 + cd0 + cd0; cur[r][1] = cu1 + cd1 + cd1; cur[r][2] = cu2 + cd2 + cd2;
        cur[r][3] = cu3 + cd3 + cd3; cur[r][4] = cu4 + cd4 + cd4;
      }
      xb += 2;
    }
    for (int32_t r = 0; r < 2; r++) {
      if (xbN + 2 <= px1[r]) fillFull5(rowP[r], zrowP[r], xbN + 2, px1[r], cur[r], delta[r]);
    }
    sy += 2;
  }
}

static __attribute__((noinline)) void fillBlock3x3Pos5(const BlkCtx5& c) {
  /* 3x3 block fill — position terms shared per block, nm + N*L per pixel.
   * Self-contained: literal block size, walker attributes, head/block/tail
   * ranges; row/column bodies run as xtensa hardware loops. */
  TriDraw3D* t = c.t;
  const Shade3D* shd = (t->shadeIdx >= 0) ? &shade3D[t->shadeIdx] : nullptr;
  const int slot = c.slot;
  const uint16_t* texPix = c.texPix;
  const uint16_t* nPix = c.nPix;
  const int32_t texW = c.texW, texH = c.texH, texMask = c.texMask;
  const bool keyed = c.keyed;
  const int32_t key = c.key;
  const int32_t syStart = c.syStart, syEnd = c.syEnd, syMid = c.syMid, syV0 = c.syV0, syV1 = c.syV1;
  const int32_t x0 = c.x0, x1 = c.x1, sAx = c.sAx, sBx = c.sBx, sCx = c.sCx;
  const float u0 = c.u0, v0 = c.v0, w0 = c.w0, u1 = c.u1, v1 = c.v1, w1 = c.w1;
  const float sAu = c.sAu, sAv = c.sAv, sAw = c.sAw, sBu = c.sBu, sBv = c.sBv, sBw = c.sBw;
  const float sCu = c.sCu, sCv = c.sCv, sCw = c.sCw;
  const float gx0 = c.gx0, gy0 = c.gy0, gx1 = c.gx1, gy1 = c.gy1;
  const float sAgx = c.sAgx, sAgy = c.sAgy, sBgx = c.sBgx, sBgy = c.sBgy, sCgx = c.sCgx, sCgy = c.sCgy;
  const float stepUpU = c.stepUpU, stepUpV = c.stepUpV, stepUpW = c.stepUpW;
  const float stepUpPX = c.stepUpPX, stepUpPY = c.stepUpPY;
  const float stepDnU = c.stepDnU, stepDnV = c.stepDnV, stepDnW = c.stepDnW;
  const float stepDnPX = c.stepDnPX, stepDnPY = c.stepDnPY;

  int32_t shA[LIGHT3D_LIMIT], shX[LIGHT3D_LIMIT], shY[LIGHT3D_LIMIT], shZ[LIGHT3D_LIMIT], shS[LIGHT3D_LIMIT];
  auto rowState5 = [&](int32_t syR, int32_t* px0o, int32_t* px1o,
                       uint16_t** rowo, uint16_t** zrowo,
                       float* seed, float* delta) {
    bool lower = (syR >= syMid);
    int32_t kA = syR - syV0;
    int32_t kB = lower ? (syR - syV1) : (syR - syV0);
    int32_t xA = x0 + sAx * kA;
    int32_t xB = lower ? (x1 + sCx * kB) : (x0 + sBx * kB);
    bool bIsLeft = (xB < xA);
    int32_t xL = bIsLeft ? xB : xA;
    int32_t xR = bIsLeft ? xA : xB;
    int32_t px0 = (xL + 255) >> 8;
    if (px0 < vpL3D) px0 = vpL3D;
    int32_t px1 = xR >> 8;
    if (px1 >= vpR3D) px1 = vpR3D - 1;
    *px0o = px0;
    *px1o = px1;
    *rowo = fb3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot];
    *zrowo = zTest3D[slot] ? (stripZBuf3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot]) : nullptr;
    if (px0 > px1) return;
    float kaF = (float)kA, kbF = (float)kB;
    float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
    float auB, avB, awB, paxA, payA, paxB, payB;
    if (lower) {
      auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF;
      paxB = gx1 + sCgx * kbF; payB = gy1 + sCgy * kbF;
    } else {
      auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF;
      paxB = gx0 + sBgx * kbF; payB = gy0 + sBgy * kbF;
    }
    paxA = gx0 + sAgx * kaF; payA = gy0 + sAgy * kaF;
    float dUw = lower ? stepDnU : stepUpU;
    float dVw = lower ? stepDnV : stepUpV;
    float dW = lower ? stepDnW : stepUpW;
    float dPX = lower ? stepDnPX : stepUpPX;
    float dPY = lower ? stepDnPY : stepUpPY;
    int32_t span = xR - xL;
    int32_t dist = px0 * 256 - xL;
    if (dist < 0) dist = 0;
    if (span > 0 && dist > span) dist = span;
    float distF = (float)dist * 0.00390625f;
    seed[0] = (bIsLeft ? auB : auA) + dUw * distF;
    seed[1] = (bIsLeft ? avB : avA) + dVw * distF;
    seed[2] = (bIsLeft ? awB : awA) + dW * distF;
    seed[3] = (bIsLeft ? paxB : paxA) + dPX * distF;
    seed[4] = (bIsLeft ? payB : payA) + dPY * distF;
    delta[0] = dUw; delta[1] = dVw; delta[2] = dW; delta[3] = dPX; delta[4] = dPY;
  };

  /* Full per-pixel shading for rows/columns outside full blocks: the case-5
   * body with a shared walker (cur in/out, advanced in place). */
  auto fillFull5 = [&](uint16_t* rowP, uint16_t* zrowP, int32_t x0F, int32_t x1F,
                       float* cur, const float* delta) {
    for (int32_t x = x0F; x <= x1F; x++) {
      float f = (cur[2] > 1e-12f) ? fastRecip3D(cur[2]) : 0.0f;
      if (!zTest3D[slot] || zPass3D(zrowP, x, f, zWrite3D[slot])) {
        int32_t uu = (int32_t)(cur[0] * f), vv = (int32_t)(cur[1] * f);
        int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
        if (texMask >= 0) { tx &= texMask; ty &= texMask; }
        else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
        uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
        if (!keyed || smp != key) {
          int32_t xQ5 = clamp3DI((int32_t)(cur[3] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t yQ5 = clamp3DI((int32_t)(cur[4] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t zQ5 = clamp3DI((int32_t)(f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t nvx, nvy, nvz;
          if (nPix) {
            uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
            int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
            int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
            int32_t nz = ((nrm & 31) - 15) << 6;
            const int16_t (*tb)[3] = shd->tbasQ10;
            nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
            nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
            nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
          } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
          int32_t accR = shd->hybAmb[0] << 10, accG = shd->hybAmb[1] << 10, accB = shd->hybAmb[2] << 10;
          uint32_t lm = shd->lightMask;
          while (lm) {
            int32_t sl = __builtin_ctz(lm);
            lm &= lm - 1;
            const Light3D* l = &lights3D[sl];
            if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
              int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
              if (ndl <= 0) continue;
              if (ndl > 1024) ndl = 1024;
              accR += l->rQ * ndl; accG += l->gQ * ndl; accB += l->bQ * ndl;
              continue;
            }
            int32_t dx = l->vxQ5 - xQ5;
            if (dx > l->rangeQ5 || dx < -l->rangeQ5) continue;
            int32_t dy = l->vyQ5 - yQ5;
            if (dy > l->rangeQ5 || dy < -l->rangeQ5) continue;
            int32_t dz = l->vzQ5 - zQ5;
            if (dz > l->rangeQ5 || dz < -l->rangeQ5) continue;
            uint32_t d2Q10 = (uint32_t)(dx*dx) + (uint32_t)(dy*dy) + (uint32_t)(dz*dz);
            if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
            uint32_t rs = w3dRsqrtQ24(d2Q10);
            int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
            int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
            if (att <= 0) continue;
            if (l->type == LIGHT3D_TYPE_SPOT) {
              int64_t db = (int64_t)dx * l->bwxQ10 + (int64_t)dy * l->bwyQ10 + (int64_t)dz * l->bwzQ10;
              int32_t ca = (int32_t)((-db * rs) >> 24);
              if (ca <= l->cosOuterQ10) continue;
              if (ca < l->cosInnerQ10) {
                int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
                if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
                int32_t ct2 = (ct * ct) >> 10;
                att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
                if (att <= 0) continue;
              }
            }
            int32_t dot = nvx * dx + nvy * dy + nvz * dz;
            int32_t ndl = (int32_t)(((int64_t)dot * rs) >> 24);
            if (ndl <= 0) continue;
            if (ndl > 1024) ndl = 1024;
            int32_t wgt = (ndl * att) >> 10;
            accR += l->rQ * wgt; accG += l->gQ * wgt; accB += l->bQ * wgt;
          }
          int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
          if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
          if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
          if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
          rowP[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
          OVERDRAW_COUNT(rowP, x);
        }
      }
      cur[0] += delta[0]; cur[1] += delta[1]; cur[2] += delta[2];
      cur[3] += delta[3]; cur[4] += delta[4];
    }
  };

  /* 3x3, position terms shared per block, nm + N*L per pixel. */
  int32_t sy = syStart;
  while (sy <= syEnd) {
    if ((sy % 3) != 0 || sy + 2 > syEnd) {
      int32_t px0, px1;
      uint16_t* rowP;
      uint16_t* zrowP;
      float seed[5], delta[5];
      rowState5(sy, &px0, &px1, &rowP, &zrowP, seed, delta);
      if (px0 <= px1) {
        if (perf3DEnabled) { perf3D.spans++; perf3D.pixels += (uint32_t)(px1 - px0 + 1); }
        float cur[5] = {seed[0], seed[1], seed[2], seed[3], seed[4]};
        fillFull5(rowP, zrowP, px0, px1, cur, delta);
      }
      sy++;
      continue;
    }
    int32_t px0[3], px1[3];
    uint16_t* rowP[3];
    uint16_t* zrowP[3];
    float seed[3][5], delta[3][5];
    bool coreOk = true;
    for (int32_t r = 0; r < 3; r++) {
      rowState5(sy + r, &px0[r], &px1[r], &rowP[r], &zrowP[r], seed[r], delta[r]);
      if (px0[r] > px1[r]) {
        coreOk = false;
      } else if (perf3DEnabled) {
        perf3D.spans++; perf3D.pixels += (uint32_t)(px1[r] - px0[r] + 1);
      }
    }
    int32_t coreL = 0, coreR = -1;
    if (coreOk) {
      coreL = px0[0] > px0[1] ? px0[0] : (px0[1] > px0[2] ? px0[1] : px0[2]);
      coreR = px1[0] < px1[1] ? px1[0] : (px1[1] < px1[2] ? px1[1] : px1[2]);
    }
    int32_t xb0 = coreOk ? ((coreL + 2) / 3) * 3 : 1;
    int32_t xbN = (coreOk && coreR >= 2) ? ((coreR - 2) / 3) * 3 : -3;
    if (!coreOk || xb0 > xbN) {
      for (int32_t r = 0; r < 3; r++) {
        if (px0[r] <= px1[r]) {
          float cur[5] = {seed[r][0], seed[r][1], seed[r][2], seed[r][3], seed[r][4]};
          fillFull5(rowP[r], zrowP[r], px0[r], px1[r], cur, delta[r]);
        }
      }
      sy += 3;
      continue;
    }
    float cur[3][5];
    for (int32_t r = 0; r < 3; r++) {
      cur[r][0] = seed[r][0]; cur[r][1] = seed[r][1]; cur[r][2] = seed[r][2];
      cur[r][3] = seed[r][3]; cur[r][4] = seed[r][4];
      if (px0[r] < xb0) fillFull5(rowP[r], zrowP[r], px0[r], xb0 - 1, cur[r], delta[r]);
    }
    int32_t xb = xb0;
    while (xb <= xbN) {
      float f0 = (cur[0][2] > 1e-12f) ? fastRecip3D(cur[0][2]) : 0.0f;
      int32_t xQ5 = clamp3DI((int32_t)(cur[0][3] * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t yQ5 = clamp3DI((int32_t)(cur[0][4] * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t zQ5 = clamp3DI((int32_t)(f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      for (int32_t li = 0; li < LIGHT3D_LIMIT; li++) shA[li] = 0;
      uint32_t lm = shd->lightMask;
      while (lm) {
        int32_t sl = __builtin_ctz(lm);
        lm &= lm - 1;
        const Light3D* l = &lights3D[sl];
        if (l->type == LIGHT3D_TYPE_DIRECTIONAL) continue;
        int32_t ddx = l->vxQ5 - xQ5;
        if (ddx > l->rangeQ5 || ddx < -l->rangeQ5) continue;
        int32_t ddy = l->vyQ5 - yQ5;
        if (ddy > l->rangeQ5 || ddy < -l->rangeQ5) continue;
        int32_t ddz = l->vzQ5 - zQ5;
        if (ddz > l->rangeQ5 || ddz < -l->rangeQ5) continue;
        uint32_t d2Q10 = (uint32_t)(ddx*ddx) + (uint32_t)(ddy*ddy) + (uint32_t)(ddz*ddz);
        if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
        uint32_t rs = w3dRsqrtQ24(d2Q10);
        int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
        int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
        if (att <= 0) continue;
        if (l->type == LIGHT3D_TYPE_SPOT) {
          int64_t db = (int64_t)ddx * l->bwxQ10 + (int64_t)ddy * l->bwyQ10 + (int64_t)ddz * l->bwzQ10;
          int32_t ca = (int32_t)((-db * rs) >> 24);
          if (ca <= l->cosOuterQ10) continue;
          if (ca < l->cosInnerQ10) {
            int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
            if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
            int32_t ct2 = (ct * ct) >> 10;
            att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
            if (att <= 0) continue;
          }
        }
        shA[sl] = att; shX[sl] = ddx; shY[sl] = ddy; shZ[sl] = ddz; shS[sl] = (int32_t)rs;
      }
      for (int32_t r = 0; r < 3; r++) {
        for (int32_t c = 0; c < 3; c++) {
          int32_t x = xb + c;
          float f = (cur[r][2] > 1e-12f) ? fastRecip3D(cur[r][2]) : 0.0f;
          if (!zTest3D[slot] || zPass3D(zrowP[r], x, f, zWrite3D[slot])) {
            int32_t uu = (int32_t)(cur[r][0] * f), vv = (int32_t)(cur[r][1] * f);
            int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
            if (texMask >= 0) { tx &= texMask; ty &= texMask; }
            else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
            uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
            if (!keyed || smp != key) {
              int32_t nvx, nvy, nvz;
              if (nPix) {
                uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
                int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
                int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
                int32_t nz = ((nrm & 31) - 15) << 6;
                const int16_t (*tb)[3] = shd->tbasQ10;
                nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
                nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
                nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
              } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
              int32_t accR = shd->hybAmb[0] << 10, accG = shd->hybAmb[1] << 10, accB = shd->hybAmb[2] << 10;
              uint32_t lm2 = shd->lightMask;
              while (lm2) {
                int32_t sl = __builtin_ctz(lm2);
                lm2 &= lm2 - 1;
                const Light3D* l = &lights3D[sl];
                if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
                  int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
                  if (ndl <= 0) continue;
                  if (ndl > 1024) ndl = 1024;
                  accR += l->rQ * ndl; accG += l->gQ * ndl; accB += l->bQ * ndl;
                  continue;
                }
                int32_t att = shA[sl];
                if (att <= 0) continue;
                int32_t dot = nvx * shX[sl] + nvy * shY[sl] + nvz * shZ[sl];
                int32_t ndl = (int32_t)(((int64_t)dot * shS[sl]) >> 24);
                if (ndl <= 0) continue;
                if (ndl > 1024) ndl = 1024;
                int32_t wgt = (ndl * att) >> 10;
                accR += l->rQ * wgt; accG += l->gQ * wgt; accB += l->bQ * wgt;
              }
              int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
              if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
              if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
              if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
              uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
              uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
              uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
              rowP[r][x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
              OVERDRAW_COUNT(rowP[r], x);
            }
          }
          cur[r][0] += delta[r][0]; cur[r][1] += delta[r][1]; cur[r][2] += delta[r][2];
          cur[r][3] += delta[r][3]; cur[r][4] += delta[r][4];
        }
      }
      xb += 3;
    }
    for (int32_t r = 0; r < 3; r++) {
      if (xbN + 3 <= px1[r]) fillFull5(rowP[r], zrowP[r], xbN + 3, px1[r], cur[r], delta[r]);
    }
    sy += 3;
  }
}

static __attribute__((noinline)) void fillBlock4x4PosNr2(const BlkCtx5& c) {
  /* B5: B3 fill with the 2-iteration reciprocal (fastRecip3D2) — A/B mode.
   * Light sampled at a center pixel; per-block compact in-range light list
   * with precomputed Q10 unit directions. Self-contained: literal block
   * size, walker attributes, head/block/tail ranges; row/column bodies run
   * as xtensa hardware loops. */
  TriDraw3D* t = c.t;
  const Shade3D* shd = (t->shadeIdx >= 0) ? &shade3D[t->shadeIdx] : nullptr;
  const int slot = c.slot;
  const uint16_t* texPix = c.texPix;
  const uint16_t* nPix = c.nPix;
  const int32_t texW = c.texW, texH = c.texH, texMask = c.texMask;
  const bool keyed = c.keyed;
  const int32_t key = c.key;
  const int32_t syStart = c.syStart, syEnd = c.syEnd, syMid = c.syMid, syV0 = c.syV0, syV1 = c.syV1;
  const int32_t x0 = c.x0, x1 = c.x1, sAx = c.sAx, sBx = c.sBx, sCx = c.sCx;
  const float u0 = c.u0, v0 = c.v0, w0 = c.w0, u1 = c.u1, v1 = c.v1, w1 = c.w1;
  const float sAu = c.sAu, sAv = c.sAv, sAw = c.sAw, sBu = c.sBu, sBv = c.sBv, sBw = c.sBw;
  const float sCu = c.sCu, sCv = c.sCv, sCw = c.sCw;
  const float gx0 = c.gx0, gy0 = c.gy0, gx1 = c.gx1, gy1 = c.gy1;
  const float sAgx = c.sAgx, sAgy = c.sAgy, sBgx = c.sBgx, sBgy = c.sBgy, sCgx = c.sCgx, sCgy = c.sCgy;
  const float stepUpU = c.stepUpU, stepUpV = c.stepUpV, stepUpW = c.stepUpW;
  const float stepUpPX = c.stepUpPX, stepUpPY = c.stepUpPY;
  const float stepDnU = c.stepDnU, stepDnV = c.stepDnV, stepDnW = c.stepDnW;
  const float stepDnPX = c.stepDnPX, stepDnPY = c.stepDnPY;

  /* Per-block compact light list: only in-range lights, directions pre-rotated
   * into tangent space (TBN^T * L) so the per-pixel loop is a tight
   * dot(n_tex, L') + accumulate — no per-pixel TBN matvec. Directional lights
   * fold in with att=1024 (wgt == ndl, identical to the old side-list path). */
  struct BlkL5 { int32_t att, ux, uy, uz, rQ, gQ, bQ; };
  BlkL5 blkL[LIGHT3D_LIMIT];
  const int32_t ambR = shd->hybAmb[0] << 10, ambG = shd->hybAmb[1] << 10, ambB = shd->hybAmb[2] << 10;
  const uint32_t lightMaskH = shd->lightMask;
  const bool zTestH = zTest3D[slot], zWriteH = zWrite3D[slot];
  /* Flat-normal draws: world -> tangent once per fill; TBN is orthogonal, so
   * dot(TBN^T n, TBN^T L) == dot(n, L). */
  int32_t nTanX = 0, nTanY = 0, nTanZ = 0;
  if (!c.nPix) {
    const int16_t (*tb0)[3] = shd->tbasQ10;
    int32_t wx = shd->nrmQ10[0], wy = shd->nrmQ10[1], wz = shd->nrmQ10[2];
    nTanX = (tb0[0][0] * wx + tb0[1][0] * wy + tb0[2][0] * wz) >> 10;
    nTanY = (tb0[0][1] * wx + tb0[1][1] * wy + tb0[2][1] * wz) >> 10;
    nTanZ = (tb0[0][2] * wx + tb0[1][2] * wy + tb0[2][2] * wz) >> 10;
  }
  auto rowState5 = [&](int32_t syR, int32_t* px0o, int32_t* px1o,
                       uint16_t** rowo, uint16_t** zrowo,
                       float* seed, float* delta) {
    bool lower = (syR >= syMid);
    int32_t kA = syR - syV0;
    int32_t kB = lower ? (syR - syV1) : (syR - syV0);
    int32_t xA = x0 + sAx * kA;
    int32_t xB = lower ? (x1 + sCx * kB) : (x0 + sBx * kB);
    bool bIsLeft = (xB < xA);
    int32_t xL = bIsLeft ? xB : xA;
    int32_t xR = bIsLeft ? xA : xB;
    int32_t px0 = (xL + 255) >> 8;
    if (px0 < vpL3D) px0 = vpL3D;
    int32_t px1 = xR >> 8;
    if (px1 >= vpR3D) px1 = vpR3D - 1;
    *px0o = px0;
    *px1o = px1;
    *rowo = fb3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot];
    *zrowo = zTest3D[slot] ? (stripZBuf3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot]) : nullptr;
    if (px0 > px1) return;
    float kaF = (float)kA, kbF = (float)kB;
    float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
    float auB, avB, awB, paxA, payA, paxB, payB;
    if (lower) {
      auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF;
      paxB = gx1 + sCgx * kbF; payB = gy1 + sCgy * kbF;
    } else {
      auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF;
      paxB = gx0 + sBgx * kbF; payB = gy0 + sBgy * kbF;
    }
    paxA = gx0 + sAgx * kaF; payA = gy0 + sAgy * kaF;
    float dUw = lower ? stepDnU : stepUpU;
    float dVw = lower ? stepDnV : stepUpV;
    float dW = lower ? stepDnW : stepUpW;
    float dPX = lower ? stepDnPX : stepUpPX;
    float dPY = lower ? stepDnPY : stepUpPY;
    int32_t span = xR - xL;
    int32_t dist = px0 * 256 - xL;
    if (dist < 0) dist = 0;
    if (span > 0 && dist > span) dist = span;
    float distF = (float)dist * 0.00390625f;
    seed[0] = (bIsLeft ? auB : auA) + dUw * distF;
    seed[1] = (bIsLeft ? avB : avA) + dVw * distF;
    seed[2] = (bIsLeft ? awB : awA) + dW * distF;
    seed[3] = (bIsLeft ? paxB : paxA) + dPX * distF;
    seed[4] = (bIsLeft ? payB : payA) + dPY * distF;
    delta[0] = dUw; delta[1] = dVw; delta[2] = dW; delta[3] = dPX; delta[4] = dPY;
  };

  /* Full per-pixel shading for rows/columns outside full blocks: the case-5
   * body with a shared walker (cur in/out, advanced in place). */
  auto fillFull5 = [&](uint16_t* rowP, uint16_t* zrowP, int32_t x0F, int32_t x1F,
                       float* cur, const float* delta) {
    for (int32_t x = x0F; x <= x1F; x++) {
      float f = (cur[2] > 1e-12f) ? fastRecip3D2(cur[2]) : 0.0f;
      if (!zTest3D[slot] || zPass3D(zrowP, x, f, zWrite3D[slot])) {
        int32_t uu = (int32_t)(cur[0] * f), vv = (int32_t)(cur[1] * f);
        int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
        if (texMask >= 0) { tx &= texMask; ty &= texMask; }
        else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
        uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
        if (!keyed || smp != key) {
          int32_t xQ5 = clamp3DI((int32_t)(cur[3] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t yQ5 = clamp3DI((int32_t)(cur[4] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t zQ5 = clamp3DI((int32_t)(f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t nvx, nvy, nvz;
          if (nPix) {
            uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
            int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
            int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
            int32_t nz = ((nrm & 31) - 15) << 6;
            const int16_t (*tb)[3] = shd->tbasQ10;
            nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
            nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
            nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
          } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
          int32_t accR = shd->hybAmb[0] << 10, accG = shd->hybAmb[1] << 10, accB = shd->hybAmb[2] << 10;
          uint32_t lm = shd->lightMask;
          while (lm) {
            int32_t sl = __builtin_ctz(lm);
            lm &= lm - 1;
            const Light3D* l = &lights3D[sl];
            if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
              int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
              if (ndl <= 0) continue;
              if (ndl > 1024) ndl = 1024;
              accR += l->rQ * ndl; accG += l->gQ * ndl; accB += l->bQ * ndl;
              continue;
            }
            int32_t dx = l->vxQ5 - xQ5;
            if (dx > l->rangeQ5 || dx < -l->rangeQ5) continue;
            int32_t dy = l->vyQ5 - yQ5;
            if (dy > l->rangeQ5 || dy < -l->rangeQ5) continue;
            int32_t dz = l->vzQ5 - zQ5;
            if (dz > l->rangeQ5 || dz < -l->rangeQ5) continue;
            uint32_t d2Q10 = (uint32_t)(dx*dx) + (uint32_t)(dy*dy) + (uint32_t)(dz*dz);
            if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
            uint32_t rs = w3dRsqrtQ24(d2Q10);
            int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
            int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
            if (att <= 0) continue;
            if (l->type == LIGHT3D_TYPE_SPOT) {
              int64_t db = (int64_t)dx * l->bwxQ10 + (int64_t)dy * l->bwyQ10 + (int64_t)dz * l->bwzQ10;
              int32_t ca = (int32_t)((-db * rs) >> 24);
              if (ca <= l->cosOuterQ10) continue;
              if (ca < l->cosInnerQ10) {
                int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
                if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
                int32_t ct2 = (ct * ct) >> 10;
                att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
                if (att <= 0) continue;
              }
            }
            int32_t dot = nvx * dx + nvy * dy + nvz * dz;
            int32_t ndl = (int32_t)(((int64_t)dot * rs) >> 24);
            if (ndl <= 0) continue;
            if (ndl > 1024) ndl = 1024;
            int32_t wgt = (ndl * att) >> 10;
            accR += l->rQ * wgt; accG += l->gQ * wgt; accB += l->bQ * wgt;
          }
          int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
          if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
          if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
          if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
          rowP[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
          OVERDRAW_COUNT(rowP, x);
        }
      }
      cur[0] += delta[0]; cur[1] += delta[1]; cur[2] += delta[2];
      cur[3] += delta[3]; cur[4] += delta[4];
    }
  };

  /* 4x4, position terms shared per block, nm + N*L per pixel. */
  int32_t sy = syStart;
  while (sy <= syEnd) {
    if ((sy & 3) != 0 || sy + 3 > syEnd) {
      int32_t px0, px1;
      uint16_t* rowP;
      uint16_t* zrowP;
      float seed[5], delta[5];
      rowState5(sy, &px0, &px1, &rowP, &zrowP, seed, delta);
      if (px0 <= px1) {
        if (perf3DEnabled) { perf3D.spans++; perf3D.pixels += (uint32_t)(px1 - px0 + 1); }
        float cur[5] = {seed[0], seed[1], seed[2], seed[3], seed[4]};
        fillFull5(rowP, zrowP, px0, px1, cur, delta);
      }
      sy++;
      continue;
    }
    int32_t px0[4], px1[4];
    uint16_t* rowP[4];
    uint16_t* zrowP[4];
    float seed[4][5], delta[4][5];
    bool coreOk = true;
    for (int32_t r = 0; r < 4; r++) {
      rowState5(sy + r, &px0[r], &px1[r], &rowP[r], &zrowP[r], seed[r], delta[r]);
      if (px0[r] > px1[r]) {
        coreOk = false;
      } else if (perf3DEnabled) {
        perf3D.spans++; perf3D.pixels += (uint32_t)(px1[r] - px0[r] + 1);
      }
    }
    int32_t coreL = 0, coreR = -1;
    if (coreOk) {
      coreL = px0[0] > px0[1] ? px0[0] : px0[1];
      coreL = coreL > px0[2] ? coreL : px0[2];
      coreL = coreL > px0[3] ? coreL : px0[3];
      coreR = px1[0] < px1[1] ? px1[0] : px1[1];
      coreR = coreR < px1[2] ? coreR : px1[2];
      coreR = coreR < px1[3] ? coreR : px1[3];
    }
    int32_t xb0 = coreOk ? ((coreL + 3) & ~3) : 1;
    int32_t xbN = coreOk ? (((coreR - 3) >> 2) << 2) : 0;
    if (!coreOk || xb0 > xbN) {
      for (int32_t r = 0; r < 4; r++) {
        if (px0[r] <= px1[r]) {
          float cur[5] = {seed[r][0], seed[r][1], seed[r][2], seed[r][3], seed[r][4]};
          fillFull5(rowP[r], zrowP[r], px0[r], px1[r], cur, delta[r]);
        }
      }
      sy += 4;
      continue;
    }
    float cur[4][5];
    for (int32_t r = 0; r < 4; r++) {
      cur[r][0] = seed[r][0]; cur[r][1] = seed[r][1]; cur[r][2] = seed[r][2];
      cur[r][3] = seed[r][3]; cur[r][4] = seed[r][4];
      if (px0[r] < xb0) fillFull5(rowP[r], zrowP[r], px0[r], xb0 - 1, cur[r], delta[r]);
    }
    int32_t xb = xb0;
    while (xb <= xbN) {
      /* Sample the shared light at a center pixel (row 1, col xb+1) instead
       * of the corner: position error stays symmetric inside the block. */
      int32_t cOff = xb + 1 - px0[1];
      float sw2 = seed[1][2] + (float)cOff * delta[1][2];
      float sw3 = seed[1][3] + (float)cOff * delta[1][3];
      float sw4 = seed[1][4] + (float)cOff * delta[1][4];
      float f0 = (sw2 > 1e-12f) ? fastRecip3D2(sw2) : 0.0f;
      int32_t xQ5 = clamp3DI((int32_t)(sw3 * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t yQ5 = clamp3DI((int32_t)(sw4 * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t zQ5 = clamp3DI((int32_t)(f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      const int16_t (*tb)[3] = shd->tbasQ10;
      int32_t blkN = 0;
      uint32_t lm = lightMaskH;
      while (lm) {
        int32_t sl = __builtin_ctz(lm);
        lm &= lm - 1;
        const Light3D* l = &lights3D[sl];
        int32_t wx, wy, wz, att = 1024;
        if (l->type != LIGHT3D_TYPE_DIRECTIONAL) {
          int32_t ddx = l->vxQ5 - xQ5;
          if (ddx > l->rangeQ5 || ddx < -l->rangeQ5) continue;
          int32_t ddy = l->vyQ5 - yQ5;
          if (ddy > l->rangeQ5 || ddy < -l->rangeQ5) continue;
          int32_t ddz = l->vzQ5 - zQ5;
          if (ddz > l->rangeQ5 || ddz < -l->rangeQ5) continue;
          uint32_t d2Q10 = (uint32_t)(ddx*ddx) + (uint32_t)(ddy*ddy) + (uint32_t)(ddz*ddz);
          if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
          uint32_t rs = w3dRsqrtQ24(d2Q10);
          int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
          att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
          if (att <= 0) continue;
          if (l->type == LIGHT3D_TYPE_SPOT) {
            int64_t db = (int64_t)ddx * l->bwxQ10 + (int64_t)ddy * l->bwyQ10 + (int64_t)ddz * l->bwzQ10;
            int32_t ca = (int32_t)((-db * rs) >> 24);
            if (ca <= l->cosOuterQ10) continue;
            if (ca < l->cosInnerQ10) {
              int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
              if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
              int32_t ct2 = (ct * ct) >> 10;
              att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
              if (att <= 0) continue;
            }
          }
          wx = (int32_t)(((int64_t)ddx * rs + 8192) >> 14);
          wy = (int32_t)(((int64_t)ddy * rs + 8192) >> 14);
          wz = (int32_t)(((int64_t)ddz * rs + 8192) >> 14);
        } else {
          wx = -l->bwxQ10; wy = -l->bwyQ10; wz = -l->bwzQ10;
        }
        blkL[blkN].att = att;
        blkL[blkN].ux = (tb[0][0] * wx + tb[1][0] * wy + tb[2][0] * wz) >> 10;
        blkL[blkN].uy = (tb[0][1] * wx + tb[1][1] * wy + tb[2][1] * wz) >> 10;
        blkL[blkN].uz = (tb[0][2] * wx + tb[1][2] * wy + tb[2][2] * wz) >> 10;
        blkL[blkN].rQ = l->rQ; blkL[blkN].gQ = l->gQ; blkL[blkN].bQ = l->bQ;
        blkN++;
      }
      for (int32_t r = 0; r < 4; r++) {
        uint16_t* row = rowP[r];
        uint16_t* zrow = zrowP[r];
        float cu0 = cur[r][0], cu1 = cur[r][1], cu2 = cur[r][2];
        float cd0 = delta[r][0], cd1 = delta[r][1], cd2 = delta[r][2];
        for (int32_t c = 0; c < 4; c++) {
          int32_t x = xb + c;
          float f = (cu2 > 1e-12f) ? fastRecip3D2(cu2) : 0.0f;
          if (!zTestH || zPass3D(zrow, x, f, zWriteH)) {
            int32_t uu = (int32_t)(cu0 * f), vv = (int32_t)(cu1 * f);
            int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
            if (texMask >= 0) { tx &= texMask; ty &= texMask; }
            else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
            uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
            if (!keyed || smp != key) {
              int32_t nvx, nvy, nvz;
              if (nPix) {
                uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
                nvx = (((nrm >> 11) & 31) - 15) << 6;
                nvy = (((nrm >> 5) & 63) - 31) << 5;
                nvz = ((nrm & 31) - 15) << 6;
              } else { nvx = nTanX; nvy = nTanY; nvz = nTanZ; }
              int32_t accR = ambR, accG = ambG, accB = ambB;
              const BlkL5* Lp = blkL;
              for (int32_t li = 0; li < blkN; li++, Lp++) {
                int32_t dot = nvx * Lp->ux + nvy * Lp->uy + nvz * Lp->uz;
                int32_t ndl = dot >> 10;
                if (ndl <= 0) continue;
                if (ndl > 1024) ndl = 1024;
                int32_t wgt = (ndl * Lp->att) >> 10;
                accR += Lp->rQ * wgt; accG += Lp->gQ * wgt; accB += Lp->bQ * wgt;
              }
              int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
              if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
              if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
              if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
              uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
              uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
              uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
              row[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
              OVERDRAW_COUNT(row, x);
            }
          }
          cu0 += cd0; cu1 += cd1; cu2 += cd2;
        }
        cur[r][0] = cu0; cur[r][1] = cu1; cur[r][2] = cu2;
      }
      xb += 4;
    }
    for (int32_t r = 0; r < 4; r++) {
      if (xbN + 4 <= px1[r]) {
        float tOff = (float)(xbN + 4 - px0[r]);
        cur[r][3] = seed[r][3] + tOff * delta[r][3];
        cur[r][4] = seed[r][4] + tOff * delta[r][4];
        fillFull5(rowP[r], zrowP[r], xbN + 4, px1[r], cur[r], delta[r]);
      }
    }
    sy += 4;
  }
}

static __attribute__((noinline)) void fillBlock4x4Pos5(const BlkCtx5& c) {
  /* 4x4 block fill — position terms shared per block, nm + N*L per pixel.
   * Light sampled at a center pixel; per-block compact in-range light list
   * with precomputed Q10 unit directions. Self-contained: literal block
   * size, walker attributes, head/block/tail ranges; row/column bodies run
   * as xtensa hardware loops. */
  TriDraw3D* t = c.t;
  const Shade3D* shd = (t->shadeIdx >= 0) ? &shade3D[t->shadeIdx] : nullptr;
  const int slot = c.slot;
  const uint16_t* texPix = c.texPix;
  const uint16_t* nPix = c.nPix;
  const int32_t texW = c.texW, texH = c.texH, texMask = c.texMask;
  const bool keyed = c.keyed;
  const int32_t key = c.key;
  const int32_t syStart = c.syStart, syEnd = c.syEnd, syMid = c.syMid, syV0 = c.syV0, syV1 = c.syV1;
  const int32_t x0 = c.x0, x1 = c.x1, sAx = c.sAx, sBx = c.sBx, sCx = c.sCx;
  const float u0 = c.u0, v0 = c.v0, w0 = c.w0, u1 = c.u1, v1 = c.v1, w1 = c.w1;
  const float sAu = c.sAu, sAv = c.sAv, sAw = c.sAw, sBu = c.sBu, sBv = c.sBv, sBw = c.sBw;
  const float sCu = c.sCu, sCv = c.sCv, sCw = c.sCw;
  const float gx0 = c.gx0, gy0 = c.gy0, gx1 = c.gx1, gy1 = c.gy1;
  const float sAgx = c.sAgx, sAgy = c.sAgy, sBgx = c.sBgx, sBgy = c.sBgy, sCgx = c.sCgx, sCgy = c.sCgy;
  const float stepUpU = c.stepUpU, stepUpV = c.stepUpV, stepUpW = c.stepUpW;
  const float stepUpPX = c.stepUpPX, stepUpPY = c.stepUpPY;
  const float stepDnU = c.stepDnU, stepDnV = c.stepDnV, stepDnW = c.stepDnW;
  const float stepDnPX = c.stepDnPX, stepDnPY = c.stepDnPY;

  /* Per-block compact light list: only in-range lights, directions pre-rotated
   * into tangent space (TBN^T * L) so the per-pixel loop is a tight
   * dot(n_tex, L') + accumulate — no per-pixel TBN matvec. Directional lights
   * fold in with att=1024 (wgt == ndl, identical to the old side-list path). */
  struct BlkL5 { int32_t att, ux, uy, uz, rQ, gQ, bQ; };
  BlkL5 blkL[LIGHT3D_LIMIT];
  const int32_t ambR = shd->hybAmb[0] << 10, ambG = shd->hybAmb[1] << 10, ambB = shd->hybAmb[2] << 10;
  const uint32_t lightMaskH = shd->lightMask;
  const bool zTestH = zTest3D[slot], zWriteH = zWrite3D[slot];
  /* Flat-normal draws: world -> tangent once per fill; TBN is orthogonal, so
   * dot(TBN^T n, TBN^T L) == dot(n, L). */
  int32_t nTanX = 0, nTanY = 0, nTanZ = 0;
  if (!c.nPix) {
    const int16_t (*tb0)[3] = shd->tbasQ10;
    int32_t wx = shd->nrmQ10[0], wy = shd->nrmQ10[1], wz = shd->nrmQ10[2];
    nTanX = (tb0[0][0] * wx + tb0[1][0] * wy + tb0[2][0] * wz) >> 10;
    nTanY = (tb0[0][1] * wx + tb0[1][1] * wy + tb0[2][1] * wz) >> 10;
    nTanZ = (tb0[0][2] * wx + tb0[1][2] * wy + tb0[2][2] * wz) >> 10;
  }
  auto rowState5 = [&](int32_t syR, int32_t* px0o, int32_t* px1o,
                       uint16_t** rowo, uint16_t** zrowo,
                       float* seed, float* delta) {
    bool lower = (syR >= syMid);
    int32_t kA = syR - syV0;
    int32_t kB = lower ? (syR - syV1) : (syR - syV0);
    int32_t xA = x0 + sAx * kA;
    int32_t xB = lower ? (x1 + sCx * kB) : (x0 + sBx * kB);
    bool bIsLeft = (xB < xA);
    int32_t xL = bIsLeft ? xB : xA;
    int32_t xR = bIsLeft ? xA : xB;
    int32_t px0 = (xL + 255) >> 8;
    if (px0 < vpL3D) px0 = vpL3D;
    int32_t px1 = xR >> 8;
    if (px1 >= vpR3D) px1 = vpR3D - 1;
    *px0o = px0;
    *px1o = px1;
    *rowo = fb3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot];
    *zrowo = zTest3D[slot] ? (stripZBuf3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot]) : nullptr;
    if (px0 > px1) return;
    float kaF = (float)kA, kbF = (float)kB;
    float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
    float auB, avB, awB, paxA, payA, paxB, payB;
    if (lower) {
      auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF;
      paxB = gx1 + sCgx * kbF; payB = gy1 + sCgy * kbF;
    } else {
      auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF;
      paxB = gx0 + sBgx * kbF; payB = gy0 + sBgy * kbF;
    }
    paxA = gx0 + sAgx * kaF; payA = gy0 + sAgy * kaF;
    float dUw = lower ? stepDnU : stepUpU;
    float dVw = lower ? stepDnV : stepUpV;
    float dW = lower ? stepDnW : stepUpW;
    float dPX = lower ? stepDnPX : stepUpPX;
    float dPY = lower ? stepDnPY : stepUpPY;
    int32_t span = xR - xL;
    int32_t dist = px0 * 256 - xL;
    if (dist < 0) dist = 0;
    if (span > 0 && dist > span) dist = span;
    float distF = (float)dist * 0.00390625f;
    seed[0] = (bIsLeft ? auB : auA) + dUw * distF;
    seed[1] = (bIsLeft ? avB : avA) + dVw * distF;
    seed[2] = (bIsLeft ? awB : awA) + dW * distF;
    seed[3] = (bIsLeft ? paxB : paxA) + dPX * distF;
    seed[4] = (bIsLeft ? payB : payA) + dPY * distF;
    delta[0] = dUw; delta[1] = dVw; delta[2] = dW; delta[3] = dPX; delta[4] = dPY;
  };

  /* Full per-pixel shading for rows/columns outside full blocks: the case-5
   * body with a shared walker (cur in/out, advanced in place). */
  auto fillFull5 = [&](uint16_t* rowP, uint16_t* zrowP, int32_t x0F, int32_t x1F,
                       float* cur, const float* delta) {
    for (int32_t x = x0F; x <= x1F; x++) {
      float f = (cur[2] > 1e-12f) ? fastRecip3D(cur[2]) : 0.0f;
      if (!zTest3D[slot] || zPass3D(zrowP, x, f, zWrite3D[slot])) {
        int32_t uu = (int32_t)(cur[0] * f), vv = (int32_t)(cur[1] * f);
        int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
        if (texMask >= 0) { tx &= texMask; ty &= texMask; }
        else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
        uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
        if (!keyed || smp != key) {
          int32_t xQ5 = clamp3DI((int32_t)(cur[3] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t yQ5 = clamp3DI((int32_t)(cur[4] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t zQ5 = clamp3DI((int32_t)(f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t nvx, nvy, nvz;
          if (nPix) {
            uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
            int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
            int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
            int32_t nz = ((nrm & 31) - 15) << 6;
            const int16_t (*tb)[3] = shd->tbasQ10;
            nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
            nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
            nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
          } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
          int32_t accR = shd->hybAmb[0] << 10, accG = shd->hybAmb[1] << 10, accB = shd->hybAmb[2] << 10;
          uint32_t lm = shd->lightMask;
          while (lm) {
            int32_t sl = __builtin_ctz(lm);
            lm &= lm - 1;
            const Light3D* l = &lights3D[sl];
            if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
              int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
              if (ndl <= 0) continue;
              if (ndl > 1024) ndl = 1024;
              accR += l->rQ * ndl; accG += l->gQ * ndl; accB += l->bQ * ndl;
              continue;
            }
            int32_t dx = l->vxQ5 - xQ5;
            if (dx > l->rangeQ5 || dx < -l->rangeQ5) continue;
            int32_t dy = l->vyQ5 - yQ5;
            if (dy > l->rangeQ5 || dy < -l->rangeQ5) continue;
            int32_t dz = l->vzQ5 - zQ5;
            if (dz > l->rangeQ5 || dz < -l->rangeQ5) continue;
            uint32_t d2Q10 = (uint32_t)(dx*dx) + (uint32_t)(dy*dy) + (uint32_t)(dz*dz);
            if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
            uint32_t rs = w3dRsqrtQ24(d2Q10);
            int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
            int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
            if (att <= 0) continue;
            if (l->type == LIGHT3D_TYPE_SPOT) {
              int64_t db = (int64_t)dx * l->bwxQ10 + (int64_t)dy * l->bwyQ10 + (int64_t)dz * l->bwzQ10;
              int32_t ca = (int32_t)((-db * rs) >> 24);
              if (ca <= l->cosOuterQ10) continue;
              if (ca < l->cosInnerQ10) {
                int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
                if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
                int32_t ct2 = (ct * ct) >> 10;
                att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
                if (att <= 0) continue;
              }
            }
            int32_t dot = nvx * dx + nvy * dy + nvz * dz;
            int32_t ndl = (int32_t)(((int64_t)dot * rs) >> 24);
            if (ndl <= 0) continue;
            if (ndl > 1024) ndl = 1024;
            int32_t wgt = (ndl * att) >> 10;
            accR += l->rQ * wgt; accG += l->gQ * wgt; accB += l->bQ * wgt;
          }
          int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
          if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
          if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
          if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
          rowP[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
          OVERDRAW_COUNT(rowP, x);
        }
      }
      cur[0] += delta[0]; cur[1] += delta[1]; cur[2] += delta[2];
      cur[3] += delta[3]; cur[4] += delta[4];
    }
  };

  /* 4x4, position terms shared per block, nm + N*L per pixel. */
  int32_t sy = syStart;
  while (sy <= syEnd) {
    if ((sy & 3) != 0 || sy + 3 > syEnd) {
      int32_t px0, px1;
      uint16_t* rowP;
      uint16_t* zrowP;
      float seed[5], delta[5];
      rowState5(sy, &px0, &px1, &rowP, &zrowP, seed, delta);
      if (px0 <= px1) {
        if (perf3DEnabled) { perf3D.spans++; perf3D.pixels += (uint32_t)(px1 - px0 + 1); }
        float cur[5] = {seed[0], seed[1], seed[2], seed[3], seed[4]};
        fillFull5(rowP, zrowP, px0, px1, cur, delta);
      }
      sy++;
      continue;
    }
    int32_t px0[4], px1[4];
    uint16_t* rowP[4];
    uint16_t* zrowP[4];
    float seed[4][5], delta[4][5];
    bool coreOk = true;
    for (int32_t r = 0; r < 4; r++) {
      rowState5(sy + r, &px0[r], &px1[r], &rowP[r], &zrowP[r], seed[r], delta[r]);
      if (px0[r] > px1[r]) {
        coreOk = false;
      } else if (perf3DEnabled) {
        perf3D.spans++; perf3D.pixels += (uint32_t)(px1[r] - px0[r] + 1);
      }
    }
    int32_t coreL = 0, coreR = -1;
    if (coreOk) {
      coreL = px0[0] > px0[1] ? px0[0] : px0[1];
      coreL = coreL > px0[2] ? coreL : px0[2];
      coreL = coreL > px0[3] ? coreL : px0[3];
      coreR = px1[0] < px1[1] ? px1[0] : px1[1];
      coreR = coreR < px1[2] ? coreR : px1[2];
      coreR = coreR < px1[3] ? coreR : px1[3];
    }
    int32_t xb0 = coreOk ? ((coreL + 3) & ~3) : 1;
    int32_t xbN = coreOk ? (((coreR - 3) >> 2) << 2) : 0;
    if (!coreOk || xb0 > xbN) {
      for (int32_t r = 0; r < 4; r++) {
        if (px0[r] <= px1[r]) {
          float cur[5] = {seed[r][0], seed[r][1], seed[r][2], seed[r][3], seed[r][4]};
          fillFull5(rowP[r], zrowP[r], px0[r], px1[r], cur, delta[r]);
        }
      }
      sy += 4;
      continue;
    }
    float cur[4][5];
    for (int32_t r = 0; r < 4; r++) {
      cur[r][0] = seed[r][0]; cur[r][1] = seed[r][1]; cur[r][2] = seed[r][2];
      cur[r][3] = seed[r][3]; cur[r][4] = seed[r][4];
      if (px0[r] < xb0) fillFull5(rowP[r], zrowP[r], px0[r], xb0 - 1, cur[r], delta[r]);
    }
    int32_t xb = xb0;
    while (xb <= xbN) {
      /* Sample the shared light at a center pixel (row 1, col xb+1) instead
       * of the corner: position error stays symmetric inside the block. */
      int32_t cOff = xb + 1 - px0[1];
      float sw2 = seed[1][2] + (float)cOff * delta[1][2];
      float sw3 = seed[1][3] + (float)cOff * delta[1][3];
      float sw4 = seed[1][4] + (float)cOff * delta[1][4];
      float f0 = (sw2 > 1e-12f) ? fastRecip3D(sw2) : 0.0f;
      int32_t xQ5 = clamp3DI((int32_t)(sw3 * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t yQ5 = clamp3DI((int32_t)(sw4 * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t zQ5 = clamp3DI((int32_t)(f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      const int16_t (*tb)[3] = shd->tbasQ10;
      int32_t blkN = 0;
      uint32_t lm = lightMaskH;
      while (lm) {
        int32_t sl = __builtin_ctz(lm);
        lm &= lm - 1;
        const Light3D* l = &lights3D[sl];
        int32_t wx, wy, wz, att = 1024;
        if (l->type != LIGHT3D_TYPE_DIRECTIONAL) {
          int32_t ddx = l->vxQ5 - xQ5;
          if (ddx > l->rangeQ5 || ddx < -l->rangeQ5) continue;
          int32_t ddy = l->vyQ5 - yQ5;
          if (ddy > l->rangeQ5 || ddy < -l->rangeQ5) continue;
          int32_t ddz = l->vzQ5 - zQ5;
          if (ddz > l->rangeQ5 || ddz < -l->rangeQ5) continue;
          uint32_t d2Q10 = (uint32_t)(ddx*ddx) + (uint32_t)(ddy*ddy) + (uint32_t)(ddz*ddz);
          if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
          uint32_t rs = w3dRsqrtQ24(d2Q10);
          int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
          att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
          if (att <= 0) continue;
          if (l->type == LIGHT3D_TYPE_SPOT) {
            int64_t db = (int64_t)ddx * l->bwxQ10 + (int64_t)ddy * l->bwyQ10 + (int64_t)ddz * l->bwzQ10;
            int32_t ca = (int32_t)((-db * rs) >> 24);
            if (ca <= l->cosOuterQ10) continue;
            if (ca < l->cosInnerQ10) {
              int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
              if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
              int32_t ct2 = (ct * ct) >> 10;
              att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
              if (att <= 0) continue;
            }
          }
          wx = (int32_t)(((int64_t)ddx * rs + 8192) >> 14);
          wy = (int32_t)(((int64_t)ddy * rs + 8192) >> 14);
          wz = (int32_t)(((int64_t)ddz * rs + 8192) >> 14);
        } else {
          wx = -l->bwxQ10; wy = -l->bwyQ10; wz = -l->bwzQ10;
        }
        blkL[blkN].att = att;
        blkL[blkN].ux = (tb[0][0] * wx + tb[1][0] * wy + tb[2][0] * wz) >> 10;
        blkL[blkN].uy = (tb[0][1] * wx + tb[1][1] * wy + tb[2][1] * wz) >> 10;
        blkL[blkN].uz = (tb[0][2] * wx + tb[1][2] * wy + tb[2][2] * wz) >> 10;
        blkL[blkN].rQ = l->rQ; blkL[blkN].gQ = l->gQ; blkL[blkN].bQ = l->bQ;
        blkN++;
      }
      for (int32_t r = 0; r < 4; r++) {
        uint16_t* row = rowP[r];
        uint16_t* zrow = zrowP[r];
        float cu0 = cur[r][0], cu1 = cur[r][1], cu2 = cur[r][2];
        float cd0 = delta[r][0], cd1 = delta[r][1], cd2 = delta[r][2];
        for (int32_t c = 0; c < 4; c++) {
          int32_t x = xb + c;
          float f = (cu2 > 1e-12f) ? fastRecip3D(cu2) : 0.0f;
          if (!zTestH || zPass3D(zrow, x, f, zWriteH)) {
            int32_t uu = (int32_t)(cu0 * f), vv = (int32_t)(cu1 * f);
            int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
            if (texMask >= 0) { tx &= texMask; ty &= texMask; }
            else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
            uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
            if (!keyed || smp != key) {
              int32_t nvx, nvy, nvz;
              if (nPix) {
                uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
                nvx = (((nrm >> 11) & 31) - 15) << 6;
                nvy = (((nrm >> 5) & 63) - 31) << 5;
                nvz = ((nrm & 31) - 15) << 6;
              } else { nvx = nTanX; nvy = nTanY; nvz = nTanZ; }
              int32_t accR = ambR, accG = ambG, accB = ambB;
              const BlkL5* Lp = blkL;
              for (int32_t li = 0; li < blkN; li++, Lp++) {
                int32_t dot = nvx * Lp->ux + nvy * Lp->uy + nvz * Lp->uz;
                int32_t ndl = dot >> 10;
                if (ndl <= 0) continue;
                if (ndl > 1024) ndl = 1024;
                int32_t wgt = (ndl * Lp->att) >> 10;
                accR += Lp->rQ * wgt; accG += Lp->gQ * wgt; accB += Lp->bQ * wgt;
              }
              int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
              if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
              if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
              if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
              uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
              uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
              uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
              row[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
              OVERDRAW_COUNT(row, x);
            }
          }
          cu0 += cd0; cu1 += cd1; cu2 += cd2;
        }
        cur[r][0] = cu0; cur[r][1] = cu1; cur[r][2] = cu2;
      }
      xb += 4;
    }
    for (int32_t r = 0; r < 4; r++) {
      if (xbN + 4 <= px1[r]) {
        float tOff = (float)(xbN + 4 - px0[r]);
        cur[r][3] = seed[r][3] + tOff * delta[r][3];
        cur[r][4] = seed[r][4] + tOff * delta[r][4];
        fillFull5(rowP[r], zrowP[r], xbN + 4, px1[r], cur[r], delta[r]);
      }
    }
    sy += 4;
  }
}

static __attribute__((noinline)) void fillBlock4x4PosSimd5(const BlkCtx5& c) {
  /* 4x4 block fill — position terms shared per block, nm + N*L per pixel.
   * Light sampled at a center pixel; per-block compact in-range light list
   * with precomputed Q10 unit directions. Self-contained: literal block
   * size, walker attributes, head/block/tail ranges; row/column bodies run
   * as xtensa hardware loops. */
  TriDraw3D* t = c.t;
  const Shade3D* shd = (t->shadeIdx >= 0) ? &shade3D[t->shadeIdx] : nullptr;
  const int slot = c.slot;
  const uint16_t* texPix = c.texPix;
  const uint16_t* nPix = c.nPix;
  const int32_t texW = c.texW, texH = c.texH, texMask = c.texMask;
  const bool keyed = c.keyed;
  const int32_t key = c.key;
  const int32_t syStart = c.syStart, syEnd = c.syEnd, syMid = c.syMid, syV0 = c.syV0, syV1 = c.syV1;
  const int32_t x0 = c.x0, x1 = c.x1, sAx = c.sAx, sBx = c.sBx, sCx = c.sCx;
  const float u0 = c.u0, v0 = c.v0, w0 = c.w0, u1 = c.u1, v1 = c.v1, w1 = c.w1;
  const float sAu = c.sAu, sAv = c.sAv, sAw = c.sAw, sBu = c.sBu, sBv = c.sBv, sBw = c.sBw;
  const float sCu = c.sCu, sCv = c.sCv, sCw = c.sCw;
  const float gx0 = c.gx0, gy0 = c.gy0, gx1 = c.gx1, gy1 = c.gy1;
  const float sAgx = c.sAgx, sAgy = c.sAgy, sBgx = c.sBgx, sBgy = c.sBgy, sCgx = c.sCgx, sCgy = c.sCgy;
  const float stepUpU = c.stepUpU, stepUpV = c.stepUpV, stepUpW = c.stepUpW;
  const float stepUpPX = c.stepUpPX, stepUpPY = c.stepUpPY;
  const float stepDnU = c.stepDnU, stepDnV = c.stepDnV, stepDnW = c.stepDnW;
  const float stepDnPX = c.stepDnPX, stepDnPY = c.stepDnPY;

  /* Per-block compact light list: only in-range lights, with the Q10 unit
   * direction precomputed per block, so the per-pixel loop is a tight
   * dot+accumulate — no mask iteration, no per-light type/att checks, no
   * 64-bit multiply. Directional lights (none in dragon) ride a side list. */
  struct BlkL5 { int32_t att, ux, uy, uz, rQ, gQ, bQ; };
  BlkL5 blkL[LIGHT3D_LIMIT];
  int32_t blkDir[LIGHT3D_LIMIT];
  const int32_t ambR = shd->hybAmb[0] << 10, ambG = shd->hybAmb[1] << 10, ambB = shd->hybAmb[2] << 10;
  const uint32_t lightMaskH = shd->lightMask;
  const bool zTestH = zTest3D[slot], zWriteH = zWrite3D[slot];
  auto rowState5 = [&](int32_t syR, int32_t* px0o, int32_t* px1o,
                       uint16_t** rowo, uint16_t** zrowo,
                       float* seed, float* delta) {
    bool lower = (syR >= syMid);
    int32_t kA = syR - syV0;
    int32_t kB = lower ? (syR - syV1) : (syR - syV0);
    int32_t xA = x0 + sAx * kA;
    int32_t xB = lower ? (x1 + sCx * kB) : (x0 + sBx * kB);
    bool bIsLeft = (xB < xA);
    int32_t xL = bIsLeft ? xB : xA;
    int32_t xR = bIsLeft ? xA : xB;
    int32_t px0 = (xL + 255) >> 8;
    if (px0 < vpL3D) px0 = vpL3D;
    int32_t px1 = xR >> 8;
    if (px1 >= vpR3D) px1 = vpR3D - 1;
    *px0o = px0;
    *px1o = px1;
    *rowo = fb3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot];
    *zrowo = zTest3D[slot] ? (stripZBuf3D[slot] + (syR - bandY03D[slot]) * fbW3D[slot]) : nullptr;
    if (px0 > px1) return;
    float kaF = (float)kA, kbF = (float)kB;
    float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
    float auB, avB, awB, paxA, payA, paxB, payB;
    if (lower) {
      auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF;
      paxB = gx1 + sCgx * kbF; payB = gy1 + sCgy * kbF;
    } else {
      auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF;
      paxB = gx0 + sBgx * kbF; payB = gy0 + sBgy * kbF;
    }
    paxA = gx0 + sAgx * kaF; payA = gy0 + sAgy * kaF;
    float dUw = lower ? stepDnU : stepUpU;
    float dVw = lower ? stepDnV : stepUpV;
    float dW = lower ? stepDnW : stepUpW;
    float dPX = lower ? stepDnPX : stepUpPX;
    float dPY = lower ? stepDnPY : stepUpPY;
    int32_t span = xR - xL;
    int32_t dist = px0 * 256 - xL;
    if (dist < 0) dist = 0;
    if (span > 0 && dist > span) dist = span;
    float distF = (float)dist * 0.00390625f;
    seed[0] = (bIsLeft ? auB : auA) + dUw * distF;
    seed[1] = (bIsLeft ? avB : avA) + dVw * distF;
    seed[2] = (bIsLeft ? awB : awA) + dW * distF;
    seed[3] = (bIsLeft ? paxB : paxA) + dPX * distF;
    seed[4] = (bIsLeft ? payB : payA) + dPY * distF;
    delta[0] = dUw; delta[1] = dVw; delta[2] = dW; delta[3] = dPX; delta[4] = dPY;
  };

  /* Full per-pixel shading for rows/columns outside full blocks: the case-5
   * body with a shared walker (cur in/out, advanced in place). */
  auto fillFull5 = [&](uint16_t* rowP, uint16_t* zrowP, int32_t x0F, int32_t x1F,
                       float* cur, const float* delta) {
    for (int32_t x = x0F; x <= x1F; x++) {
      float f = (cur[2] > 1e-12f) ? fastRecip3D(cur[2]) : 0.0f;
      if (!zTest3D[slot] || zPass3D(zrowP, x, f, zWrite3D[slot])) {
        int32_t uu = (int32_t)(cur[0] * f), vv = (int32_t)(cur[1] * f);
        int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
        if (texMask >= 0) { tx &= texMask; ty &= texMask; }
        else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
        uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
        if (!keyed || smp != key) {
          int32_t xQ5 = clamp3DI((int32_t)(cur[3] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t yQ5 = clamp3DI((int32_t)(cur[4] * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t zQ5 = clamp3DI((int32_t)(f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t nvx, nvy, nvz;
          if (nPix) {
            uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
            int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
            int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
            int32_t nz = ((nrm & 31) - 15) << 6;
            const int16_t (*tb)[3] = shd->tbasQ10;
            nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
            nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
            nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
          } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
          int32_t accR = shd->hybAmb[0] << 10, accG = shd->hybAmb[1] << 10, accB = shd->hybAmb[2] << 10;
          uint32_t lm = shd->lightMask;
          while (lm) {
            int32_t sl = __builtin_ctz(lm);
            lm &= lm - 1;
            const Light3D* l = &lights3D[sl];
            if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
              int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
              if (ndl <= 0) continue;
              if (ndl > 1024) ndl = 1024;
              accR += l->rQ * ndl; accG += l->gQ * ndl; accB += l->bQ * ndl;
              continue;
            }
            int32_t dx = l->vxQ5 - xQ5;
            if (dx > l->rangeQ5 || dx < -l->rangeQ5) continue;
            int32_t dy = l->vyQ5 - yQ5;
            if (dy > l->rangeQ5 || dy < -l->rangeQ5) continue;
            int32_t dz = l->vzQ5 - zQ5;
            if (dz > l->rangeQ5 || dz < -l->rangeQ5) continue;
            uint32_t d2Q10 = (uint32_t)(dx*dx) + (uint32_t)(dy*dy) + (uint32_t)(dz*dz);
            if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
            uint32_t rs = w3dRsqrtQ24(d2Q10);
            int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
            int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
            if (att <= 0) continue;
            if (l->type == LIGHT3D_TYPE_SPOT) {
              int64_t db = (int64_t)dx * l->bwxQ10 + (int64_t)dy * l->bwyQ10 + (int64_t)dz * l->bwzQ10;
              int32_t ca = (int32_t)((-db * rs) >> 24);
              if (ca <= l->cosOuterQ10) continue;
              if (ca < l->cosInnerQ10) {
                int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
                if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
                int32_t ct2 = (ct * ct) >> 10;
                att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
                if (att <= 0) continue;
              }
            }
            int32_t dot = nvx * dx + nvy * dy + nvz * dz;
            int32_t ndl = (int32_t)(((int64_t)dot * rs) >> 24);
            if (ndl <= 0) continue;
            if (ndl > 1024) ndl = 1024;
            int32_t wgt = (ndl * att) >> 10;
            accR += l->rQ * wgt; accG += l->gQ * wgt; accB += l->bQ * wgt;
          }
          int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
          if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
          if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
          if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
          rowP[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
          OVERDRAW_COUNT(rowP, x);
        }
      }
      cur[0] += delta[0]; cur[1] += delta[1]; cur[2] += delta[2];
      cur[3] += delta[3]; cur[4] += delta[4];
    }
  };

  /* 4x4, position terms shared per block, nm + N*L per pixel. */
  int32_t sy = syStart;
  while (sy <= syEnd) {
    if ((sy & 3) != 0 || sy + 3 > syEnd) {
      int32_t px0, px1;
      uint16_t* rowP;
      uint16_t* zrowP;
      float seed[5], delta[5];
      rowState5(sy, &px0, &px1, &rowP, &zrowP, seed, delta);
      if (px0 <= px1) {
        if (perf3DEnabled) { perf3D.spans++; perf3D.pixels += (uint32_t)(px1 - px0 + 1); }
        float cur[5] = {seed[0], seed[1], seed[2], seed[3], seed[4]};
        fillFull5(rowP, zrowP, px0, px1, cur, delta);
      }
      sy++;
      continue;
    }
    int32_t px0[4], px1[4];
    uint16_t* rowP[4];
    uint16_t* zrowP[4];
    float seed[4][5], delta[4][5];
    bool coreOk = true;
    for (int32_t r = 0; r < 4; r++) {
      rowState5(sy + r, &px0[r], &px1[r], &rowP[r], &zrowP[r], seed[r], delta[r]);
      if (px0[r] > px1[r]) {
        coreOk = false;
      } else if (perf3DEnabled) {
        perf3D.spans++; perf3D.pixels += (uint32_t)(px1[r] - px0[r] + 1);
      }
    }
    int32_t coreL = 0, coreR = -1;
    if (coreOk) {
      coreL = px0[0] > px0[1] ? px0[0] : px0[1];
      coreL = coreL > px0[2] ? coreL : px0[2];
      coreL = coreL > px0[3] ? coreL : px0[3];
      coreR = px1[0] < px1[1] ? px1[0] : px1[1];
      coreR = coreR < px1[2] ? coreR : px1[2];
      coreR = coreR < px1[3] ? coreR : px1[3];
    }
    int32_t xb0 = coreOk ? ((coreL + 3) & ~3) : 1;
    int32_t xbN = coreOk ? (((coreR - 3) >> 2) << 2) : 0;
    if (!coreOk || xb0 > xbN) {
      for (int32_t r = 0; r < 4; r++) {
        if (px0[r] <= px1[r]) {
          float cur[5] = {seed[r][0], seed[r][1], seed[r][2], seed[r][3], seed[r][4]};
          fillFull5(rowP[r], zrowP[r], px0[r], px1[r], cur, delta[r]);
        }
      }
      sy += 4;
      continue;
    }
    float cur[4][5];
    for (int32_t r = 0; r < 4; r++) {
      cur[r][0] = seed[r][0]; cur[r][1] = seed[r][1]; cur[r][2] = seed[r][2];
      cur[r][3] = seed[r][3]; cur[r][4] = seed[r][4];
      if (px0[r] < xb0) fillFull5(rowP[r], zrowP[r], px0[r], xb0 - 1, cur[r], delta[r]);
    }
    int16_t nvBuf[24] __attribute__((aligned(16)));
    int16_t lBuf[24] __attribute__((aligned(16)));
#if defined(ESP32)
    int16_t scratch[LIGHT3D_LIMIT * 8] __attribute__((aligned(16)));
#endif
    uint16_t smpBuf[8];
    uint8_t validBuf[8];
    int32_t xb = xb0;
    while (xb <= xbN) {
      /* Sample the shared light at a center pixel (row 1, col xb+1) instead
       * of the corner: position error stays symmetric inside the block. */
      float sw0 = cur[1][0] + delta[1][0];
      float sw1 = cur[1][1] + delta[1][1];
      float sw2 = cur[1][2] + delta[1][2];
      float sw3 = cur[1][3] + delta[1][3];
      float sw4 = cur[1][4] + delta[1][4];
      float f0 = (sw2 > 1e-12f) ? fastRecip3D(sw2) : 0.0f;
      int32_t xQ5 = clamp3DI((int32_t)(sw3 * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t yQ5 = clamp3DI((int32_t)(sw4 * f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t zQ5 = clamp3DI((int32_t)(f0 * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
      int32_t blkN = 0, dirN = 0;
      uint32_t lm = lightMaskH;
      while (lm) {
        int32_t sl = __builtin_ctz(lm);
        lm &= lm - 1;
        const Light3D* l = &lights3D[sl];
        if (l->type == LIGHT3D_TYPE_DIRECTIONAL) { blkDir[dirN++] = sl; continue; }
        int32_t ddx = l->vxQ5 - xQ5;
        if (ddx > l->rangeQ5 || ddx < -l->rangeQ5) continue;
        int32_t ddy = l->vyQ5 - yQ5;
        if (ddy > l->rangeQ5 || ddy < -l->rangeQ5) continue;
        int32_t ddz = l->vzQ5 - zQ5;
        if (ddz > l->rangeQ5 || ddz < -l->rangeQ5) continue;
        uint32_t d2Q10 = (uint32_t)(ddx*ddx) + (uint32_t)(ddy*ddy) + (uint32_t)(ddz*ddz);
        if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
        uint32_t rs = w3dRsqrtQ24(d2Q10);
        int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
        int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
        if (att <= 0) continue;
        if (l->type == LIGHT3D_TYPE_SPOT) {
          int64_t db = (int64_t)ddx * l->bwxQ10 + (int64_t)ddy * l->bwyQ10 + (int64_t)ddz * l->bwzQ10;
          int32_t ca = (int32_t)((-db * rs) >> 24);
          if (ca <= l->cosOuterQ10) continue;
          if (ca < l->cosInnerQ10) {
            int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
            if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
            int32_t ct2 = (ct * ct) >> 10;
            att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
            if (att <= 0) continue;
          }
        }
        blkL[blkN].att = att;
        blkL[blkN].ux = (int32_t)(((int64_t)ddx * rs + 8192) >> 14);
        blkL[blkN].uy = (int32_t)(((int64_t)ddy * rs + 8192) >> 14);
        blkL[blkN].uz = (int32_t)(((int64_t)ddz * rs + 8192) >> 14);
        blkL[blkN].rQ = l->rQ; blkL[blkN].gQ = l->gQ; blkL[blkN].bQ = l->bQ;
        blkN++;
      }
      if (dirN > 0) {
        g_b4ScalarBlocks++;
      for (int32_t r = 0; r < 4; r++) {
        uint16_t* row = rowP[r];
        uint16_t* zrow = zrowP[r];
        float cu0 = cur[r][0], cu1 = cur[r][1], cu2 = cur[r][2], cu3 = cur[r][3], cu4 = cur[r][4];
        float cd0 = delta[r][0], cd1 = delta[r][1], cd2 = delta[r][2], cd3 = delta[r][3], cd4 = delta[r][4];
        for (int32_t c = 0; c < 4; c++) {
          int32_t x = xb + c;
          float f = (cu2 > 1e-12f) ? fastRecip3D(cu2) : 0.0f;
          if (!zTestH || zPass3D(zrow, x, f, zWriteH)) {
            int32_t uu = (int32_t)(cu0 * f), vv = (int32_t)(cu1 * f);
            int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
            if (texMask >= 0) { tx &= texMask; ty &= texMask; }
            else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
            uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
            if (!keyed || smp != key) {
              int32_t nvx, nvy, nvz;
              if (nPix) {
                uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
                int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
                int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
                int32_t nz = ((nrm & 31) - 15) << 6;
                const int16_t (*tb)[3] = shd->tbasQ10;
                nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
                nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
                nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
              } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
              int32_t accR = ambR, accG = ambG, accB = ambB;
              const BlkL5* Lp = blkL;
              for (int32_t li = 0; li < blkN; li++, Lp++) {
                int32_t dot = nvx * Lp->ux + nvy * Lp->uy + nvz * Lp->uz;
                int32_t ndl = dot >> 10;
                if (ndl <= 0) continue;
                if (ndl > 1024) ndl = 1024;
                int32_t wgt = (ndl * Lp->att) >> 10;
                accR += Lp->rQ * wgt; accG += Lp->gQ * wgt; accB += Lp->bQ * wgt;
              }
              for (int32_t di = 0; di < dirN; di++) {
                const Light3D* l = &lights3D[blkDir[di]];
                int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
                if (ndl <= 0) continue;
                if (ndl > 1024) ndl = 1024;
                accR += l->rQ * ndl; accG += l->gQ * ndl; accB += l->bQ * ndl;
              }
              int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
              if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
              if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
              if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
              uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
              uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
              uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
              row[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
              OVERDRAW_COUNT(row, x);
            }
          }
          cu0 += cd0; cu1 += cd1; cu2 += cd2; cu3 += cd3; cu4 += cd4;
        }
        cur[r][0] = cu0; cur[r][1] = cu1; cur[r][2] = cu2; cur[r][3] = cu3; cur[r][4] = cu4;
      }
      } else {
        g_b4SimdBatches++;
        /* B4: 16-px block as 2 batches of 8 (rows 0-1, rows 2-3). Compute
         * pass writes normals straight into the aligned SIMD arrays (no
         * gather); one lighting call-set per batch; apply pass stores. No
         * per-pixel branch around the kernel — validity is a mask applied in
         * the scalar store loop. Directional lights (dirN>0) take the scalar
         * path above; dragon has none, so that branch is never taken. */
        for (int32_t batch = 0; batch < 2; batch++) {
          for (int32_t rr = 0; rr < 2; rr++) {
            int32_t r = batch * 2 + rr;
            uint16_t* zrow = zrowP[r];
            float cu0 = cur[r][0], cu1 = cur[r][1], cu2 = cur[r][2], cu3 = cur[r][3], cu4 = cur[r][4];
            float cd0 = delta[r][0], cd1 = delta[r][1], cd2 = delta[r][2], cd3 = delta[r][3], cd4 = delta[r][4];
            for (int32_t c = 0; c < 4; c++) {
              int32_t k = rr * 4 + c;
              int32_t x = xb + c;
              float f = (cu2 > 1e-12f) ? fastRecip3D(cu2) : 0.0f;
              bool zok = !zTestH || zPass3D(zrow, x, f, zWriteH);
              nvBuf[k] = 0; nvBuf[8 + k] = 0; nvBuf[16 + k] = 0;
              validBuf[k] = 0;
              if (zok) {
                int32_t uu = (int32_t)(cu0 * f), vv = (int32_t)(cu1 * f);
                int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
                if (texMask >= 0) { tx &= texMask; ty &= texMask; }
                else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
                uint32_t smp = __builtin_bswap16(texPix[ty * texW + tx]);
                smpBuf[k] = (uint16_t)smp;
                if (!keyed || smp != key) {
                  validBuf[k] = 1;
                  int32_t nvx, nvy, nvz;
                  if (nPix) {
                    uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
                    int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
                    int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
                    int32_t nz = ((nrm & 31) - 15) << 6;
                    const int16_t (*tb)[3] = shd->tbasQ10;
                    nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
                    nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
                    nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
                  } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
                  nvBuf[k] = (int16_t)nvx; nvBuf[8 + k] = (int16_t)nvy; nvBuf[16 + k] = (int16_t)nvz;
                }
              }
              cu0 += cd0; cu1 += cd1; cu2 += cd2; cu3 += cd3; cu4 += cd4;
            }
            cur[r][0] = cu0; cur[r][1] = cu1; cur[r][2] = cu2; cur[r][3] = cu3; cur[r][4] = cu4;
          }
#if defined(ESP32)
          w3dPhase1(nvBuf, blkL, blkN, scratch, w3dSimdConsts);
          w3dColor8(scratch, (const char*)blkL + 16, blkN, &shd->hybAmb[0], w3dSimdConsts, lBuf);
          w3dColor8(scratch, (const char*)blkL + 20, blkN, &shd->hybAmb[1], w3dSimdConsts, lBuf + 8);
          w3dColor8(scratch, (const char*)blkL + 24, blkN, &shd->hybAmb[2], w3dSimdConsts, lBuf + 16);
#else
          for (int32_t k = 0; k < 8; k++) {
            int32_t nvx = nvBuf[k], nvy = nvBuf[8 + k], nvz = nvBuf[16 + k];
            int32_t accR = ambR, accG = ambG, accB = ambB;
            const BlkL5* Lp = blkL;
            for (int32_t li = 0; li < blkN; li++, Lp++) {
              int32_t dot = nvx * Lp->ux + nvy * Lp->uy + nvz * Lp->uz;
              int32_t ndl = dot >> 10;
              if (ndl <= 0) continue;
              if (ndl > 1024) ndl = 1024;
              int32_t wgt = (ndl * Lp->att) >> 10;
              accR += Lp->rQ * wgt; accG += Lp->gQ * wgt; accB += Lp->bQ * wgt;
            }
            int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
            lBuf[k] = (int16_t)(lr < 0 ? 0 : (lr > 255 ? 255 : lr));
            lBuf[8 + k] = (int16_t)(lg < 0 ? 0 : (lg > 255 ? 255 : lg));
            lBuf[16 + k] = (int16_t)(lb < 0 ? 0 : (lb > 255 ? 255 : lb));
          }
#endif
          for (int32_t rr = 0; rr < 2; rr++) {
            int32_t r = batch * 2 + rr;
            uint16_t* row = rowP[r];
            for (int32_t c = 0; c < 4; c++) {
              int32_t k = rr * 4 + c;
              if (validBuf[k]) {
                int32_t x = xb + c;
                uint32_t smp = smpBuf[k];
                int32_t lr = lBuf[k], lg = lBuf[8 + k], lb = lBuf[16 + k];
                uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
                uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
                uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
                row[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5));
                OVERDRAW_COUNT(row, x);
              }
            }
          }
        }
      }
      xb += 4;
    }
    for (int32_t r = 0; r < 4; r++) {
      if (xbN + 4 <= px1[r]) fillFull5(rowP[r], zrowP[r], xbN + 4, px1[r], cur[r], delta[r]);
    }
    sy += 4;
  }
}

static void rasterTriPart3D(TriDraw3D* t, uint8_t i0, uint8_t i1, uint8_t i2, int slot) {
  const Shade3D* shd = (t->shadeIdx >= 0) ? &shade3D[t->shadeIdx] : nullptr;
  int32_t x0 = t->sx[i0], y0 = t->sy[i0];
  int32_t x1 = t->sx[i1], y1 = t->sy[i1];
  int32_t x2 = t->sx[i2], y2 = t->sy[i2];
  uint32_t c0 = t->color[i0], c1 = t->color[i1], c2 = t->color[i2];
  float u0 = t->ru[i0], v0 = t->rv[i0], w0 = t->rz[i0];
  float u1 = t->ru[i1], v1 = t->rv[i1], w1 = t->rz[i1];
  float u2 = t->ru[i2], v2 = t->rv[i2], w2 = t->rz[i2];
  uint8_t mode = t->mode;
  const uint16_t* texPix = t->tex;
  /* The scanline walk needs the vertices in y order; every per-vertex attribute
   * has to travel with its vertex, including the hybrid corner terms. */
  uint8_t hIdx[3] = {i0, i1, i2};
  if ((mode == 2 || mode == 3) && !texPix) mode = (mode == 2) ? 1 : 0;
  if ((mode == 4 || mode == 5 || mode == 6) && !texPix) mode = 2;

  /* wpos gradients feed the mode 5/6 lighting only; modes 0-4 never consume
   * them, and shd is null there (the old in-struct read was harmless garbage). */
  float gx0 = 0.0f, gy0 = 0.0f, gx1 = 0.0f, gy1 = 0.0f, gx2 = 0.0f, gy2 = 0.0f;
  if (mode >= 5) {
    gx0 = shd->wpos[i0][0]; gy0 = shd->wpos[i0][1];
    gx1 = shd->wpos[i1][0]; gy1 = shd->wpos[i1][1];
    gx2 = shd->wpos[i2][0]; gy2 = shd->wpos[i2][1];
  }

  if (y0 > y1) {
    int32_t tv; uint32_t tc; float tf;
    tv = x0; x0 = x1; x1 = tv;
    tv = y0; y0 = y1; y1 = tv;
    tf = u0; u0 = u1; u1 = tf;
    tf = v0; v0 = v1; v1 = tf;
    tf = w0; w0 = w1; w1 = tf;
    tc = c0; c0 = c1; c1 = tc;
    tf = gx0; gx0 = gx1; gx1 = tf;
    tf = gy0; gy0 = gy1; gy1 = tf;
    tv = hIdx[0]; hIdx[0] = hIdx[1]; hIdx[1] = (uint8_t)tv;
  }
  if (y1 > y2) {
    int32_t tv; uint32_t tc; float tf;
    tv = x1; x1 = x2; x2 = tv;
    tv = y1; y1 = y2; y2 = tv;
    tf = u1; u1 = u2; u2 = tf;
    tf = v1; v1 = v2; v2 = tf;
    tf = w1; w1 = w2; w2 = tf;
    tc = c1; c1 = c2; c2 = tc;
    tf = gx1; gx1 = gx2; gx2 = tf;
    tf = gy1; gy1 = gy2; gy2 = tf;
    tv = hIdx[1]; hIdx[1] = hIdx[2]; hIdx[2] = (uint8_t)tv;
  }
  if (y0 > y1) {
    int32_t tv; uint32_t tc; float tf;
    tv = x0; x0 = x1; x1 = tv;
    tv = y0; y0 = y1; y1 = tv;
    tf = u0; u0 = u1; u1 = tf;
    tf = v0; v0 = v1; v1 = tf;
    tf = w0; w0 = w1; w1 = tf;
    tc = c0; c0 = c1; c1 = tc;
    tf = gx0; gx0 = gx1; gx1 = tf;
    tf = gy0; gy0 = gy1; gy1 = tf;
    tv = hIdx[0]; hIdx[0] = hIdx[1]; hIdx[1] = (uint8_t)tv;
  }
  if (y2 - y0 <= 0) return;
  int32_t syStart = (y0 + 255) >> 8;
  if (syStart < vpT3D) syStart = vpT3D;
  if (syStart < bandY03D[slot]) syStart = bandY03D[slot];
  int32_t syEnd = y2 >> 8;
  if (syEnd >= vpB3D) syEnd = vpB3D - 1;
  if (syEnd >= bandY13D[slot]) syEnd = bandY13D[slot] - 1;
  if (syStart > syEnd) return;

  bool wantColor = (mode == 1 || mode == 2);
  bool wantUV = (mode >= 2 && mode <= 6);
  bool wantPos = (mode == 5 || mode == 6);
  bool wantHyb = (mode == 4);

  int32_t syV0 = (y0 + 255) >> 8;
  if (syV0 < 0) syV0 = 0;
  int32_t syV1 = (y1 + 255) >> 8;
  if (syV1 < 0) syV1 = 0;
  /* Half split and gradient-evaluation rows use the FULL-frame extent, not
   * the band: the per-half attribute step is constant in exact math but is
   * evaluated in float, so band-clamped evaluation rows would shift rounding
   * and break strip/full-frame parity. Band clamping stays on the scanline
   * loop bounds only. */
  int32_t syFullStart = (y0 + 255) >> 8;
  if (syFullStart < vpT3D) syFullStart = vpT3D;
  int32_t syFullEnd = y2 >> 8;
  if (syFullEnd >= vpB3D) syFullEnd = vpB3D - 1;
  int32_t syMid = (syV1 > syFullStart) ? syV1 : syFullStart;

  int32_t dy01 = y1 - y0;
  int32_t dy02 = y2 - y0;
  int32_t dy12 = y2 - y1;
  int32_t sAx = (dy02 > 0) ? ((x2 - x0) * 256) / dy02 : 0;
  int32_t sBx = (dy01 > 0) ? ((x1 - x0) * 256) / dy01 : 0;
  int32_t sCx = (dy12 > 0) ? ((x2 - x1) * 256) / dy12 : 0;

  int32_t r0 = 0, g0 = 0, b0 = 0, r1 = 0, g1 = 0, b1 = 0, r2 = 0, g2 = 0, b2 = 0;
  int32_t sAr = 0, sAg = 0, sAb = 0, sBr = 0, sBg = 0, sBb = 0, sCr = 0, sCg = 0, sCb = 0;
  if (wantColor) {
    unpackColor3D(c0, &r0, &g0, &b0);
    unpackColor3D(c1, &r1, &g1, &b1);
    unpackColor3D(c2, &r2, &g2, &b2);
    if (dy02 > 0) {
      sAr = ((r2 - r0) * 256) / dy02;
      sAg = ((g2 - g0) * 256) / dy02;
      sAb = ((b2 - b0) * 256) / dy02;
    }
    if (dy01 > 0) {
      sBr = ((r1 - r0) * 256) / dy01;
      sBg = ((g1 - g0) * 256) / dy01;
      sBb = ((b1 - b0) * 256) / dy01;
    }
    if (dy12 > 0) {
      sCr = ((r2 - r1) * 256) / dy12;
      sCg = ((g2 - g1) * 256) / dy12;
      sCb = ((b2 - b1) * 256) / dy12;
    }
  }
  float sAu = 0, sAv = 0, sAw = 0, sBu = 0, sBv = 0, sBw = 0, sCu = 0, sCv = 0, sCw = 0;
  if (wantUV) {
    if (dy02 > 0) {
      float inv = 256.0f * fastRecip3D((float)dy02);
      sAu = (u2 - u0) * inv; sAv = (v2 - v0) * inv; sAw = (w2 - w0) * inv;
    }
    if (dy01 > 0) {
      float inv = 256.0f * fastRecip3D((float)dy01);
      sBu = (u1 - u0) * inv; sBv = (v1 - v0) * inv; sBw = (w1 - w0) * inv;
    }
    if (dy12 > 0) {
      float inv = 256.0f * fastRecip3D((float)dy12);
      sCu = (u2 - u1) * inv; sCv = (v2 - v1) * inv; sCw = (w2 - w1) * inv;
    }
  } else if (zTest3D[slot]) {
    /* Early-Z: flat/Gouraud modes carry no UVs, but the depth test needs the
     * interpolated iz — W-only slopes (rz is populated for every mode). */
    if (dy02 > 0) {
      float inv = 256.0f * fastRecip3D((float)dy02);
      sAw = (w2 - w0) * inv;
    }
    if (dy01 > 0) {
      float inv = 256.0f * fastRecip3D((float)dy01);
      sBw = (w1 - w0) * inv;
    }
    if (dy12 > 0) {
      float inv = 256.0f * fastRecip3D((float)dy12);
      sCw = (w2 - w1) * inv;
    }
  }
  float sAgx = 0, sAgy = 0, sBgx = 0, sBgy = 0, sCgx = 0, sCgy = 0;
  if (wantPos) {
    if (dy02 > 0) {
      float inv = 256.0f * fastRecip3D((float)dy02);
      sAgx = (gx2 - gx0) * inv; sAgy = (gy2 - gy0) * inv;
    }
    if (dy01 > 0) {
      float inv = 256.0f * fastRecip3D((float)dy01);
      sBgx = (gx1 - gx0) * inv; sBgy = (gy1 - gy0) * inv;
    }
    if (dy12 > 0) {
      float inv = 256.0f * fastRecip3D((float)dy12);
      sCgx = (gx2 - gx1) * inv; sCgy = (gy2 - gy1) * inv;
    }
  }

  /* Screen-space interpolation is affine: both triangle edges start at the
   * same vertex, so a span's left-to-right attribute step is identical on
   * every scanline of one half and equals the ratio of the two edge slopes.
   * Evaluating the endpoint attributes at one representative scanline instead
   * gives 0/0 whenever that scanline is the half's apex row - which happens for
   * quads whose opposite edge lands on one subpixel row - and the steps would
   * stay zero, making every other scanline of that half sample one frozen
   * texel across its whole span. */
  int32_t stepUpR = 0, stepUpG = 0, stepUpB = 0, stepDnR = 0, stepDnG = 0, stepDnB = 0;
  float stepUpU = 0, stepUpV = 0, stepUpW = 0, stepDnU = 0, stepDnV = 0, stepDnW = 0;
  float stepUpPX = 0, stepUpPY = 0, stepDnPX = 0, stepDnPY = 0;
  float stepUpHY[3][3] = {{0}}, stepDnHY[3][3] = {{0}};
  int32_t sHyA[3][3] = {{0}}, sHyB[3][3] = {{0}}, sHyC[3][3] = {{0}};
  if (wantHyb) {
    if (dy02 > 0) for (int ch = 0; ch < 3; ch++) for (int kk = 0; kk < 3; kk++)
      sHyA[ch][kk] = ((int32_t)shd->hybV[hIdx[2]][ch][kk] - (int32_t)shd->hybV[hIdx[0]][ch][kk]) * 256 / dy02;
    if (dy01 > 0) for (int ch = 0; ch < 3; ch++) for (int kk = 0; kk < 3; kk++)
      sHyB[ch][kk] = ((int32_t)shd->hybV[hIdx[1]][ch][kk] - (int32_t)shd->hybV[hIdx[0]][ch][kk]) * 256 / dy01;
    if (dy12 > 0) for (int ch = 0; ch < 3; ch++) for (int kk = 0; kk < 3; kk++)
      sHyC[ch][kk] = ((int32_t)shd->hybV[hIdx[2]][ch][kk] - (int32_t)shd->hybV[hIdx[1]][ch][kk]) * 256 / dy12;
  }
  if (wantColor || wantUV || wantPos || wantHyb || zTest3D[slot]) {
    int32_t slopeUpX = sAx - sBx;
    if (slopeUpX != 0) {
      float invSlope = 256.0f * fastRecip3D((float)slopeUpX);
      if (wantColor) {
        stepUpR = (int32_t)((float)(sAr - sBr) * invSlope);
        stepUpG = (int32_t)((float)(sAg - sBg) * invSlope);
        stepUpB = (int32_t)((float)(sAb - sBb) * invSlope);
      }
      if (wantUV) {
        stepUpU = (sAu - sBu) * invSlope;
        stepUpV = (sAv - sBv) * invSlope;
        stepUpW = (sAw - sBw) * invSlope;
      } else if (zTest3D[slot]) {
        stepUpW = (sAw - sBw) * invSlope;
      }
      if (wantPos) {
        stepUpPX = (sAgx - sBgx) * invSlope;
        stepUpPY = (sAgy - sBgy) * invSlope;
      }
      if (wantHyb) {
        for (int ch = 0; ch < 3; ch++)
          for (int kk = 0; kk < 3; kk++)
            stepUpHY[ch][kk] = (float)(sHyA[ch][kk] - sHyB[ch][kk]) * invSlope;
      }
    }
    int32_t slopeDnX = sAx - sCx;
    if (slopeDnX != 0) {
      float invSlope = 256.0f * fastRecip3D((float)slopeDnX);
      if (wantColor) {
        stepDnR = (int32_t)((float)(sAr - sCr) * invSlope);
        stepDnG = (int32_t)((float)(sAg - sCg) * invSlope);
        stepDnB = (int32_t)((float)(sAb - sCb) * invSlope);
      }
      if (wantUV) {
        stepDnU = (sAu - sCu) * invSlope;
        stepDnV = (sAv - sCv) * invSlope;
        stepDnW = (sAw - sCw) * invSlope;
      } else if (zTest3D[slot]) {
        stepDnW = (sAw - sCw) * invSlope;
      }
      if (wantPos) {
        stepDnPX = (sAgx - sCgx) * invSlope;
        stepDnPY = (sAgy - sCgy) * invSlope;
      }
      if (wantHyb) {
        for (int ch = 0; ch < 3; ch++)
          for (int kk = 0; kk < 3; kk++)
            stepDnHY[ch][kk] = (float)(sHyA[ch][kk] - sHyC[ch][kk]) * invSlope;
      }
    }
  }

  uint16_t flat565 = 0;
  int32_t lightR5 = 31, lightG6 = 63, lightB5 = 31;
  if (mode == 0) {
    flat565 = __builtin_bswap16(rgbTo5653D(t->flatColor));
  } else if (mode == 3) {
    lightR5 = ((t->flatColor >> 16) & 0xFF) >> 3;
    lightG6 = ((t->flatColor >> 8) & 0xFF) >> 2;
    lightB5 = (t->flatColor & 0xFF) >> 3;
  }
  int32_t texW = t->texW, texH = t->texH, texMask = t->texMask;
#if ENGINE3D_TEXCACHE
  const int32_t texBytes3D = (texW > 0 && texH > 0) ? texW * texH * 2 : 0;
  texPix = texCacheGet3D(texPix, texBytes3D, slot);
  /* Modes 0-3 never read the normal map, and their shade slot keeps whatever
   * pointer the previous frame's shading-4/5/6 quad left there (shade3D is
   * malloc'd, not cleared). Fetching it hands a stale pointer to the cache copy
   * and memcpy faults, so only fetch what the mode below actually samples. */
  const uint16_t* normCache3D = (mode >= 4) ? texCacheGet3D(shd->normPix, texBytes3D, slot) : nullptr;
#else
  const uint16_t* normCache3D = shd ? shd->normPix : nullptr;
#endif
  int32_t key = t->keyColor;
  bool keyed = key >= 0;

  if (mode == 5 && g_blkMode3D != 0) {
    /* Block fills live in separate noinline functions (BlkCtx5) so this
     * function keeps its per-pixel code footprint. */
    BlkCtx5 c;
    c.t = t;
    c.slot = slot;
    c.texPix = texPix;
    c.nPix = normCache3D;
    c.texW = texW;
    c.texH = texH;
    c.texMask = texMask;
    c.keyed = keyed;
    c.key = key;
    c.syStart = syStart;
    c.syEnd = syEnd;
    c.syMid = syMid;
    c.syV0 = syV0;
    c.syV1 = syV1;
    c.x0 = x0;
    c.x1 = x1;
    c.sAx = sAx;
    c.sBx = sBx;
    c.sCx = sCx;
    c.u0 = u0; c.v0 = v0; c.w0 = w0;
    c.u1 = u1; c.v1 = v1; c.w1 = w1;
    c.sAu = sAu; c.sAv = sAv; c.sAw = sAw;
    c.sBu = sBu; c.sBv = sBv; c.sBw = sBw;
    c.sCu = sCu; c.sCv = sCv; c.sCw = sCw;
    c.gx0 = gx0; c.gy0 = gy0;
    c.gx1 = gx1; c.gy1 = gy1;
    c.sAgx = sAgx; c.sAgy = sAgy;
    c.sBgx = sBgx; c.sBgy = sBgy;
    c.sCgx = sCgx; c.sCgy = sCgy;
    c.stepUpU = stepUpU; c.stepUpV = stepUpV; c.stepUpW = stepUpW;
    c.stepUpPX = stepUpPX; c.stepUpPY = stepUpPY;
    c.stepDnU = stepDnU; c.stepDnV = stepDnV; c.stepDnW = stepDnW;
    c.stepDnPX = stepDnPX; c.stepDnPY = stepDnPY;
    if (g_blkMode3D == 1) fillBlock2x2Sum5(c);
    else if (g_blkMode3D == 2) fillBlock3x3Pos5(c);
    else if (g_blkMode3D == 4) fillBlock4x4PosSimd5(c);
    else if (g_blkMode3D == 5) fillBlock4x4PosNr2(c);
    else fillBlock4x4Pos5(c);
    return;
  }

  for (int32_t sy = syStart; sy <= syEnd; sy++) {
    bool lower = (sy >= syMid);
    int32_t kA = sy - syV0;
    int32_t kB = lower ? (sy - syV1) : (sy - syV0);
    int32_t xA = x0 + sAx * kA;
    int32_t xB = lower ? (x1 + sCx * kB) : (x0 + sBx * kB);
    bool bIsLeft = (xB < xA);
    int32_t xL = bIsLeft ? xB : xA;
    int32_t xR = bIsLeft ? xA : xB;

    int32_t px0 = (xL + 255) >> 8;
    if (px0 < vpL3D) px0 = vpL3D;
    int32_t px1 = xR >> 8;
    if (px1 >= vpR3D) px1 = vpR3D - 1;
    if (px0 > px1) continue;
    uint16_t* row = fb3D[slot] + (sy - bandY03D[slot]) * fbW3D[slot];
    uint16_t* zrow = zTest3D[slot] ? (stripZBuf3D[slot] + (sy - bandY03D[slot]) * fbW3D[slot]) : nullptr;
    int32_t span = xR - xL;
    int32_t dist = px0 * 256 - xL;
    if (dist < 0) dist = 0;
    if (span > 0 && dist > span) dist = span;
    if (perf3DEnabled) {
      perf3D.spans++;
      perf3D.pixels += (uint32_t)(px1 - px0 + 1);
    }

    switch (mode) {
      case 0: {
        if (zTest3D[slot]) {
          float awA = w0 + sAw * kA;
          float awB = lower ? (w1 + sCw * kB) : (w0 + sBw * kB);
          float curW = bIsLeft ? awB : awA;
          float dW = lower ? stepDnW : stepUpW;
          curW += dW * ((float)dist * 0.00390625f);
          for (int32_t x = px0; x <= px1; x++) {
            if (zPass3D(zrow, x, curW, zWrite3D[slot])) { row[x] = flat565; OVERDRAW_COUNT(row, x); }
            curW += dW;
          }
          break;
        }
        for (int32_t x = px0; x <= px1; x++) { row[x] = flat565; OVERDRAW_COUNT(row, x); }
        break;
      }
      case 1: {
        int32_t arA = r0 + sAr * kA, agA = g0 + sAg * kA, abA = b0 + sAb * kA;
        int32_t arB, agB, abB;
        if (lower) { arB = r1 + sCr * kB; agB = g1 + sCg * kB; abB = b1 + sCb * kB; }
        else { arB = r0 + sBr * kB; agB = g0 + sBg * kB; abB = b0 + sBb * kB; }
        int32_t dR = lower ? stepDnR : stepUpR;
        int32_t dG = lower ? stepDnG : stepUpG;
        int32_t dB = lower ? stepDnB : stepUpB;
        int32_t curR = (bIsLeft ? arB : arA) + ((dR * dist) >> 8);
        int32_t curG = (bIsLeft ? agB : agA) + ((dG * dist) >> 8);
        int32_t curB = (bIsLeft ? abB : abA) + ((dB * dist) >> 8);
        if (zTest3D[slot]) {
          float awA = w0 + sAw * kA;
          float awB = lower ? (w1 + sCw * kB) : (w0 + sBw * kB);
          float curW = bIsLeft ? awB : awA;
          float dW = lower ? stepDnW : stepUpW;
          curW += dW * ((float)dist * 0.00390625f);
          for (int32_t x = px0; x <= px1; x++) {
            if (zPass3D(zrow, x, curW, zWrite3D[slot])) {
              int32_t r8 = curR >> 8;
              int32_t g8 = curG >> 8;
              int32_t b8 = curB >> 8;
              if (r8 < 0) r8 = 0; else if (r8 > 255) r8 = 255;
              if (g8 < 0) g8 = 0; else if (g8 > 255) g8 = 255;
              if (b8 < 0) b8 = 0; else if (b8 > 255) b8 = 255;
              row[x] = __builtin_bswap16((uint16_t)(((r8 >> 3) << 11) | ((g8 >> 2) << 5) | (b8 >> 3))); OVERDRAW_COUNT(row, x);
            }
            curR += dR;
            curG += dG;
            curB += dB;
            curW += dW;
          }
          break;
        }
        for (int32_t x = px0; x <= px1; x++) {
          int32_t r8 = curR >> 8;
          int32_t g8 = curG >> 8;
          int32_t b8 = curB >> 8;
          if (r8 < 0) r8 = 0; else if (r8 > 255) r8 = 255;
          if (g8 < 0) g8 = 0; else if (g8 > 255) g8 = 255;
          if (b8 < 0) b8 = 0; else if (b8 > 255) b8 = 255;
          row[x] = __builtin_bswap16((uint16_t)(((r8 >> 3) << 11) | ((g8 >> 2) << 5) | (b8 >> 3))); OVERDRAW_COUNT(row, x);
          curR += dR;
          curG += dG;
          curB += dB;
        }
        break;
      }
      case 3: {
        float kaF = (float)kA, kbF = (float)kB;
        float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
        float auB, avB, awB;
        if (lower) { auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF; }
        else { auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF; }
        float curUw = bIsLeft ? auB : auA, curVw = bIsLeft ? avB : avA, curW = bIsLeft ? awB : awA;
        float dUw = lower ? stepDnU : stepUpU;
        float dVw = lower ? stepDnV : stepUpV;
        float dW = lower ? stepDnW : stepUpW;
        float distF = (float)dist * 0.00390625f;
        curUw += dUw * distF; curVw += dVw * distF; curW += dW * distF;
        for (int32_t x = px0; x <= px1; x++) {
          float f = (curW > 1e-12f) ? fastRecip3D(curW) : 0.0f;
          if (zTest3D[slot] && !zPass3D(zrow, x, f, zWrite3D[slot])) {
            curUw += dUw; curVw += dVw; curW += dW;
            continue;
          }
          uint32_t smp = sampleTexel3D(texPix, texW, texH, texMask, (int32_t)(curUw * f), (int32_t)(curVw * f));
          if (keyed) {
            if (smp == key) {
              curUw += dUw; curVw += dVw; curW += dW;
              continue;
            }
          }
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lightR5) >> 5;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lightG6) >> 6;
          uint32_t b5 = ((smp & 31) * (uint32_t)lightB5) >> 5;
          row[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5)); OVERDRAW_COUNT(row, x);
          curUw += dUw; curVw += dVw; curW += dW;
        }
        break;
      }
       case 4: { // texture modulated by Gouraud-interpolated directional light sums x per-pixel normal
        float kaF = (float)kA, kbF = (float)kB;
        float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
        float auB, avB, awB;
        if (lower) { auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF; }
        else { auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF; }
        float curUw = bIsLeft ? auB : auA, curVw = bIsLeft ? avB : avA, curW = bIsLeft ? awB : awA;
        float dUw = lower ? stepDnU : stepUpU;
        float dVw = lower ? stepDnV : stepUpV;
        float dW = lower ? stepDnW : stepUpW;
        float distF = (float)dist * 0.00390625f;
        curUw += dUw * distF; curVw += dVw * distF; curW += dW * distF;
        int32_t hyA[3][3], hyB[3][3];
        for (int ch = 0; ch < 3; ch++)
          for (int kk = 0; kk < 3; kk++) {
            hyA[ch][kk] = ((int32_t)shd->hybV[hIdx[0]][ch][kk] << 8) + sHyA[ch][kk] * kA;
            hyB[ch][kk] = lower ? (((int32_t)shd->hybV[hIdx[1]][ch][kk] << 8) + sHyC[ch][kk] * kB)
                                : (((int32_t)shd->hybV[hIdx[0]][ch][kk] << 8) + sHyB[ch][kk] * kB);
          }
        const float (*dHy)[3] = lower ? stepDnHY : stepUpHY;
        int32_t curHY[3][3];
        for (int ch = 0; ch < 3; ch++)
          for (int kk = 0; kk < 3; kk++) {
            float start = bIsLeft ? (float)hyB[ch][kk] : (float)hyA[ch][kk];
            curHY[ch][kk] = (int32_t)(start + dHy[ch][kk] * distF);
          }
        int32_t dHYi[3][3], errHY[3][3];
        for (int ch = 0; ch < 3; ch++)
          for (int kk = 0; kk < 3; kk++) {
            dHYi[ch][kk] = (int32_t)(dHy[ch][kk] * 256.0f + (dHy[ch][kk] >= 0.0f ? 0.5f : -0.5f));
            errHY[ch][kk] = 0;
          }
        const uint16_t* nPix = normCache3D;
        int32_t ambR = shd->hybAmb[0], ambG = shd->hybAmb[1], ambB = shd->hybAmb[2];
        for (int32_t x = px0; x <= px1; x++) {
          float f = (curW > 1e-12f) ? fastRecip3D(curW) : 0.0f;
          if (zTest3D[slot] && !zPass3D(zrow, x, f, zWrite3D[slot])) {
            curUw += dUw; curVw += dVw; curW += dW;
            for (int ch = 0; ch < 3; ch++) for (int kk = 0; kk < 3; kk++) {
              errHY[ch][kk] += dHYi[ch][kk];
              curHY[ch][kk] += errHY[ch][kk] >> 8;
              errHY[ch][kk] &= 255;
            }
            continue;
          }
          int32_t uu = (int32_t)(curUw * f), vv = (int32_t)(curVw * f);
          int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
          if (texMask >= 0) { tx &= texMask; ty &= texMask; }
          else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
          int32_t idx = ty * texW + tx;
          uint32_t smp = __builtin_bswap16(texPix[idx]);
          if (keyed) {
            if (smp == key) {
              curUw += dUw; curVw += dVw; curW += dW;
              for (int ch = 0; ch < 3; ch++) for (int kk = 0; kk < 3; kk++) {
                errHY[ch][kk] += dHYi[ch][kk];
                curHY[ch][kk] += errHY[ch][kk] >> 8;
                errHY[ch][kk] &= 255;
              }
              continue;
            }
          }
          int32_t nx, ny, nz;
          if (nPix) {
            uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
            nx = ((nrm >> 11) & 31) - 15;
            ny = ((nrm >> 5) & 63) - 31;
            nz = (nrm & 31) - 15;
          } else { nx = 0; ny = 0; nz = 16; }
          int32_t lr = ambR + ((curHY[0][0]*nx + curHY[0][1]*ny + curHY[0][2]*nz) >> 18);
          int32_t lg = ambG + ((curHY[1][0]*nx + curHY[1][1]*ny + curHY[1][2]*nz) >> 18);
          int32_t lb = ambB + ((curHY[2][0]*nx + curHY[2][1]*ny + curHY[2][2]*nz) >> 18);
          if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
          if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
          if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
          row[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5)); OVERDRAW_COUNT(row, x);
          curUw += dUw; curVw += dVw; curW += dW;
          for (int ch = 0; ch < 3; ch++) for (int kk = 0; kk < 3; kk++) {
            errHY[ch][kk] += dHYi[ch][kk];
            curHY[ch][kk] += errHY[ch][kk] >> 8;
            errHY[ch][kk] &= 255;
          }
        }
        break;
      }

      case 5: { // texture modulated by full per-pixel fixed-point light sums
        float kaF = (float)kA, kbF = (float)kB;
        float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
        float auB, avB, awB;
        if (lower) { auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF; }
        else { auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF; }
        float pwaxA = gx0 + sAgx * kaF, pwayA = gy0 + sAgy * kaF;
        float pwaxB, pwayB;
        if (lower) { pwaxB = gx1 + sCgx * kbF; pwayB = gy1 + sCgy * kbF; }
        else { pwaxB = gx0 + sBgx * kbF; pwayB = gy0 + sBgy * kbF; }
        float curUw = bIsLeft ? auB : auA, curVw = bIsLeft ? avB : avA, curW = bIsLeft ? awB : awA;
        float curXw = bIsLeft ? pwaxB : pwaxA, curYw = bIsLeft ? pwayB : pwayA;
        float dUw = lower ? stepDnU : stepUpU;
        float dVw = lower ? stepDnV : stepUpV;
        float dW = lower ? stepDnW : stepUpW;
        float dXw = lower ? stepDnPX : stepUpPX;
        float dYw = lower ? stepDnPY : stepUpPY;
        float distF = (float)dist * 0.00390625f;
        curUw += dUw * distF; curVw += dVw * distF; curW += dW * distF;
        curXw += dXw * distF; curYw += dYw * distF;
        const uint16_t* nPix = normCache3D;
        int32_t carR = 0, carG = 0, carB = 0;  // carried light for pixels that skip the loop
        for (int32_t x = px0; x <= px1; x++) {
          float f = (curW > 1e-12f) ? fastRecip3D(curW) : 0.0f;
          if (zTest3D[slot] && !zPass3D(zrow, x, f, zWrite3D[slot])) {
            curUw += dUw; curVw += dVw; curW += dW;
            curXw += dXw; curYw += dYw;
            continue;
          }
          int32_t uu = (int32_t)(curUw * f), vv = (int32_t)(curVw * f);
          int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
          if (texMask >= 0) { tx &= texMask; ty &= texMask; }
          else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
          int32_t idx = ty * texW + tx;
          uint32_t smp = __builtin_bswap16(texPix[idx]);
          if (keyed) {
            if (smp == key) {
              curUw += dUw; curVw += dVw; curW += dW;
              curXw += dXw; curYw += dYw;
              continue;
            }
          }
#if W3D_LIGHT_EVERY > 1
          // Span starts always compute: a carried value from another span/row
          // would seam instead of stepping.
          const bool lit3D = (x == px0) || ((x & (W3D_LIGHT_EVERY - 1)) == 0);
#else
          const bool lit3D = true;
#endif
          int32_t lr, lg, lb;
          if (!lit3D) {
            lr = carR; lg = carG; lb = carB;
          } else {
            int32_t xQ5 = clamp3DI((int32_t)(curXw * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
            int32_t yQ5 = clamp3DI((int32_t)(curYw * f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
            int32_t zQ5 = clamp3DI((int32_t)(f * 32.0f), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
            int32_t nvx, nvy, nvz;
            if (nPix) {
              uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
              int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
              int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
              int32_t nz = ((nrm & 31) - 15) << 6;
              const int16_t (*tb)[3] = shd->tbasQ10;
              nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
              nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
              nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
            } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
            int32_t accR = shd->hybAmb[0] << 10;
            int32_t accG = shd->hybAmb[1] << 10;
            int32_t accB = shd->hybAmb[2] << 10;
            uint32_t lm = shd->lightMask;
            while (lm) {
              int32_t slot = __builtin_ctz(lm);
              lm &= lm - 1;            const Light3D* l = &lights3D[slot];
              if (l->type == LIGHT3D_TYPE_DIRECTIONAL) {
                int32_t ndl = (nvx * -l->bwxQ10 + nvy * -l->bwyQ10 + nvz * -l->bwzQ10) >> 10;
                if (ndl <= 0) continue;
                if (ndl > 1024) ndl = 1024;
                accR += l->rQ * ndl; accG += l->gQ * ndl; accB += l->bQ * ndl;
                continue;
              }
              int32_t dx = l->vxQ5 - xQ5;
              if (dx > l->rangeQ5 || dx < -l->rangeQ5) continue;
              int32_t dy = l->vyQ5 - yQ5;
              if (dy > l->rangeQ5 || dy < -l->rangeQ5) continue;
              int32_t dz = l->vzQ5 - zQ5;
              if (dz > l->rangeQ5 || dz < -l->rangeQ5) continue;
              uint32_t d2Q10 = (uint32_t)(dx*dx) + (uint32_t)(dy*dy) + (uint32_t)(dz*dz);            if (d2Q10 >= (uint32_t)l->rangeSqQ10) continue;
              uint32_t rs = w3dRsqrtQ24(d2Q10);
              int32_t distQ5 = (int32_t)(((int64_t)d2Q10 * rs) >> 24);
              int32_t att = 1024 - (int32_t)(((int64_t)distQ5 * l->invRangeQ15) >> 10);
              if (att <= 0) continue;
              if (l->type == LIGHT3D_TYPE_SPOT) {
                int64_t db = (int64_t)dx * l->bwxQ10 + (int64_t)dy * l->bwyQ10 + (int64_t)dz * l->bwzQ10;
                int32_t ca = (int32_t)((-db * rs) >> 24); // (d.b)/dist as a Q10 cosine
                if (ca <= l->cosOuterQ10) continue;
                if (ca < l->cosInnerQ10) {
                  int32_t ct = ((ca - l->cosOuterQ10) * l->cosInvDeltaQ10) >> 10;
                  if (ct < 0) ct = 0; else if (ct > 1024) ct = 1024;
                  int32_t ct2 = (ct * ct) >> 10;
                  att = (att * ((ct2 * (3072 - 2 * ct)) >> 10)) >> 10;
                  if (att <= 0) continue;
                }
              }
              int32_t dot = nvx * dx + nvy * dy + nvz * dz;
              int32_t ndl = (int32_t)(((int64_t)dot * rs) >> 24);
              if (ndl <= 0) continue;
              if (ndl > 1024) ndl = 1024;
              int32_t w = (ndl * att) >> 10;            accR += l->rQ * w; accG += l->gQ * w; accB += l->bQ * w;
            }
            lr = accR >> 10;
            lg = accG >> 10;
            lb = accB >> 10;          if (lr < 0) lr = 0; else if (lr > 255) lr = 255;
            if (lg < 0) lg = 0; else if (lg > 255) lg = 255;
            if (lb < 0) lb = 0; else if (lb > 255) lb = 255;
            carR = lr; carG = lg; carB = lb;
          }
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
          row[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5)); OVERDRAW_COUNT(row, x);
          curUw += dUw; curVw += dVw; curW += dW;
          curXw += dXw; curYw += dYw;
        }
        break;
      }
      case 6: { // texture modulated by full per-pixel light sums, Q-format integer walk
        float kaF = (float)kA, kbF = (float)kB;
        float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
        float auB, avB, awB;
        if (lower) { auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF; }
        else { auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF; }
        float pwaxA = gx0 + sAgx * kaF, pwayA = gy0 + sAgy * kaF;
        float pwaxB, pwayB;
        if (lower) { pwaxB = gx1 + sCgx * kbF; pwayB = gy1 + sCgy * kbF; }
        else { pwaxB = gx0 + sBgx * kbF; pwayB = gy0 + sBgy * kbF; }
        /* Same interpolation points as raster 5 (scanline edge evaluation,
         * per-pixel steps, subpixel dist correction), quantised: Q10 attribute
         * walk, Q16 iz, integer reciprocal from the rsqrt seed table. iz clamps
         * to [8, 65535] Q16, bounding wQ^2 inside the rsqrt domain; z outside
         * [1, 8192] keeps the clamped reciprocal (A/B variant, not a twin). */
        int32_t curUwQ = w3dAttrQ10(bIsLeft ? auB : auA);
        int32_t curVwQ = w3dAttrQ10(bIsLeft ? avB : avA);
        int32_t curWQ = w3dQ16(bIsLeft ? awB : awA);
        int32_t curXwQ = w3dAttrQ10(bIsLeft ? pwaxB : pwaxA);
        int32_t curYwQ = w3dAttrQ10(bIsLeft ? pwayB : pwayA);
        int32_t dUwQ = w3dAttrQ10(lower ? stepDnU : stepUpU);
        int32_t dVwQ = w3dAttrQ10(lower ? stepDnV : stepUpV);
        int32_t dWQ = w3dQ16(lower ? stepDnW : stepUpW);
        int32_t dXwQ = w3dAttrQ10(lower ? stepDnPX : stepUpPX);
        int32_t dYwQ = w3dAttrQ10(lower ? stepDnPY : stepUpPY);
        curUwQ += (dUwQ * dist) >> 8; curVwQ += (dVwQ * dist) >> 8;
        curXwQ += (dXwQ * dist) >> 8; curYwQ += (dYwQ * dist) >> 8;
        const uint16_t* nPix = normCache3D;
        for (int32_t x = px0; x <= px1; x++) {
          int32_t wQ = curWQ;
          if (wQ < 8) wQ = 8; else if (wQ > 65535) wQ = 65535;
          uint32_t rq = w3dRsqrtQ24((uint32_t)wQ * (uint32_t)wQ); // 2^24/wQ: f in Q8
          if (zTest3D[slot] && !zPass3D(zrow, x, (float)rq * 0.00390625f, zWrite3D[slot])) {
            curUwQ += dUwQ; curVwQ += dVwQ; curWQ += dWQ;
            curXwQ += dXwQ; curYwQ += dYwQ;
            continue;
          }
          int32_t uu = (int32_t)(((int64_t)curUwQ * rq) >> 18);
          int32_t vv = (int32_t)(((int64_t)curVwQ * rq) >> 18);
          int32_t tx = (uu * texW) >> 16, ty = (vv * texH) >> 16;
          if (texMask >= 0) { tx &= texMask; ty &= texMask; }
          else { tx %= texW; if (tx < 0) tx += texW; ty %= texH; if (ty < 0) ty += texH; }
          int32_t idx = ty * texW + tx;
          uint32_t smp = __builtin_bswap16(texPix[idx]);
          if (keyed) {
            if (smp == key) {
              curUwQ += dUwQ; curVwQ += dVwQ; curWQ += dWQ;
              curXwQ += dXwQ; curYwQ += dYwQ;
              continue;
            }
          }
          int32_t xQ5 = clamp3DI((int32_t)(((int64_t)curXwQ * rq) >> 13), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t yQ5 = clamp3DI((int32_t)(((int64_t)curYwQ * rq) >> 13), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t zQ5 = clamp3DI((int32_t)(rq >> 3), -W3D_Q5_CLAMP, W3D_Q5_CLAMP);
          int32_t nvx, nvy, nvz;
          if (nPix) {
            uint32_t nrm = nmTexel3D(nPix, texW, texH, texMask, tx, ty, uu, vv);
            int32_t nx = (((nrm >> 11) & 31) - 15) << 6;
            int32_t ny = (((nrm >> 5) & 63) - 31) << 5;
            int32_t nz = ((nrm & 31) - 15) << 6;
            const int16_t (*tb)[3] = shd->tbasQ10;
            nvx = (tb[0][0]*nx + tb[1][0]*ny + tb[2][0]*nz) >> 10;
            nvy = (tb[0][1]*nx + tb[1][1]*ny + tb[2][1]*nz) >> 10;
            nvz = (tb[0][2]*nx + tb[1][2]*ny + tb[2][2]*nz) >> 10;
          } else { nvx = shd->nrmQ10[0]; nvy = shd->nrmQ10[1]; nvz = shd->nrmQ10[2]; }
          int32_t acc[3];
          w3dLightQ10(xQ5, yQ5, zQ5, nvx, nvy, nvz, shd->lightMask, shd->hybAmb, acc);
          int32_t lr = clamp3DI(acc[0] >> 10, 0, 255);
          int32_t lg = clamp3DI(acc[1] >> 10, 0, 255);
          int32_t lb = clamp3DI(acc[2] >> 10, 0, 255);
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)lr + 128) >> 8;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)lg + 128) >> 8;
          uint32_t b5 = ((smp & 31) * (uint32_t)lb + 128) >> 8;
          row[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5)); OVERDRAW_COUNT(row, x);
          curUwQ += dUwQ; curVwQ += dVwQ; curWQ += dWQ;
          curXwQ += dXwQ; curYwQ += dYwQ;
        }
        break;
      }

      default: { // mode 2: texture modulated by interpolated Gouraud light
        int32_t arA = r0 + sAr * kA, agA = g0 + sAg * kA, abA = b0 + sAb * kA;
        int32_t arB, agB, abB;
        if (lower) { arB = r1 + sCr * kB; agB = g1 + sCg * kB; abB = b1 + sCb * kB; }
        else { arB = r0 + sBr * kB; agB = g0 + sBg * kB; abB = b0 + sBb * kB; }
        float kaF = (float)kA, kbF = (float)kB;
        float auA = u0 + sAu * kaF, avA = v0 + sAv * kaF, awA = w0 + sAw * kaF;
        float auB, avB, awB;
        if (lower) { auB = u1 + sCu * kbF; avB = v1 + sCv * kbF; awB = w1 + sCw * kbF; }
        else { auB = u0 + sBu * kbF; avB = v0 + sBv * kbF; awB = w0 + sBw * kbF; }
        float curUw = bIsLeft ? auB : auA, curVw = bIsLeft ? avB : avA, curW = bIsLeft ? awB : awA;
        int32_t dR = lower ? stepDnR : stepUpR;
        int32_t dG = lower ? stepDnG : stepUpG;
        int32_t dB = lower ? stepDnB : stepUpB;
        float dUw = lower ? stepDnU : stepUpU;
        float dVw = lower ? stepDnV : stepUpV;
        float dW = lower ? stepDnW : stepUpW;
        float distF = (float)dist * 0.00390625f;
        int32_t curR = (bIsLeft ? arB : arA) + ((dR * dist) >> 8);
        int32_t curG = (bIsLeft ? agB : agA) + ((dG * dist) >> 8);
        int32_t curB = (bIsLeft ? abB : abA) + ((dB * dist) >> 8);
        curUw += dUw * distF; curVw += dVw * distF; curW += dW * distF;
        for (int32_t x = px0; x <= px1; x++) {
          int32_t r8 = curR >> 8;
          int32_t g8 = curG >> 8;
          int32_t b8 = curB >> 8;
          if (r8 < 0) r8 = 0; else if (r8 > 255) r8 = 255;
          if (g8 < 0) g8 = 0; else if (g8 > 255) g8 = 255;
          if (b8 < 0) b8 = 0; else if (b8 > 255) b8 = 255;
          float f = (curW > 1e-12f) ? fastRecip3D(curW) : 0.0f;
          if (zTest3D[slot] && !zPass3D(zrow, x, f, zWrite3D[slot])) {
            curR += dR; curG += dG; curB += dB;
            curUw += dUw; curVw += dVw; curW += dW;
            continue;
          }
          uint32_t smp = sampleTexel3D(texPix, texW, texH, texMask, (int32_t)(curUw * f), (int32_t)(curVw * f));
          if (keyed) {
            if (smp == key) {
              curR += dR; curG += dG; curB += dB;
              curUw += dUw; curVw += dVw; curW += dW;
              continue;
            }
          }
          uint32_t r5 = (((smp >> 11) & 31) * (uint32_t)(r8 >> 3)) >> 5;
          uint32_t g6 = (((smp >> 5) & 63) * (uint32_t)(g8 >> 2)) >> 6;
          uint32_t b5 = ((smp & 31) * (uint32_t)(b8 >> 3)) >> 5;
          row[x] = __builtin_bswap16((uint16_t)((r5 << 11) | (g6 << 5) | b5)); OVERDRAW_COUNT(row, x);
          curR += dR;
          curG += dG;
          curB += dB;
          curUw += dUw; curVw += dVw; curW += dW;
        }
        break;
      }
    }
  }
}

static void rasterTri3D(TriDraw3D* t, int slot) {
  rasterTriPart3D(t, 0, 1, 2, slot);
  if (t->vertexCount >= 4) rasterTriPart3D(t, 0, 2, 3, slot);
}

static void rasterBuckets3D(int slot) {
  if (zTest3D[slot]) {
    /* Early-Z (spec 4.5): opaque near->far, test-before-fetch, depth write;
     * keyed/transparent far->near afterwards with a read-only test, so their
     * back-to-front alpha order is unchanged. Plane-band quads are unkeyed
     * and ride the opaque pass; per-pixel depth resolves them against the
     * scene instead of the reserved-band paint-first rule. */
    zWrite3D[slot] = true;
    for (int32_t bucket = 0; bucket < BUCKET3D_COUNT; bucket++) {
      int16_t idx = bucketRevHeads3D[bucket];
      while (idx >= 0) {
        TriDraw3D* d = &drawList3D[idx];
        int16_t nextIdx = d->nextRev;
        if (d->keyColor < 0) rasterTri3D(d, slot);
        idx = nextIdx;
      }
    }
    zWrite3D[slot] = false;
    for (int32_t bucket = BUCKET3D_COUNT - 1; bucket >= 0; bucket--) {
      for (int32_t h = 0; h < 2; h++) {
        const int16_t* heads3D = h == 0 ? bucketHeads3D
                                : (w3dHelperChainsLive3D ? bucketHeadsHelper3D : nullptr);
        if (!heads3D) continue;
        int16_t idx = heads3D[bucket];
        while (idx >= 0) {
          TriDraw3D* d = &drawList3D[idx];
          int16_t nextIdx = d->next;
          if (d->keyColor >= 0) rasterTri3D(d, slot);
          idx = nextIdx;
        }
      }
    }
    return;
  }
  for (int32_t bucket = BUCKET3D_COUNT - 1; bucket >= 0; bucket--) {
    for (int32_t h = 0; h < 2; h++) {
      const int16_t* heads3D = h == 0 ? bucketHeads3D
                              : (w3dHelperChainsLive3D ? bucketHeadsHelper3D : nullptr);
      if (!heads3D) continue;
      int16_t idx = heads3D[bucket];
      while (idx >= 0) {
        TriDraw3D* d = &drawList3D[idx];
        int16_t nextIdx = d->next;
        rasterTri3D(d, slot);
        idx = nextIdx;
      }
    }
  }
}

/* The chain holds the painter-order subsequence of one strip's rows, so the
 * forward walk reproduces the bucket walk for that band; with early-Z the
 * opaque pass runs the chain backwards (near->far is the reversed painter
 * order, and restriction-to-a-strip commutes with reversal) and the keyed
 * pass runs it forward, matching rasterBuckets3D's two passes exactly. */
static void rasterStripChains3D(int32_t strip, int slot) {
  const int32_t off3D = (int32_t)stripChainOff3D[strip];
  const int32_t end3D = (int32_t)stripChainCnt3D[strip];
  if (zTest3D[slot]) {
    zWrite3D[slot] = true;
    for (int32_t k = end3D - 1; k >= off3D; k--) {
      TriDraw3D* d = &drawList3D[stripChain3D[k]];
      if (d->keyColor < 0) rasterTri3D(d, slot);
    }
    zWrite3D[slot] = false;
    for (int32_t k = off3D; k < end3D; k++) {
      TriDraw3D* d = &drawList3D[stripChain3D[k]];
      if (d->keyColor >= 0) rasterTri3D(d, slot);
    }
    return;
  }
  for (int32_t k = off3D; k < end3D; k++) {
    rasterTri3D(&drawList3D[stripChain3D[k]], slot);
  }
}

// Lazy strip-buffer pair (color + depth), shared by the 3D strip loop and the
// 2D-only frame present. Display geometry is fixed per game, so first use sizes
// them; the depth buffer is optional (painter fallback), the color buffer is not.
// The replay split may also take an alt color buffer for the core-0 helper;
// losing it only costs the split, never the frame.
static bool ensureStripBufs3D(int32_t w) {
  if (stripBufs3D[2] && stripBufs3D[3]) return true;  // the game-core pair is ready
  const size_t bytes = (size_t)w * H_STRIP3D * sizeof(uint16_t);
#if defined(ESP32) || defined(ESP_PLATFORM)
  for (int32_t i = 0; i < 4; i++) {
    if (stripBufs3D[i]) { stripBufPoolCount3D = i + 1; continue; }
    // 64-byte alignment: GDMA alignment constraints and cache-line exactness.
    stripBufs3D[i] = (uint16_t*)heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_INTERNAL);
    if (!stripBufs3D[i]) break;
    stripBufPoolCount3D = i + 1;
  }
  if (!stripBufs3D[2] || !stripBufs3D[3]) {
    Serial.println("engine3d: strip buffer allocation failed");
    return false;
  }
  if (!stripBufs3D[0] || !stripBufs3D[1]) {
    Serial.println("engine3d: rp strip pair incomplete; replay stays single-core");
  }
#else
  stripBufs3D[0] = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL);
  if (!stripBufs3D[0]) {
    Serial.println("engine3d: strip buffer allocation failed");
    return false;
  }
  stripBufPoolCount3D = 1;
#endif
  // Only after the color buffer succeeded: a retry must not orphan a zbuf the
  // previous failed attempt allocated (internal RAM is the tight resource).
  // One depth buffer per core slot; a lost slot only costs that core its early-Z.
  for (int c = 0; c < 2; c++) {
    stripZBuf3D[c] = (uint16_t*)heap_caps_malloc((size_t)w * H_STRIP3D * sizeof(uint16_t),
                                                 MALLOC_CAP_INTERNAL);
    if (!stripZBuf3D[c]) Serial.println("engine3d: depth buffer allocation failed; painter fallback");
  }
  return true;
}

#if defined(ESP32) || defined(ESP_PLATFORM)
/* The pair-mate's GDMA is two strips old (~13 ms >> the 0.51 ms transfer),
 * so the returned buffer is always idle — no wait, no lock (one task per
 * slot). The frame-end drain covers the cross-frame case; a panel failure
 * re-inits and clears the bus state, and the cursor simply keeps flipping
 * (a lost strip matches the existing panel-fail behavior). */
static inline uint16_t* selectStripBuf3D(int slot) {
  uint8_t& i = nextStripBuf3D[slot];
  uint16_t* buf = stripBufs3D[slot * 2 + i];
  i ^= 1;
  return buf;
}
#else
static inline uint16_t* selectStripBuf3D(int) { return stripBufs3D[0]; }
#endif

// Recorder overflow drops ops silently (a visible glitch with no trace);
// surface the per-frame drop count, throttled to once per second.
static void warnRecorderDrops3D() {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  if (!rec.pool || rec.dropped == 0) return;
  static uint32_t lastWarnMs3D = 0;
  uint32_t now = millis();
  if (lastWarnMs3D != 0 && now - lastWarnMs3D < 1000) return;
  lastWarnMs3D = now;
  Serial.printf("engine3d: dropped %lu recorder ops this frame (budget/pool exceeded)\n",
                (unsigned long)rec.dropped);
}

/* One strip of a 3D frame: BG pre-fill (dead when a recorded UNDER BG leads),
 * UNDER replay, the strip's depth clear, the chain/bucket raster, OVER replay,
 * async present. Perf deltas land in the caller's counters so the two-core
 * split never does a cross-core read-modify-write on perf3D. */
static void drawStrip3D(int32_t strip, int slot,
                        gfx2d::Gfx2DRecorder& rec, bool recFrame, bool bgCoversBand3D,
                        int32_t* fillUs3D, int32_t* replayUs3D, int32_t* rasterUs3D,
                        int32_t* presentUs3D) {
  uint16_t* buf = selectStripBuf3D(slot);
  const int32_t y0 = strip * H_STRIP3D;
  const int32_t y1 = (y0 + H_STRIP3D > SCREEN_HEIGHT) ? SCREEN_HEIGHT : (y0 + H_STRIP3D);
  gfx2d::Target t = gfx2d::makeTarget(buf, (int16_t)SCREEN_WIDTH, (int16_t)(y1 - y0));
  int64_t t0 = perf3DEnabled ? esp_timer_get_time() : 0;
  if (!bgCoversBand3D) gfx2d::fillScreen(t, stripBG3D);
  if (perf3DEnabled) *fillUs3D += (int32_t)(esp_timer_get_time() - t0);
  // Phase 4: 2D-below-3D content replays band-clipped before the raster,
  // so 3D paints over it exactly where geometry lands.
  if (recFrame) {
    t0 = perf3DEnabled ? esp_timer_get_time() : 0;
    gfx2d::gfxReplay(rec, t, gfx2d::GFX2D_PASS_UNDER, y0);
    if (perf3DEnabled) *replayUs3D += (int32_t)(esp_timer_get_time() - t0);
  }
  if (zTest3D[slot]) memset(stripZBuf3D[slot], 0xFF, (size_t)SCREEN_WIDTH * H_STRIP3D * sizeof(uint16_t));
  fb3D[slot] = buf;
  fbW3D[slot] = SCREEN_WIDTH;
  bandY03D[slot] = y0;
  bandY13D[slot] = y1;
  t0 = perf3DEnabled ? esp_timer_get_time() : 0;
  if (stripChainsReady3D) rasterStripChains3D(strip, slot);
  else rasterBuckets3D(slot);
  if (perf3DEnabled) *rasterUs3D += (int32_t)(esp_timer_get_time() - t0);
  // Phase 4 (spec 4.1 step 6): 2D above the world composites into the band
  // before present; the deferred frame guarantees OVER ops are recorded.
  if (recFrame) {
    t0 = perf3DEnabled ? esp_timer_get_time() : 0;
    gfx2d::gfxReplay(rec, t, gfx2d::GFX2D_PASS_OVER, y0);
    if (perf3DEnabled) *replayUs3D += (int32_t)(esp_timer_get_time() - t0);
  }
  bandY03D[slot] = 0;
  bandY13D[slot] = 0x7FFFFFFF;
  fb3D[slot] = nullptr;  // stray writes fail loudly instead of corrupting
  t0 = perf3DEnabled ? esp_timer_get_time() : 0;
  gfx2d::gfxBackendPresentStripAsync(0, y0, SCREEN_WIDTH, y1 - y0, buf);
  if (perf3DEnabled) *presentUs3D += (int32_t)(esp_timer_get_time() - t0);
}

/* One strip of a recorded 2D frame: BG pre-fill (dead when a recorded BG
 * leads), the all-layers band-clipped replay, then the async present. Perf
 * deltas land in the caller's counters so the two-core split never does a
 * cross-core read-modify-write on perf3D. */
static void replayStrip3D(int32_t strip, gfx2d::Gfx2DRecorder& rec,
                          bool bgFirst3D, int32_t* fillUs3D, int32_t* replayUs3D,
                          int32_t* presentUs3D) {
  uint16_t* buf = selectStripBuf3D(w3dRastSlot3D());
  const int32_t y0 = strip * H_STRIP3D;
  const int32_t y1 = (y0 + H_STRIP3D > SCREEN_HEIGHT) ? SCREEN_HEIGHT : (y0 + H_STRIP3D);
  gfx2d::Target t = gfx2d::makeTarget(buf, (int16_t)SCREEN_WIDTH, (int16_t)(y1 - y0));
  int64_t t0 = perf3DEnabled ? esp_timer_get_time() : 0;
  if (!bgFirst3D) gfx2d::fillScreen(t, stripBG3D);
  if (perf3DEnabled) *fillUs3D += (int32_t)(esp_timer_get_time() - t0);
  t0 = perf3DEnabled ? esp_timer_get_time() : 0;
  gfx2d::gfxReplay(rec, t, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, y0);
  if (perf3DEnabled) *replayUs3D += (int32_t)(esp_timer_get_time() - t0);
  t0 = perf3DEnabled ? esp_timer_get_time() : 0;
  gfx2d::gfxBackendPresentStripAsync(0, y0, SCREEN_WIDTH, y1 - y0, buf);
  if (perf3DEnabled) *presentUs3D += (int32_t)(esp_timer_get_time() - t0);
}

#if defined(ESP32) || defined(ESP_PLATFORM)
/* Two-core replay split: the core-0 helper renders/queues the odd strips while
 * the game core takes the even ones. The start handshake carries the frame mode
 * (w3dRpMode3D): 2D-only frames replay the recorder strips, 3D frames run the
 * full strip body (BG + UNDER/OVER replay + raster) on the helper side. Strips
 * are disjoint; each core renders into its OWN strip-buffer pair (select by
 * w3dRastSlot3D, flip per present) and the GDMA streams straight from it —
 * the pair-mate's transfer is always two strips old, so selection never waits
 * and neither core can touch a buffer the other core's GDMA reads. Depth
 * buffers stay per-core exclusive.
 *
 * The recorder pool and tracking arrays are PSRAM written by the game core
 * during record, and the 3D frames also hand over the draw list / bucket heads
 * / chain arena, so the hand-off carries the split-xf cache
 * legs: C2M flush on the writer side before the start give, M2C invalidate on
 * the helper side before its first read (plus every registered PSRAM texture
 * range, which a mid-game reload may have rewritten). M2C rejects unaligned
 * ranges, so the helper's legs round outward to whole cache lines; the pad can
 * only drop this core's clean copies (every core-0 PSRAM writer flushes before
 * hand-off), costing a refetch, never data. */
static bool w3dRpSplit3D = true;
static bool w3dRpTried3D = false;
static SemaphoreHandle_t w3dRpStart3D = nullptr;
static SemaphoreHandle_t w3dRpDone3D = nullptr;
static TaskHandle_t w3dRpTask3DHandle = nullptr;
// Frame mode carried by the start handshake: 0 = 2D-only replay (the helper
// replays all-layers strips), 1 = 3D frame (the helper runs the full 3D
// strip body). Internal-DRAM static written before the give, so no cache leg.
static int32_t w3dRpMode3D = 0;
static int32_t w3dRpReplayUs3D = 0;
static int32_t w3dRpRasterUs3D = 0;
static int32_t w3dRpPresentUs3D = 0;
static int32_t w3dRpFillUs3D = 0;
static int32_t w3dRpInvalUs3D = 0;
static int32_t w3dRpFailed3D = 0;

static bool w3dRpFlushRec3D(const gfx2d::Gfx2DRecorder& rec) {
  return (rec.cmdBytes == 0 || xfCacheFlush3D(rec.pool, rec.cmdBytes, "rp cmds C2M")) &&
         (rec.strUsed == 0 || xfCacheFlush3D(rec.pool + rec.cmdCap, rec.strUsed, "rp strs C2M")) &&
         (rec.layerCount[0] == 0 || xfCacheFlush3D(rec.layerList[0], rec.layerCount[0] * sizeof(uint16_t), "rp layer0 C2M")) &&
         (rec.layerCount[1] == 0 || xfCacheFlush3D(rec.layerList[1], rec.layerCount[1] * sizeof(uint16_t), "rp layer1 C2M")) &&
         xfCacheFlush3D(rec.opHeader, rec.cmdCount * sizeof(uint32_t), "rp opHeader C2M") &&
         xfCacheFlush3D(rec.opY0, rec.cmdCount * sizeof(int16_t), "rp opY0 C2M") &&
         xfCacheFlush3D(rec.opY1, rec.cmdCount * sizeof(int16_t), "rp opY1 C2M");
}

static bool w3dRpInvalRec3D(const gfx2d::Gfx2DRecorder& rec) {
  return (rec.cmdBytes == 0 || xfCacheInvalidate3D(rpFloor64_3D(rec.pool), rpPad64_3D(rec.pool, rec.cmdBytes), "rp cmds M2C")) &&
         (rec.strUsed == 0 || xfCacheInvalidate3D(rpFloor64_3D(rec.pool + rec.cmdCap), rpPad64_3D(rec.pool + rec.cmdCap, rec.strUsed), "rp strs M2C")) &&
         (rec.layerCount[0] == 0 || xfCacheInvalidate3D(rpFloor64_3D(rec.layerList[0]), rpPad64_3D(rec.layerList[0], rec.layerCount[0] * sizeof(uint16_t)), "rp layer0 M2C")) &&
         (rec.layerCount[1] == 0 || xfCacheInvalidate3D(rpFloor64_3D(rec.layerList[1]), rpPad64_3D(rec.layerList[1], rec.layerCount[1] * sizeof(uint16_t)), "rp layer1 M2C")) &&
         xfCacheInvalidate3D(rpFloor64_3D(rec.opHeader), rpPad64_3D(rec.opHeader, rec.cmdCount * sizeof(uint32_t)), "rp opHeader M2C") &&
         xfCacheInvalidate3D(rpFloor64_3D(rec.opY0), rpPad64_3D(rec.opY0, rec.cmdCount * sizeof(int16_t)), "rp opY0 M2C") &&
         xfCacheInvalidate3D(rpFloor64_3D(rec.opY1), rpPad64_3D(rec.opY1, rec.cmdCount * sizeof(int16_t)), "rp opY1 M2C");
}

/* 3D-frame legs on top of the recorder pool: the draw list, bucket heads and
 * chain arena are PSRAM the game core writes in updateWorld3D and
 * buildRevAndStripChains3D before the give. With the face-tail split this
 * covers the game-core half only — the helper half was flushed C2M by the
 * helper itself before its done signal, and the rp task's own copies of it
 * are clean-and-current (the helper shares this core's cache), so the M2C
 * legs below need no range for it either.
 * The chain range ends at the last strip's end offset, which is the arena total
 * once the offsets accumulated over every strip. */
static bool w3dRpFlushFrame3D(const gfx2d::Gfx2DRecorder& rec) {
  const size_t chainBytes = (size_t)stripChainCnt3D[STRIP3D_COUNT - 1] * sizeof(uint16_t);
  return w3dRpFlushRec3D(rec) &&
         (drawCount3D == 0 || xfCacheFlush3D(drawList3D, (size_t)drawCount3D * sizeof(TriDraw3D), "rp3 drawList C2M")) &&
         (shadeCount3D == 0 || xfCacheFlush3D(shade3D, (size_t)shadeCount3D * sizeof(Shade3D), "rp3 shade C2M")) &&
         xfCacheFlush3D(bucketHeads3D, sizeof(int16_t) * BUCKET3D_COUNT, "rp3 heads C2M") &&
         xfCacheFlush3D(bucketRevHeads3D, sizeof(int16_t) * BUCKET3D_COUNT, "rp3 revHeads C2M") &&
         (!stripChainsReady3D || chainBytes == 0 ||
          xfCacheFlush3D(stripChain3D, chainBytes, "rp3 chains C2M"));
}

/* Texture pixels live in the textures3D registry; the internal ones the raster
 * reads straight from, the PSRAM ones the raster path refetches through the
 * shared texcache, so drop core 0's clean copies of every registered range
 * each frame (a mid-game reload can reuse a slot at the same address). */
static bool w3dRpInvalTex3D() {
  for (int16_t i = 0; i < TEXTURE3D_LIMIT; i++) {
    const Texture3D* tex = &textures3D[i];
    if (!tex->inUse || !tex->pixels || esp_ptr_internal(tex->pixels)) continue;
    const size_t bytes = (size_t)tex->w * tex->h * sizeof(uint16_t);
    if (bytes == 0 ||
        !xfCacheInvalidate3D(rpFloor64_3D(tex->pixels), rpPad64_3D(tex->pixels, bytes), "rp3 tex M2C"))
      return false;
  }
  return true;
}

static bool w3dRpInvalFrame3D(const gfx2d::Gfx2DRecorder& rec) {
  const size_t chainBytes = (size_t)stripChainCnt3D[STRIP3D_COUNT - 1] * sizeof(uint16_t);
  return w3dRpInvalRec3D(rec) &&
         (drawCount3D == 0 || xfCacheInvalidate3D(rpFloor64_3D(drawList3D), rpPad64_3D(drawList3D, (size_t)drawCount3D * sizeof(TriDraw3D)), "rp3 drawList M2C")) &&
         (shadeCount3D == 0 || xfCacheInvalidate3D(rpFloor64_3D(shade3D), rpPad64_3D(shade3D, (size_t)shadeCount3D * sizeof(Shade3D)), "rp3 shade M2C")) &&
         xfCacheInvalidate3D(rpFloor64_3D(bucketHeads3D), rpPad64_3D(bucketHeads3D, sizeof(int16_t) * BUCKET3D_COUNT), "rp3 heads M2C") &&
         xfCacheInvalidate3D(rpFloor64_3D(bucketRevHeads3D), rpPad64_3D(bucketRevHeads3D, sizeof(int16_t) * BUCKET3D_COUNT), "rp3 revHeads M2C") &&
         (!stripChainsReady3D || chainBytes == 0 ||
          xfCacheInvalidate3D(rpFloor64_3D(stripChain3D), rpPad64_3D(stripChain3D, chainBytes), "rp3 chains M2C")) &&
         w3dRpInvalTex3D();
}

static void w3dRpTaskLoop3D(void*) {
  for (;;) {
    xSemaphoreTake(w3dRpStart3D, portMAX_DELAY);
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    int32_t replayUs3D = 0, rasterUs3D = 0, presentUs3D = 0;
    int32_t fillUs3D = 0, invalUs3D = 0;
    int64_t tInv = perf3DEnabled ? esp_timer_get_time() : 0;
    w3dRpFailed3D = 0;
    if (w3dRpMode3D == 1) {
      const bool recFrame = rec.pool && rec.cmdCount > 0;
      // A BG recorded as the first op fills the band in the UNDER pass before
      // raster, so the pre-fill is dead there; an OVER BG only runs after
      // raster, so those frames keep the pre-fill.
      const bool bgCoversBand3D = recFrame && rec.pool[0] == gfx2d::GFX2D_OP_BG &&
                                  rec.pool[1] == gfx2d::GFX2D_LAYER_UNDER;
      if (w3dRpInvalFrame3D(rec)) {
        if (perf3DEnabled) invalUs3D += (int32_t)(esp_timer_get_time() - tInv);
        const int slot = w3dRastSlot3D();
        zTest3D[slot] = zBufEnabled3D && stripZBuf3D[slot] != nullptr;
        for (int32_t s = 1; s < STRIP3D_COUNT; s += 2) {
          drawStrip3D(s, slot, rec, recFrame, bgCoversBand3D,
                      &fillUs3D, &replayUs3D, &rasterUs3D, &presentUs3D);
        }
        zTest3D[slot] = false;
      } else {
        if (perf3DEnabled) invalUs3D += (int32_t)(esp_timer_get_time() - tInv);
        w3dRpFailed3D = 1;  // nothing rendered; the game core redoes the odd strips
      }
    } else if (w3dRpInvalRec3D(rec)) {
      if (perf3DEnabled) invalUs3D += (int32_t)(esp_timer_get_time() - tInv);
      const bool bgFirst3D = rec.pool[0] == gfx2d::GFX2D_OP_BG;
      for (int32_t s = 1; s < STRIP3D_COUNT; s += 2) {
        replayStrip3D(s, rec, bgFirst3D, &fillUs3D, &replayUs3D, &presentUs3D);
      }
    } else {
      if (perf3DEnabled) invalUs3D += (int32_t)(esp_timer_get_time() - tInv);
      w3dRpFailed3D = 1;
    }
    w3dRpReplayUs3D = replayUs3D;
    w3dRpRasterUs3D = rasterUs3D;
    w3dRpPresentUs3D = presentUs3D;
    w3dRpFillUs3D = fillUs3D;
    w3dRpInvalUs3D = invalUs3D;
    xSemaphoreGive(w3dRpDone3D);
  }
}

// Created on the first split frame so single-core builds pay nothing.
static bool w3dRpReady3D() {
  if (w3dRpTask3DHandle) return true;
  if (w3dRpTried3D) return false;
  w3dRpTried3D = true;
  w3dRpStart3D = xSemaphoreCreateBinary();
  w3dRpDone3D = xSemaphoreCreateBinary();
  if (!w3dRpStart3D || !w3dRpDone3D) {
    Serial.println("engine3d replay split: semaphore creation failed");
    return false;
  }
  if (xTaskCreatePinnedToCore(w3dRpTaskLoop3D, "w3drp", 6144, nullptr, 1,
                              &w3dRpTask3DHandle, 0) != pdPASS) {
    w3dRpTask3DHandle = nullptr;
    Serial.println("engine3d replay split: helper task creation failed");
    return false;
  }
  return true;
}
#endif  // ESP32

/* Phase 3 strip compositor: per band, fill BG (FillSprite→BG), rasterize the
 * bucket walk clipped to the band, present the strip. No full framebuffer, no
 * coverage mask/gap fill — the BG fill makes every strip pixel valid. 2D
 * UNDER/OVER replay hooks land with the recorder wiring (Phase 4). */
static void drawWorld3DStrip3D() {
  warnRecorderDrops3D();
  int64_t perfT0 = perf3DEnabled ? esp_timer_get_time() : 0;
  // Fixed panel geometry; the host tft is never rotated to panel orientation,
  // so the constants are the geometry.
  const int32_t w = SCREEN_WIDTH;
  const int32_t h = SCREEN_HEIGHT;
  if (!ensureStripBufs3D(w)) return;
  resolveViewport3D(w, h);  // projection + clip stay full-frame
  const int slot = w3dRastSlot3D();
  fbH3D[slot] = h;
  zTest3D[slot] = zBufEnabled3D && stripZBuf3D[slot] != nullptr;
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  const bool recFrame = rec.pool && rec.cmdCount > 0;
  // A BG recorded as the first op fills the band in the UNDER pass before
  // raster, so the pre-fill is dead there; an OVER BG only runs after raster,
  // so those frames keep the pre-fill.
  const bool bgCoversBand3D = recFrame && rec.pool[0] == gfx2d::GFX2D_OP_BG &&
                              rec.pool[1] == gfx2d::GFX2D_LAYER_UNDER;
  int32_t replayUs3D = 0, rasterUs3D = 0, presentUs3D = 0;
  int32_t fillUs3D = 0, flushUs3D = 0, invalUs3D = 0;
#if defined(ESP32) || defined(ESP_PLATFORM)
  bool split3D = w3dRpSplit3D && stripBufs3D[0] && stripBufs3D[1] && w3dRpReady3D();
  int64_t tFlush = perf3DEnabled ? esp_timer_get_time() : 0;
  bool flushOk3D = !split3D || w3dRpFlushFrame3D(rec);
  if (perf3DEnabled) flushUs3D += (int32_t)(esp_timer_get_time() - tFlush);
  if (split3D && !flushOk3D) split3D = false;
  if (split3D) {
    // Internal-DRAM static: the helper reads it after the start take, no
    // cache leg needed.
    w3dRpMode3D = 1;
    if (xSemaphoreGive(w3dRpStart3D) != pdTRUE) {
      w3dRpSplit3D = false;  // a broken handshake means single-core from here on
      split3D = false;
    }
  }
  const int32_t step3D = split3D ? 2 : 1;
#else
  const int32_t step3D = 1;
#endif
  for (int32_t s = 0; s < STRIP3D_COUNT; s += step3D) {
    drawStrip3D(s, slot, rec, recFrame, bgCoversBand3D,
                &fillUs3D, &replayUs3D, &rasterUs3D, &presentUs3D);
  }
#if defined(ESP32) || defined(ESP_PLATFORM)
  if (split3D) {
    // Join before the drain: no replay or raster may still read the command
    // pool or the 3D streams when the next frame's update resets them.
    xSemaphoreTake(w3dRpDone3D, portMAX_DELAY);
    if (w3dRpFailed3D) {
      w3dRpSplit3D = false;
      for (int32_t s = 1; s < STRIP3D_COUNT; s += 2) {
        drawStrip3D(s, slot, rec, recFrame, bgCoversBand3D,
                    &fillUs3D, &replayUs3D, &rasterUs3D, &presentUs3D);
      }
    } else {
      replayUs3D += w3dRpReplayUs3D;
      rasterUs3D += w3dRpRasterUs3D;
      presentUs3D += w3dRpPresentUs3D;
    }
    fillUs3D += w3dRpFillUs3D;
    invalUs3D += w3dRpInvalUs3D;
  }
#endif
  if (perf3DEnabled) {
    perf3D.replayUs += replayUs3D;
    perf3D.rasterUs += rasterUs3D;
    perf3D.presentUs += presentUs3D;
    perf3D.fillUs += fillUs3D;
    perf3D.flushUs += flushUs3D;
    perf3D.invalUs += invalUs3D;
  }
  int64_t t0 = perf3DEnabled ? esp_timer_get_time() : 0;
  gfx2d::gfxBackendPresentDrain();
  if (perf3DEnabled) perf3D.presentUs += (int32_t)(esp_timer_get_time() - t0);
  zTest3D[slot] = false;
  if (perf3DEnabled) perf3D.drawUs += (int32_t)(esp_timer_get_time() - perfT0);
}

// 2D-only frame present (recorder-only path): replay the app recorder
// band-clipped into the strip buffer and present per band — no full framebuffer,
// no 3D. RenderWorld marks the UNDER/OVER boundary; a frame without it carries a
// single layer, so one record-order pass is the painter's order (fork-parity).
void presentRecordedFrame3D() {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  if (!rec.pool || rec.cmdCount == 0) return;
  warnRecorderDrops3D();
  if (!ensureStripBufs3D(SCREEN_WIDTH)) return;
  // The single all-layers pass runs a first-op BG before anything else, so
  // the pre-fill is dead there regardless of the BG's layer.
  const bool bgFirst3D = rec.pool[0] == gfx2d::GFX2D_OP_BG;
  int32_t replayUs3D = 0, presentUs3D = 0;
  int32_t fillUs3D = 0, flushUs3D = 0, invalUs3D = 0;
#if defined(ESP32) || defined(ESP_PLATFORM)
  bool splitRp3D = w3dRpSplit3D && stripBufs3D[0] && stripBufs3D[1] && w3dRpReady3D();
  int64_t tFlush = perf3DEnabled ? esp_timer_get_time() : 0;
  bool flushOk3D = !splitRp3D || w3dRpFlushRec3D(rec);
  if (perf3DEnabled) flushUs3D += (int32_t)(esp_timer_get_time() - tFlush);
  if (splitRp3D && !flushOk3D) splitRp3D = false;
  if (splitRp3D) {
    w3dRpMode3D = 0;  // 2D-only frame: the helper replays, no 3D streams
    if (xSemaphoreGive(w3dRpStart3D) != pdTRUE) {
      w3dRpSplit3D = false;  // a broken handshake means single-core from here on
      splitRp3D = false;
    }
  }
  const int32_t step3D = splitRp3D ? 2 : 1;
#else
  const int32_t step3D = 1;
#endif
  for (int32_t s = 0; s < STRIP3D_COUNT; s += step3D) {
    replayStrip3D(s, rec, bgFirst3D, &fillUs3D, &replayUs3D, &presentUs3D);
  }
#if defined(ESP32) || defined(ESP_PLATFORM)
  if (splitRp3D) {
    // Join before the drain: no replay may still read the command pool when
    // the next frame's gfxRecBG resets it.
    xSemaphoreTake(w3dRpDone3D, portMAX_DELAY);
    if (w3dRpFailed3D) {
      w3dRpSplit3D = false;
      for (int32_t s = 1; s < STRIP3D_COUNT; s += 2) {
        replayStrip3D(s, rec, bgFirst3D, &fillUs3D, &replayUs3D, &presentUs3D);
      }
    } else if (perf3DEnabled) {
      perf3D.replayUs += w3dRpReplayUs3D;
      perf3D.presentUs += w3dRpPresentUs3D;
    }
    if (perf3DEnabled) {
      fillUs3D += w3dRpFillUs3D;
      invalUs3D += w3dRpInvalUs3D;
    }
  }
#endif
  if (perf3DEnabled) {
    perf3D.replayUs += replayUs3D;
    perf3D.presentUs += presentUs3D;
    perf3D.fillUs += fillUs3D;
    perf3D.flushUs += flushUs3D;
    perf3D.invalUs += invalUs3D;
  }
  int64_t t0 = perf3DEnabled ? esp_timer_get_time() : 0;
  gfx2d::gfxBackendPresentDrain();
  if (perf3DEnabled) perf3D.presentUs += (int32_t)(esp_timer_get_time() - t0);
  gfx2d::gfxBackendPresentFrame();
}

void deferWorld3DFrame3D() {
  w3dFrameDeferred3D = true;
}

void setWorld3DBG3D(uint32_t color) {
  stripBG3D = color;
}

void setWorld3DZBuffer3D(bool enabled) {
  zBufEnabled3D = enabled;
}

void drawWorld3D() {
  if (!ensureWorld3D()) return;
#if ENGINE3D_OVERDRAW_STATS
  if (overdrawBuf3D) memset(overdrawBuf3D, 0, (size_t)320 * 240);
#endif
  drawWorld3DStrip3D();
  gfx2d::gfxBackendPresentFrame();
}

void initWorld3D() {
  ensureWorld3D();
}
