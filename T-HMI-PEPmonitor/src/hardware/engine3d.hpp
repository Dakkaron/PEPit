#ifndef __ENGINE3D_H__
#define __ENGINE3D_H__
#include <Arduino.h>
#include "hardware/gfxHandler.hpp"
#include "hardware/matrix.h"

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

// World shading modes (see SetShadingMode):
//  VERTEX   today's pipeline: light is evaluated per vertex/quad center.
//  HYBRID   light per quad (attenuation/cone), normals per texel from a normal
//           map; fixed-point per-pixel dot. Needs a diffuse + normal texture.
//  PERPIXEL full per-pixel lighting: position, distance, cone and normal per
//           texel, fixed-point. Textured meshes and planes only.
//  GRID     lights are evaluated once per frame on a coarse screen-space grid
//           (SetShadingGridSize pixels per cell) with a depth test; every
//           texel blends the 4 nearest samples. Lighting LOD is set by screen
//           area, not tessellation. Textured meshes and planes only.
#define SHADING3D_VERTEX 0
#define SHADING3D_HYBRID 1
#define SHADING3D_PERPIXEL 2
#define SHADING3D_GRID 3

// Screen-grid cell size limits for SetShadingGridSize (pixels per cell).
#define SHADING3D_GRID_MIN 3
#define SHADING3D_GRID_MAX 32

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

// World default shading (see SHADING3D_* above). HYBRID/PERPIXEL apply to
// textured mesh entities and lit textured planes; everything else stays on
// the vertex pipeline.
void setShadingMode3D(int mode);
int getShadingMode3D();
void setShadingGridSize3D(int cells);
int getShadingGridSize3D();
// Per-entity shading override; -1 reverts to the world default.
void setEntityShadingMode3D(int16_t handle, int mode);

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
 * renderWorld3D is the frame: the sorted draw list updateWorld3D builds is a
 * snapshot of the camera/viewport that only drawWorld3D can consume, so callers
 * get the pair as one command. The passes stay separate for the perf counters
 * and the host tests, which measure and drive them apart.
 */
void updateWorld3D(DISPLAY_T* display);
void drawWorld3D(DISPLAY_T* display);
void renderWorld3D(DISPLAY_T* display);

typedef struct {
  int32_t updateUs;
  int32_t drawUs;
  int32_t pushUs;
  int32_t sensorUs;
  int32_t frameUs;       // wall time between end-of-frame blits (pipelined: overlaps update+draw)
  int32_t xfUs;          // updateUs breakdown: vertex transform + lighting
  int32_t faceUs;        // updateUs breakdown: face cull/clip/draw-list submit
  int32_t bucketUs;      // updateUs breakdown: depth bucket sort
  int32_t gridUs;        // updateUs breakdown: screen-grid light fill (mode 4)
  uint32_t gridCells;    // grid cells visited by the fill (per frame)
  uint32_t vertsTransformed;
  uint32_t trisSubmitted;
  uint32_t trisClipped;
  uint32_t spans;
  uint32_t pixels;
  int32_t gapUs;
  uint32_t gapPx;
  uint32_t frames;
} World3DPerf3D;

void setWorld3DDebug3D(bool enabled);
void getWorld3DPerf3D(World3DPerf3D* out);
void resetWorld3DPerf3D();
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

// quiesce waits out an in-flight pipelined push before code that writes the TFT directly.
void blitWorld3DFrame3D(DISPLAY_T* display);
void quiesceWorld3DBlit3D();
// Per-strip present hook (spec 4.7): the strip compositor (Phase 3) routes
// every strip through gfxBackendPresentStrip via this hook.
void presentStrip3D(int32_t y, int32_t h, const uint16_t* pixels);
// 2D-only frame present (recorder-only): replay the app recorder band-clipped
// into the strip buffer and present per band — no full framebuffer, no 3D. The
// implicit frame-end step for frames without a deferred 3D world.
void presentRecordedFrame3D();
// Phase 3 strip streaming (spec 4.1): render the 3D world as horizontal
// strips (BG fill + band-clipped raster + present) — no full framebuffer,
// no coverage mask/gap fill. setWorld3DBG3D is the FillSprite→BG color
// (logical RGB565); begin/blit/claim APIs stay frozen and degrade to
// no-ops-or-drain while strip mode is on.
void setWorld3DStrip3D(bool enabled);
// Recorder-mode deferred frame: mark the 3D frame pending; the strip loop
// runs at the next blitWorld3DFrame3D so OVER ops recorded after the
// RenderWorld call composite into the strips too (spec 4.1).
void deferWorld3DFrame3D();
void setWorld3DBG3D(uint32_t color);
// Phase 3.5 early-Z (spec 4.5): per-strip depth buffer, runtime toggle,
// default ON (re-armed by resetWorld3D). Strip mode only; the legacy
// full-frame path always paints back-to-front.
void setWorld3DZBuffer3D(bool enabled);
void setWorld3DI80Push3D(bool enabled);
void setWorld3DSplitXf3D(bool enabled);
// Frame start in place of fillSprite(TFT_BLACK); in mask mode this only clears
// the coverage mask and the core 0 blit task gap-fills the uncovered pixels at
// push time. Mask mode only applies once the 3D world has been drawn.
void beginWorld3DFill3D(DISPLAY_T* display);
// Writers that do not go through begin/barrier (HUD code, Lua draw wrappers)
// call this before touching the frame buffer so the gap fill neither leaves
// stale pixels in the region nor erases their content.
void barrierWorld3DFill3D();
void claimFramebufferRect3D(DISPLAY_T* display, int16_t x, int16_t y, int16_t w, int16_t h);
void claimTextRect3D(DISPLAY_T* display, const char* text, int16_t x, int16_t y);
// False when the display is not mask-mode and the caller must fill the sprite itself.
bool fillFramebufferMasked3D(DISPLAY_T* display, uint16_t color);
bool world3DMaskMode3D(DISPLAY_T* display);
// Projection scale stays tied to the full display height, so the viewport only
// crops/shifts the image; default is the whole display.
void setWorld3DViewport3D(int16_t x, int16_t y, int16_t w, int16_t h);
void addWorld3DSensorUs3D(int32_t us);

#endif /*__ENGINE3D_H__*/
