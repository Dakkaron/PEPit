# Lua API

```lua
Delay(seconds)

LoadBmp(path): returns sprite handle as integer

DrawSprite(handle, x, y)
DrawString(str, x, y)

```

## 3D functions

The 3D engine is inspired by the Blitz3D function reference. All 3D objects
(models, textures, entities, cameras, lights) are referenced by integer
handles, just like the 2D sprite handles. Handles are globally unique across
the kinds: pivots, cameras, lights and planes are entities and share the entity
handle space, while mesh, texture and billboard handles live in their own ranges, so a
handle can only be used with the family of functions it came from. A handle
of -1 means the creation failed. Each frame is rendered by calling
`RenderWorld()`, which draws into the game display sprite.

Coordinate system: `+x` right, `+y` up, `+z` forward (into the scene).
Camera and entity rotations are in degrees: `pitch` turns about the x-axis
(positive pitch looks up), `yaw` about the y-axis (positive yaw turns right),
`roll` about the z-axis. Faces use the standard counter-clockwise OBJ
winding; if an imported model looks inside out, call `SetMeshFlipped`.

```lua
-- Models: load an .obj file, or create a procedural mesh
LoadMesh(path)                     -- mesh handle; a mtllib material file is
                                   -- loaded automatically and its first map_Kd
                                   -- BMP texture is applied when available
CreateCube()                       -- mesh handle, 50-unit Blitz3D-style cube, -25..25 on all axes
CreateSphere(radius, segments)     -- mesh handle, segments defaults to 12
CreateQuad(width, height)          -- mesh handle, flat finite XZ quad, normal +y
FreeMesh(meshHandle)
SetMeshColor(meshHandle, r, g, b)  -- 0..255 per channel, default 255,255,255
SetMeshEmissive(meshHandle, r, g, b)  -- additive self-light, default 0,0,0; an emissive
                                       -- mesh never renders dark, capped at its base color
SetMeshTexture(meshHandle, textureHandle)  -- textureHandle -1 disables texture
SetMeshFlipped(meshHandle, flipped)        -- flip winding for mirrored models
SetMeshNormalTexture(meshHandle, textureHandle)  -- normal map, must be the same
                                   -- size as the mesh's diffuse texture; -1 removes it.
                                   -- Texels are 16-bit BMP RGB565 holding the normal
                                   -- biased by (15, 31, 31) with unit length 16/32/16,
                                   -- so a flat surface is the texel (15, 31, 31)

-- Textures (16-bit BMP files, same loader as 2D sprites; up to 64 loaded)
LoadTexture(path)                  -- texture handle
FreeTexture(textureHandle)

-- Entities: instances of a mesh in the world, plus pivots, cameras, lights and
-- planes, which are entities too and accept every transform below.
CreateEntity(meshHandle)           -- entity handle; several entities may share one mesh
CreatePivot()                      -- entity handle, an invisible transform node to parent others to
-- Infinite ground/cloud layers: an entity whose mesh the engine generates every
-- frame as a ring grid around the camera, dense under the camera and coarse at
-- the horizon. It is one-sided (front = local +y), so a cloud layer seen from
-- below sits above the camera rotated 180 degrees of pitch. ScaleEntity's sx and
-- sz are the texture tile size in world units; sy is unused. keyColor is the
-- RGB565 texel rendered fully transparent; lit = 0 shades from ambient and
-- emissive only. verts bounds the tessellation (16 wedges per LOD ring).
CreatePlane(textureHandle, keyColor, lit, verts)  -- entity handle; textureHandle -1
                                    -- = flat entity color, keyColor -1 = no keying,
                                    -- lit defaults to 1, verts defaults to 48
SetPlaneNormalTexture(planeHandle, textureHandle)  -- normal map, same size as the
                                    -- plane's diffuse texture; -1 removes it
FreeEntity(entityHandle)
MoveEntity(entityHandle, x, y, z)  -- translate along the entity's own rotated axes
PositionEntity(entityHandle, x, y, z)
RotateEntity(entityHandle, pitch, yaw, roll)   -- absolute angles
TurnEntity(entityHandle, pitch, yaw, roll)     -- relative angles
ScaleEntity(entityHandle, sx, sy, sz)
EntityColor(entityHandle, r, g, b)             -- multiplied with the mesh color
EntityEmissive(entityHandle, r, g, b)          -- per-instance self-light, overrides the
                                               -- mesh's; -1 per channel inherits the mesh
SetEntityTexture(entityHandle, textureHandle)  -- per-entity texture override;
                                               -- -1 falls back to the mesh's
                                               -- texture; lets entities sharing
                                               -- a mesh render differently
HideEntity(entityHandle, hidden)
LinkEntity(childHandle, parentHandle)          -- child follows parent transform
EntityOrder(entityHandle, order)               -- shifts the painter sort order

-- Cameras: entities that look along their local +z axis; the lowest active
-- camera handle is the active one. Camera handles also work with
-- PositionEntity/RotateEntity/TurnEntity/MoveEntity and can be linked to a
-- pivot to build orbit rigs. HideEntity(cam, true) disables a camera.
-- CreateCamera() starts with zoom 1, near plane 1, far plane 5000.
CreateCamera()                     -- entity handle
FreeCamera(cameraHandle)
PositionCamera(cameraHandle, x, y, z)
RotateCamera(cameraHandle, pitch, yaw, roll)
TurnCamera(cameraHandle, pitch, yaw, roll)
CameraZoom(cameraHandle, zoom)     -- zoom 1 == 60 degree vertical field of view
CameraRange(cameraHandle, near, far)

-- Lights: entities with per-vertex Gouraud lighting; distance attenuation
-- and spot cones. The beam (spot/directional) runs along the light entity's
-- local +z axis, so RotateEntity/TurnEntity aim it and LinkEntity moves it
-- with a rig.
AmbientLight(r, g, b)              -- default 127,127,127
CreateLight(r, g, b, x, y, z, range, lightType)  -- entity handle
  -- lightType: POINTLIGHT, SPOTLIGHT or DIRECTIONALLIGHT
  -- range 0 means infinite range; an unrotated light beams along +z
FreeLight(lightHandle)
SetLightDirection(lightHandle, dx, dy, dz)   -- aim the entity at a direction vector
SetLightCone(lightHandle, innerAngle, outerAngle) -- spot cone in degrees
SetLightColor(lightHandle, r, g, b)     -- change a light's colour after creation
SetLightRange(lightHandle, range)       -- change reach; range 0 = infinite

-- Shading: how light is sampled on a surface. VERTEXSHADING evaluates every
-- light at each vertex/quad centre (the original pipeline). HYBRIDSHADING
-- samples every light at the quad's corners and interpolates the light sum
-- across the face (Gouraud), while taking the surface normal per pixel from a
-- normal map. PERPIXELSHADING computes distance, attenuation, cone and normal
-- per pixel. GRIDSHADING evaluates every light once per frame on a coarse
-- screen-space grid (one sample per ShadingGridSize x ShadingGridSize pixel
-- block, nearest depth wins) and blends the four nearest samples per pixel.
-- Samples measure the light as a direction field before the normal map, so a
-- map is still applied per pixel on top of the blended field. Lighting detail
-- then follows screen area instead of tessellation, so meshes can be
-- simplified without losing the light gradients. HYBRIDSHADING needs a
-- normal map matching the diffuse texture's size; PERPIXELSHADING and
-- GRIDSHADING need only a textured, lit surface. All three run in fixed point,
-- so their result matches the float model within a quantum rather than bit
-- for bit.
SetShadingMode(mode)                    -- world default: VERTEXSHADING (default),
                                        -- HYBRIDSHADING, PERPIXELSHADING or GRIDSHADING
GetShadingMode()                        -- the world default
SetEntityShadingMode(entityHandle, mode) -- per-entity override; -1 inherits the world default
SetShadingGridSize(pixels)              -- GRIDSHADING cell size, 3..32 (default 5)
GetShadingGridSize()                    -- the current cell size

-- Billboards: camera-facing quads for particles and effects, 64 slots. Their
-- normal always faces the camera, so Rotate/Turn spin the image in the screen
-- plane; keyColor is the texel that becomes fully transparent, and lit = 0
-- shades with ambient + emissive only. They draw after opaque geometry at the
-- same depth, so keyed pixels show what is behind them.
CreateBillboard(textureHandle, keyColor, lit)  -- billboard handle; keyColor -1 =
                                               -- no keying, lit defaults to 1
FreeBillboard(billboardHandle)
PositionBillboard(billboardHandle, x, y, z)
ScaleBillboard(billboardHandle, sx, sy)        -- no depth scale: the quad is flat
RotateBillboard(billboardHandle, angle)        -- absolute screen-plane spin, + = CCW on screen
TurnBillboard(billboardHandle, deltaAngle)
SetBillboardEmissive(billboardHandle, r, g, b)
HideBillboard(billboardHandle, hidden)

-- Rendering
RenderWorld()                      -- one frame: transforms, culls, lights and
                                   -- sorts all faces, then rasterizes them
                                   -- onto the display
SetViewport(x, y, w, h)            -- 3D render region; defaults to (0, 21, 320, 168),
                                   -- the screen area not covered by the system UI bars

-- Housekeeping
FreeAll3D()                        -- frees every mesh, texture, entity, camera, light, billboard
```

Example:

```lua
cubeMesh = LoadMesh("models/cube.obj")
cube = CreateEntity(cubeMesh)
cam = CreateCamera()
PositionCamera(cam, 0, 30, -110)
RotateCamera(cam, -12, 0, 0)
AmbientLight(40, 40, 40)
lamp = CreateLight(255, 240, 215, 90, 120, -80, 450, POINTLIGHT)

function drawFrame()
  TurnEntity(cube, 0, 1, 0)
  RenderWorld()
end
```

See the in-development 3ddemo game (`WIPSDCardContent/games/3ddemo`, not committed) for a complete runnable example.

## Limits & Performance Notes

All limits are per game frame unless stated otherwise. Calls that hit a cap
return -1; budget overruns fail silently instead, so watch the symptoms.

### 2D drawing budget

Every 2D call a game makes (rects, circles, text, sprite blits, mode7) is
recorded into the frame's command stream and presented at frame end:

- **4096 draw commands per frame.** Commands beyond the cap are dropped
  silently — the frame just loses the draws. The system HUD chrome records
  into the same budget as the game.
- The command stream also carries a byte pool (96 KB in current builds) and
  a separate **16 KB string pool**: every DrawString copies its text, so a
  text-heavy HUD can exhaust the string pool before the command count.
- **200 sprite slots** back LoadBmp/LoadAnimSprite, and the system UI
  (battery/WiFi icons) draws from the same registry. A failed load returns
  -1 — and in strict mode it raises the FEHLER modal and halts the game, so
  free sprites you no longer need.

### 3D object caps

- 32 meshes, 64 textures, 64 billboards.
- 128 entities — pivots, cameras, lights and planes share this space; within
  it, cameras cap at 4, lights at 8, planes at 16.
- Per mesh: 24576 vertices (a model above that fails to load) and 8192 faces
  (a model above that loads truncated, with a serial warning).
- The visible world caps at **8192 triangles per frame**; faces beyond the
  cap are not drawn.

### 3D texture cache

Raster reads textures through a small internal-RAM cache:

- **12 slots**, each holding one texture up to **8 KB** (16-bit BMP: pixels
  × 2 bytes — 64×64 is the ceiling). The slot map is rebuilt once per frame;
  eviction follows decayed per-frame usage.
- Larger textures **bypass the cache**: raster reads them straight from
  PSRAM, which costs tens of cycles per fetch instead of one or two. Keep
  texture-heavy meshes small or accept the slowdown.
- More than 12 hot textures means cache misses every frame.
- **Any sprite or texture load flushes the cache.** Load all assets during
  game init; loading mid-play costs the current frame's cache hits.

### Shading cost

- VERTEXSHADING evaluates every light per vertex, HYBRIDSHADING per face
  corner, **PERPIXELSHADING per pixel** — the most expensive mode, scaling
  with light count × screen area. GRIDSHADING evaluates lights once per
  screen grid cell and is far cheaper; it trades precision for speed.
- A normal map adds a second texture fetch per pixel on top of whichever
  mode runs, and must match its diffuse texture's size exactly.

