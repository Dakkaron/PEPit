#ifndef __ENGINE3D_H__
#define __ENGINE3D_H__
#include <Arduino.h>
#include "matrix.h"

/* Build-time engine toggles + screen geometry default HERE: the engine lib
 * is self-contained (no app headers), so -D overrides win and the values
 * mirror src/constants.h. */
#ifndef ENGINE3D_TEXCACHE
#define ENGINE3D_TEXCACHE 1  // 0 = bypass the IRAM texture cache
#endif
#ifndef W3D_PERF_DEBUG
#define W3D_PERF_DEBUG 0  // 0 = production (silent); 1 = per-second perf breakdown
#endif
#ifndef SCREEN_WIDTH
#define SCREEN_WIDTH 320
#endif
#ifndef SCREEN_HEIGHT
#define SCREEN_HEIGHT 240
#endif
#ifndef SCREEN_ROTATION
#define SCREEN_ROTATION 3
#endif

/*
 * Handles are globally unique per kind: pivots, cameras and lights are
 * entities sharing the entity handle space; mesh, texture and billboard handles
 * occupy their own ranges, so a handle only works with the function family it
 * came from. A mesh is object data; CreateEntity instantiates a visible entity.
 */
#define MESH3D_LIMIT 32
#define TEXTURE3D_LIMIT 64
#define ENTITY3D_LIMIT 128
#define LIGHT3D_LIMIT 8
#define CAMERA3D_LIMIT 4
#define BILLBOARD3D_LIMIT 64
#define PLANE3D_LIMIT 16

#define ENTITY3D_HANDLE_BASE 0
#define MESH3D_HANDLE_BASE ENTITY3D_LIMIT
#define TEXTURE3D_HANDLE_BASE (ENTITY3D_LIMIT + MESH3D_LIMIT)
#define BILLBOARD3D_HANDLE_BASE (ENTITY3D_LIMIT + MESH3D_LIMIT + TEXTURE3D_LIMIT)

#define MESH3D_MAX_VERTICES 24576
#define MESH3D_MAX_FACES 8192
#define WORLD3D_MAX_TRIANGLES 8192

// Entity kinds; returned handles are entity handles for pivot/camera/light/plane.
#define ENTITY3D_KIND_MESH 0
#define ENTITY3D_KIND_PIVOT 1
#define ENTITY3D_KIND_LIGHT 2
#define ENTITY3D_KIND_CAMERA 3
#define ENTITY3D_KIND_PLANE 4

#define LIGHT3D_TYPE_POINT 1
#define LIGHT3D_TYPE_SPOT 2
#define LIGHT3D_TYPE_DIRECTIONAL 4

// World shading modes (see SetShadingMode). HYBRID (1) and PERPIXEL_FP (3)
// were removed 2026-12-29 (glitchy / slower than the block-lighting options
// with no visual gain); the numbering stays stable — do not renumber.
//  VERTEX      today's pipeline: light is evaluated per vertex/quad center.
//  PERPIXEL    full per-pixel lighting: position, distance, cone and normal
//              per texel; float attribute interpolation, fixed-point light
//              sums. Textured meshes and planes only.
#define SHADING3D_VERTEX 0
#define SHADING3D_PERPIXEL 2

void initWorld3D();
void resetWorld3D();

int16_t loadMesh3D(String path);
int16_t createMesh3DCube();
int16_t createMesh3DSphere(float radius, uint8_t segments);
int16_t createMesh3DPlane(float width, float height);
bool freeMesh3D(int16_t handle);
bool getMeshStats3D(int16_t handle, uint16_t* vertexCount, uint16_t* faceCount);
void setMeshColor3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b);
// Self-illumination added to the light term, so a surface never goes dark.
void setMeshEmissive3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b);
void setMeshTexture3D(int16_t meshHandle, int16_t textureHandle);
void setMeshFlipped3D(int16_t handle, bool flipped);
// Normal map for a mesh: RGB565 texels encode tangent-space normals biased
// (R - 15, G - 31, B - 15) with unit scale 16/32/16, B highest = surface
// outward, so the flat normal (0,0,1) is the texel (15,31,31). Same
// dimensions as the mesh's diffuse texture are required.
void setMeshNormalTexture3D(int16_t meshHandle, int16_t textureHandle);

int16_t loadTexture3D(String path);
bool freeTexture3D(int16_t handle);

// Pivots, cameras and lights are entities too and accept every transform below.
int16_t createEntity3D(int16_t meshHandle);
int16_t createPivot3D();
bool freeEntity3D(int16_t handle);
// Moves the entity along its own (rotated) local axes
void moveEntity3D(int16_t handle, float x, float y, float z);
void positionEntity3D(int16_t handle, float x, float y, float z);
void rotateEntity3D(int16_t handle, float pitch, float yaw, float roll);
void turnEntity3D(int16_t handle, float pitch, float yaw, float roll);
void scaleEntity3D(int16_t handle, float sx, float sy, float sz);
void entityColor3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b);
// Per-entity emissive; -1 per channel inherits the mesh's emissive.
void entityEmissive3D(int16_t handle, int16_t r, int16_t g, int16_t b);
// Texture override for one entity; -1 falls back to the mesh's texture.
// Lets entities that share a mesh render with different textures.
void setEntityTexture3D(int16_t handle, int16_t textureHandle);
void hideEntity3D(int16_t handle, bool hidden);
// Unlinks automatically when the parent is freed.
bool linkEntity3D(int16_t childHandle, int16_t parentHandle);
void entityOrder3D(int16_t handle, int8_t order);

// Camera entities; the lowest live camera handle is the active one.
int16_t createCamera3D();
bool freeCamera3D(int16_t handle);
void positionCamera3D(int16_t handle, float x, float y, float z);
void rotateCamera3D(int16_t handle, float pitch, float yaw, float roll);
void turnCamera3D(int16_t handle, float pitch, float yaw, float roll);
void cameraZoom3D(int16_t handle, float zoom);
void cameraRange3D(int16_t handle, float nearPlane, float farPlane);

// Light entities; the beam (spot/directional) runs along the entity's local +z.
void ambientLight3D(uint8_t r, uint8_t g, uint8_t b);
int16_t createLight3D(uint8_t r, uint8_t g, uint8_t b, float x, float y, float z, float range, uint8_t type);
bool freeLight3D(int16_t handle);
void setLightDirection3D(int16_t handle, float dx, float dy, float dz);
void setLightCone3D(int16_t handle, float innerAngleDeg, float outerAngleDeg);
void setLightColor3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b);
void setLightRange3D(int16_t handle, float range);

// World default shading (see SHADING3D_* above). PERPIXEL applies to textured
// mesh entities and lit textured planes; everything else stays on the vertex
// pipeline.
void setShadingMode3D(int mode);
int getShadingMode3D();
// W×H block-lighting test mechanism (raster mode 5); 1×1 disables it.
// nmPerPixel: true shares only the position-dependent light terms per block
// (nm stays per-pixel), false shares the whole light sum (block-representative
// normal). Blocks align to the absolute screen grid; edge pixels and partial
// row groups fall back to per-pixel.
void setLightBlockMode3D(int w, int h, bool nmPerPixel, bool simd = false, bool nr2 = false);
// Per-entity shading override; -1 reverts to the world default.
void setEntityShadingMode3D(int16_t handle, int mode);
// Normal-map texel sampling, world level and orthogonal to the shading modes:
// false (default) bilinear-blends the 4 texels around the sample point, true
// takes the single nearest texel.
void setWorld3DNormalFilter3D(bool nearest);

/*
 * Billboards: camera-facing quads (two triangles), so Rotate/Turn spin the quad
 * in the screen plane only. keyColor is an RGB565 texel value that renders fully
 * transparent, -1 for no keying; lit=false shades from ambient + emission only,
 * and lights that do apply use the camera-facing normal.
 */
int16_t createBillboard3D(int16_t textureHandle, int32_t keyColor, bool lit);
bool freeBillboard3D(int16_t handle);
void positionBillboard3D(int16_t handle, float x, float y, float z);
void scaleBillboard3D(int16_t handle, float sx, float sy);
void rotateBillboard3D(int16_t handle, float angleDeg);  // absolute, positive turns counter-clockwise on screen
void turnBillboard3D(int16_t handle, float deltaDeg);
void setBillboardEmissive3D(int16_t handle, uint8_t r, uint8_t g, uint8_t b);
void hideBillboard3D(int16_t handle, bool hidden);

/*
 * Infinite ground/cloud planes are entities, so every transform above applies.
 * The mesh is generated per frame as a ring grid around the camera's projection
 * onto the plane: vertex density is highest under the camera and drops off to
 * the far plane, within the vertex budget given here (the engine builds a hub
 * plus rings + 1 rings of 16 vertices, with rings = budget / 16 - 1 clamped to
 * 1..8, so the cost tracks the budget).
 * keyColor is an RGB565 texel rendered fully transparent, -1 for no keying;
 * lit=false shades from ambient + emission only. ScaleEntity sets the texture
 * tile size in world units along the plane's local x/z axes. The plane is
 * one-sided, so rotate it 180 degrees to view it from the other side.
 */
int16_t createPlane3D(int16_t textureHandle, int32_t keyColor, bool lit, int32_t vertexBudget);
// Normal map for a plane (encoding as in setMeshNormalTexture3D): the tangent
// basis is the plane's own axes, u along local +x, v along local +z, and the
// map's +B channel points along the plane normal (local +y).
void setPlaneNormalTexture3D(int16_t planeHandle, int16_t textureHandle);

/*
 * updateWorld3D builds the sorted draw list; drawWorld3D strip-presents it
 * (the render path since the double-buffered blit pipeline was removed). The
 * passes stay separate for the perf counters and the host tests, which
 * measure and drive them apart.
 */
void updateWorld3D();
void drawWorld3D();

typedef struct {
  int32_t updateUs;
  int32_t drawUs;
  int32_t pushUs;
  int32_t replayUs;
  int32_t rasterUs;
  int32_t presentUs;
  int32_t sensorUs;
  int32_t frameUs;       // wall time between end-of-frame blits
  // "other" breakdown: frame time the engine timers do not cover, split by
  // the framework around the Lua game frame. luaUs includes the RenderWorld
  // call (updateUs), so the pure-Lua part is luaUs - updateUs. taskUs
  // includes sensorUs.
  int32_t luaUs;
  int32_t blowUs;        // updateBlowData/updateJumpData: string build + chunk eval
  int32_t hudUs;         // framework HUD around the game draw (bars, labels)
  int32_t sysUs;         // doSystemTasks()
  int32_t taskUs;        // handlePhysioTask pre-draw section (task logic + sensor)
  int32_t xfUs;          // updateUs breakdown: vertex transform + lighting; on
                         // split frames this also absorbs the helper done-wait
                         // and the helper-half M2C legs
  int32_t faceUs;        // updateUs breakdown: face cull/clip/draw-list submit
  int32_t bucketUs;      // updateUs breakdown: depth bucket sort
  int32_t billboardUs;   // inside the bucketUs window: billboard pass
  int32_t planeUs;       // inside the bucketUs window: plane pass
  int32_t sortUs;        // inside the bucketUs window: bucket sort + reverse chains
  int32_t chainUs;       // inside the bucketUs window: strip chain build
  int32_t texRebuildUs;  // inside the bucketUs window: texcache rebuild
  // draw-wall breakdown (the unattributed-gap hunt): the rp hand-off cache
  // legs and the BG pre-fill that the replay/raster/present counters skip.
  int32_t flushUs;        // game core: w3dRpFlushFrame3D/Rec C2M legs
  int32_t invalUs;        // rp task: w3dRpInvalFrame3D/Rec M2C legs
  int32_t fillUs;         // both cores: BG pre-fill into the strip buffer
  int32_t texMissUs;     // texcache memcpy misses this window
  uint32_t texMissCount; // texcache misses this window
  uint32_t texMissBytes; // bytes memcpy'd into texcache this window
  uint32_t pairs;        // (tri,strip) raster pairs of the latest frame
  uint32_t vertsTransformed;
  uint32_t trisSubmitted;
  uint32_t trisClipped;
  uint32_t spans;
  uint32_t pixels;
  uint32_t frames;
} World3DPerf3D;

void setWorld3DDebug3D(bool enabled);
void getWorld3DPerf3D(World3DPerf3D* out);
void resetWorld3DPerf3D();
// "other"-breakdown accumulators (see World3DPerf3D); no-ops when perf is off.
enum World3DPerfPart3D {
  W3D_PART_LUA = 0,  // game-script run (includes the RenderWorld/update call)
  W3D_PART_BLOW,     // updateBlowData/updateJumpData string build + eval
  W3D_PART_HUD,      // framework HUD around the game draw
  W3D_PART_SYS,      // doSystemTasks()
  W3D_PART_TASK      // handlePhysioTask pre-draw section
};
void addWorld3DPartUs3D(int part, int32_t us);
// Measurement build (ENGINE3D_OVERDRAW_STATS): per-pixel count of scene-raster
// writes in the last frame — sizes the 3D-on-3D overdraw that per-strip early-Z
// would cut (TASK_INFO/stripstreaming Phase 0 gate). Zeroes when built with
// stats off.
struct World3DOverdrawStats3D {
  uint32_t shadedWrites;      // scene-raster pixel writes in the frame
  uint32_t uniquePixels;      // pixels written at least once
  uint32_t overwrittenWrites; // shadedWrites - uniquePixels
  uint32_t hist2;             // pixels written exactly 2x
  uint32_t hist3;             // pixels written exactly 3x
  uint32_t hist4plus;         // pixels written 4x or more
};
void getWorld3DOverdrawStats3D(World3DOverdrawStats3D* out);
// Call once per rendered frame with the time the display push took, in microseconds.
void reportWorld3DFrame3D(int32_t pushUs);

// Frame-end present: runs the deferred 3D strip loop when RenderWorld marked
// a frame pending, else strip-presents the recorded 2D ops.
void blitWorld3DFrame3D();
// Synchronous per-strip present hook for direct callers; the strip loop
// uses gfxBackendPresentStripAsync + one drain per frame.
void presentStrip3D(int32_t y, int32_t h, const uint16_t* pixels);
// 2D-only frame present (recorder-only): replay the app recorder band-clipped
// into the strip buffer and present per band — no full framebuffer, no 3D. The
// implicit frame-end step for frames without a deferred 3D world.
void presentRecordedFrame3D();
// Phase 3 strip streaming (spec 4.1): render the 3D world as horizontal
// strips (BG fill + band-clipped raster + present) — no full framebuffer,
// no coverage mask/gap fill. setWorld3DBG3D is the FillSprite→BG color
// (logical RGB565). Strip mode is the only render path.
// Recorder-mode deferred frame: mark the 3D frame pending; the strip loop
// runs at the next blitWorld3DFrame3D so OVER ops recorded after the
// RenderWorld call composite into the strips too (spec 4.1).
void deferWorld3DFrame3D();
void setWorld3DBG3D(uint32_t color);
// Phase 3.5 early-Z (spec 4.5): per-strip depth buffer, runtime toggle,
// default ON (re-armed by resetWorld3D). Strip mode only; the legacy
// full-frame path always paints back-to-front.
void setWorld3DZBuffer3D(bool enabled);
void setWorld3DSplitXf3D(bool enabled);
// Projection scale stays tied to the full display height, so the viewport only
// crops/shifts the image; default is the whole display.
void setWorld3DViewport3D(int16_t x, int16_t y, int16_t w, int16_t h);
void addWorld3DSensorUs3D(int32_t us);

#endif /*__ENGINE3D_H__*/
