/*
 * PEPitCompat — native Mode7/Race op parity gate (spec 4.6 kernels).
 *
 * The fork's higherLevelGfxHandler.cpp Mode7/Race renderers were deleted when
 * gfx2d took them over (commit "delete dead fork Mode7/Race renderers"); the
 * gfx2d replay kernels claim to mirror them line-for-line. The only prior gate
 * was replay-vs-band-clipped-replay (same kernel both sides — it gates the
 * band shift, not the kernel content). This test transcribes the renderers
 * verbatim from the branch-point source (6a213b4 higherLevelGfxHandler.cpp)
 * and renders them through the host TFT_eSPI fork as the independent
 * reference; the recorded gfx2d ops (record -> full-frame replay and
 * band-clipped replay) must match byte-for-byte.
 *
 * doDrawMode7 split rows between a core-0 task and the caller through a
 * handshake; the deterministic union of both halves is rows
 * [startY, startY + 2*centerYi] inclusive — the reference calls the
 * transcription twice (downwards + upwards, handshake removed) to reproduce
 * exactly that row set.
 */

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <vector>

#include "Arduino.h"
#include "SD_MMC.h"
#include "gfx2d.hpp"
#include "gfx_backend.h"
#include "TFT_eSPI.h"
#include "hardware/gfxHandler.hpp"
#include "fork_sprite_ref.hpp"  // fork loadBmp reference
#include "test_helpers.h"

namespace {

constexpr int kW = 320;
constexpr int kH = 240;

// ---- verbatim transcription of 6a213b4 higherLevelGfxHandler.cpp ----
// Structs mirror the firmware RoadColors/RoadDrawFlags/RoadDimensions
// field-for-field (the deleted higherLevelGfxHandler.hpp definitions).

struct RefRoadColors {
  uint16_t pavementA, pavementB;
  uint16_t embankmentA, embankmentB;
  uint16_t grassA, grassB;
  uint16_t wallA, wallB;
  uint16_t railA, railB;
  uint16_t lamp, mountain, centerLine, sky;
};
struct RefRoadDrawFlags {
  bool drawMountain, drawLamps, drawRails, drawCenterLine, drawTunnelDoors;
};
struct RefRoadDimensions {
  float roadWidth, embankmentWidth, centerlineWidth, railingDistance;
  float railingHeight, railingThickness, lampHeight;
};

// Handshake removed (single-threaded reference); drawDownwards selects the row
// half exactly like the original. Called twice (true then false) for the union.
static void refDoDrawMode7(TFT_eSprite* display, TFT_eSprite* texture, Vector2D* cameraPos,
                           float cameraHeight, float yawAngle, float zoom, float horizonHeight,
                           int32_t startY, int32_t endY, bool drawDownwards) {
  float fov = 120.0f / zoom;
  float scaling = 10 * cameraHeight;

  float cosYawScaled = std::cos(yawAngle) * scaling;
  float sinYawScaled = std::sin(yawAngle) * scaling;
  int32_t screenWidth = display->width();
  int32_t screenHeight = endY - startY;
  int32_t textureWidth = texture->width();

  uint16_t* screenBuffer = display->get16BitBuffer();
  uint16_t* textureBuffer = texture->get16BitBuffer();

  int32_t centerXi = screenWidth >> 1;
  int32_t centerYi = screenHeight >> 1;

  uint32_t textureWidthMask = textureWidth - 1;
  uint32_t textureHeightMask = texture->height() - 1;

  for (int32_t iY = -centerYi; iY < centerYi; iY++) {
    int32_t y = drawDownwards ? iY : -iY;
    int32_t screenY = y + centerYi + startY;
    int32_t screenYAdd = screenY * screenWidth + centerXi;

    if (y + centerYi <= horizonHeight) {
      // Fill sky above horizon — commented out upstream (no-op).
    } else {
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

        sx = worldX + cameraPos->x;
        sy = worldY + cameraPos->y;

        uint32_t texX = ((int32_t)sx) & textureWidthMask;
        uint32_t texY = ((int32_t)sy) & textureHeightMask;
        screenBuffer[px + screenYAdd] = textureBuffer[texX + texY * textureWidth];
      }
    }
  }
}

static void refDrawRoadSurface(TFT_eSprite* display, float x, float y, float w,
                               int32_t roadYOffset, RefRoadColors* colors,
                               RefRoadDrawFlags* flags, RefRoadDimensions* roadDimensions) {
  float roadW = ceilf(roadDimensions->roadWidth * w);
  float halfRoadW = roadW * .5f;
  float embankmentW = ceilf(roadDimensions->embankmentWidth * w);
  float centerlineW = ceilf(roadDimensions->centerlineWidth * w);
  // Draw road surface
  display->drawFastHLine(x - halfRoadW, y, roadW,
                         ((roadYOffset / 6) % 2 ? colors->pavementA : colors->pavementB));
  // Draw embankment
  display->drawFastHLine(x - halfRoadW - embankmentW, y, embankmentW,
                         (roadYOffset / 3) % 2 ? colors->embankmentA : colors->embankmentB);
  display->drawFastHLine(x + halfRoadW, y, embankmentW,
                         (roadYOffset / 3) % 2 ? colors->embankmentA : colors->embankmentB);
  // Draw center line
  if (flags->drawCenterLine && (roadYOffset / 4) % 2) {
    display->drawFastHLine(x - centerlineW * 0.5f, y, centerlineW, colors->centerLine);
  }
}

static void refDrawRaceOutdoor(TFT_eSprite* display, float x, int32_t y, float w,
                               int32_t roadYOffset, float lastX, float lastW,
                               RefRoadColors* colors, RefRoadDrawFlags* flags,
                               RefRoadDimensions* roadDimensions) {
  refDrawRoadSurface(display, x, y, w, roadYOffset, colors, flags, roadDimensions);

  float railTopHeight = ceilf(roadDimensions->railingHeight * w);
  float railThickness = ceilf(roadDimensions->railingThickness * w);
  float lampHeight = ceilf(roadDimensions->lampHeight * w);
  float halfRoadWithEmbankmentW =
      (roadDimensions->embankmentWidth + roadDimensions->roadWidth * 0.5f) * w;
  int32_t dxTotal = 5;  //constrain(lastX - x, 0, 5)*2;
  display->drawFastHLine(0, y, x - halfRoadWithEmbankmentW,
                         (roadYOffset / 6) % 2 ? colors->grassA : colors->grassB);
  display->drawFastHLine(_max(0, x + halfRoadWithEmbankmentW), y, 320,
                         (roadYOffset / 6) % 2 ? colors->grassA : colors->grassB);

  if (flags->drawRails) {
    float centerToRailOffset =
        halfRoadWithEmbankmentW + roadDimensions->railingDistance * w;
    for (int8_t dx = 0; dx <= dxTotal; dx++) {
      display->drawFastVLine(x - centerToRailOffset + dx, y - railTopHeight,
                             (roadYOffset % 12) == 6 ? railTopHeight : railThickness,
                             (roadYOffset / 6) % 2 ? colors->railA : colors->railB);
    }
    int32_t dxTotalR = constrain((lastX + lastW + lastW / 5) - (x + w + w / 5), -5, 0);
    for (int8_t dx = dxTotalR; dx <= 0; dx++) {
      display->drawFastVLine(x + centerToRailOffset + dx, y - railTopHeight,
                             (roadYOffset % 12) == 6 ? railTopHeight : railThickness,
                             (roadYOffset / 6) % 2 ? colors->railA : colors->railB);
    }
  }

  // Draw lamp mast
  if (flags->drawLamps && ((roadYOffset) % 12) == 1) {
    for (int32_t dx = _min(dxTotal, 0); dx < _max(dxTotal + 1, 1); dx++) {
      display->drawFastVLine(x - w * 0.2f + dx, y - lampHeight, lampHeight,
                             (roadYOffset / 6) % 2 ? colors->railA : colors->railB);
    }
    for (uint32_t i = 0; i < (w * 0.02); i++) {
      display->drawFastHLine(x - w * 0.2f, y - lampHeight + i, w * (0.2f + 0.5f + 0.125f),
                             (roadYOffset / 6) % 2 ? colors->railA : colors->railB);
    }
  }

  // Draw lamp
  if (flags->drawLamps && ((roadYOffset) % 12) == 1) {
    for (uint32_t i = 1; i < (w * 0.05f) + 1; i++) {
      display->drawFastHLine(x + w * (0.5f - 0.125f), y - lampHeight + i, w / 4,
                             colors->lamp);
    }
  }
}

static void refDrawRaceTunnel(TFT_eSprite* display, float x, int32_t y, float w,
                              int32_t roadYOffset, float lastX, float lastW,
                              RefRoadColors* colors, RefRoadDrawFlags* flags,
                              RefRoadDimensions* roadDimensions) {
  refDrawRoadSurface(display, x, y, w, roadYOffset, colors, flags, roadDimensions);

  float wallHeight = w;

  // Draw roof
  display->drawFastHLine(x - w * 0.2f, y - wallHeight, w * 1.4f,
                         (roadYOffset / 6) % 2 ? colors->pavementA : colors->pavementB);

  if (flags->drawMountain) {
    for (int32_t mY = 0; mY < y - wallHeight; mY++) {
      display->drawFastHLine(0, mY, 320, colors->mountain);
    }
    for (int32_t mY = y - wallHeight; mY < y; mY++) {
      display->drawFastHLine(0, mY, x - w * 0.2f, colors->mountain);
      display->drawFastHLine(x + w * 1.2f, mY, 320, colors->mountain);
    }
  }

  // Draw wall
  int32_t dxTotal = constrain((lastX - lastW / 5) - (x - w / 5), -5, 5);
  if (dxTotal >= 0) {  // Only draw left wall if visible
    for (int32_t dx = 0; dx <= dxTotal; dx++) {
      display->drawFastVLine(x - w * 0.2f + dx, y - wallHeight, wallHeight,
                             (roadYOffset / 6) % 2 ? colors->wallA : colors->wallB);
    }
  }
  dxTotal = constrain((lastX + lastW + lastW / 5) - (x + w + w / 5), -5, 5);
  if (dxTotal <= 0) {  // Only draw right wall if visible
    for (int32_t dx = dxTotal; dx <= 0; dx++) {
      display->drawFastVLine(x + w * 1.2f + dx, y - wallHeight, wallHeight,
                             (roadYOffset / 6) % 2 ? colors->wallA : colors->wallB);
    }

    // Draw emergency escape sign
    if (flags->drawTunnelDoors && (roadYOffset % 40) == 0) {
      for (int32_t dx = _min(dxTotal, 0); dx < _max(dxTotal + 1, 1); dx++) {
        display->drawFastVLine(x + w * 1.2f + dx, y - w * 0.5f, w / 10, 0x0540);
        display->drawPixel(x + w * 1.2f + dx, y - w * 0.5f, 0x0000);
        display->drawPixel(x + w * 1.2f + dx, y - w * 0.4f, 0x0000);
      }
    }

    // Draw escape door
    if (flags->drawTunnelDoors && (roadYOffset % 40) > 1 && (roadYOffset % 40) < 4) {
      for (int32_t dx = _min(dxTotal, 0); dx < _max(dxTotal + 1, 1); dx++) {
        display->drawFastVLine(x + w * 1.2f + dx, y - w * 0.5f, w * 0.5f, 0x3166);
      }
    }
  }

  //Draw lamp
  if (flags->drawLamps && ((roadYOffset / 2) % 6) == 1) {
    for (uint32_t i = 1; i < (w * 0.05f) + 1; i++) {
      display->drawFastHLine(x + w * (0.5f - 0.25f), y - wallHeight + i, w * 0.5f,
                             colors->lamp);
    }
  }
}

// ---- helpers ----

struct NativeScene {
  // Mode7 op (invalid slot => skip)
  int32_t mode7Slot = -1;
  float camX = 0, camY = 0, cameraHeight = 5, yaw = 0.3f, zoom = 1.5f;
  float horizon = 50.0f;
  int32_t startY = 60, endY = 180;
  // Race ops
  struct RaceOp {
    bool tunnel;
    float x, w, lastX, lastW;
    int32_t y, roadYOffset;
  };
  std::vector<RaceOp> raceOps;
  RefRoadColors colors;
  RefRoadDrawFlags flags;
  RefRoadDimensions dims;
};

gfx2d::Gfx2DRoadColors toGfx2DColors(const RefRoadColors& c) {
  return gfx2d::Gfx2DRoadColors{c.pavementA, c.pavementB, c.embankmentA, c.embankmentB,
                                c.grassA,    c.grassB,     c.wallA,        c.wallB,
                                c.railA,     c.railB,      c.lamp,         c.mountain,
                                c.centerLine, c.sky};
}
gfx2d::Gfx2DRoadDrawFlags toGfx2DFlags(const RefRoadDrawFlags& f) {
  return gfx2d::Gfx2DRoadDrawFlags{f.drawMountain, f.drawLamps, f.drawRails,
                                   f.drawCenterLine, f.drawTunnelDoors};
}
gfx2d::Gfx2DRoadDimensions toGfx2DDims(const RefRoadDimensions& d) {
  return gfx2d::Gfx2DRoadDimensions{d.roadWidth, d.embankmentWidth, d.centerlineWidth,
                                    d.railingDistance, d.railingHeight, d.railingThickness,
                                    d.lampHeight};
}

// Record the scene into the app recorder.
void recordScene(const NativeScene& s) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  if (s.mode7Slot >= 0) {
    REQUIRE(gfx2d::gfxRecMode7(rec, gfx2d::GFX2D_LAYER_UNDER, s.mode7Slot, s.camX, s.camY,
                               s.cameraHeight, s.yaw, s.zoom, s.horizon, s.startY, s.endY));
  }
  for (const auto& op : s.raceOps) {
    auto gc = toGfx2DColors(s.colors);
    auto gf = toGfx2DFlags(s.flags);
    auto gd = toGfx2DDims(s.dims);
    bool ok = op.tunnel
                  ? gfx2d::gfxRecRaceTunnel(rec, gfx2d::GFX2D_LAYER_UNDER, (int32_t)op.x,
                                            op.y, op.w, op.roadYOffset, op.lastX, op.lastW,
                                            gc, gf, gd)
                  : gfx2d::gfxRecRaceOutdoor(rec, gfx2d::GFX2D_LAYER_UNDER, (int32_t)op.x,
                                             op.y, op.w, op.roadYOffset, op.lastX, op.lastW,
                                             gc, gf, gd);
    REQUIRE(ok);
  }
  REQUIRE(gfx2d::gfx2dAppRecorder().dropped == 0);
}

// Full-frame replay of the recorded ops.
std::vector<uint16_t> replayFull() {
  std::vector<uint16_t> fb((size_t)kW * kH, 0);
  gfx2d::Target t = gfx2d::makeTarget(fb.data(), (int16_t)kW, (int16_t)kH);
  gfx2d::gfxReplay(gfx2d::gfx2dAppRecorder(), t, 3, 0);
  return fb;
}

// Band-clipped replay (the production strip path): 16-row targets, yBase shift.
// Each band is BG-filled first, exactly like presentRecordedFrame3D — without
// that, untouched strip rows would bleed the previous band's pixels.
std::vector<uint16_t> replayBands() {
  std::vector<uint16_t> fb((size_t)kW * kH, 0);
  std::vector<uint16_t> strip((size_t)kW * 16);
  gfx2d::Target t = gfx2d::makeTarget(strip.data(), (int16_t)kW, 16);
  for (int y0 = 0; y0 < kH; y0 += 16) {
    gfx2d::fillScreen(t, 0x0000);
    gfx2d::gfxReplay(gfx2d::gfx2dAppRecorder(), t, 3, y0);
    std::memcpy(fb.data() + (size_t)y0 * kW, strip.data(), (size_t)kW * 16 * 2);
  }
  return fb;
}

// Fork reference: the transcribed renderers into a 320x240 sprite.
std::vector<uint16_t> forkReference(const NativeScene& s, TFT_eSprite* mode7Tex) {
  TFT_eSprite ref(&tft);
  ref.setColorDepth(16);
  uint16_t* fb = (uint16_t*)ref.createSprite(kW, kH);
  REQUIRE(fb != nullptr);
  ref.fillSprite(0x0000);
  if (s.mode7Slot >= 0) {
    REQUIRE(mode7Tex != nullptr);
    Vector2D cam = {s.camX, s.camY};
    refDoDrawMode7(&ref, mode7Tex, &cam, s.cameraHeight, s.yaw, s.zoom, s.horizon,
                   s.startY, s.endY, true);
    refDoDrawMode7(&ref, mode7Tex, &cam, s.cameraHeight, s.yaw, s.zoom, s.horizon,
                   s.startY, s.endY, false);
  }
  for (const auto& op : s.raceOps) {
    if (op.tunnel) {
      refDrawRaceTunnel(&ref, op.x, op.y, op.w, op.roadYOffset, op.lastX, op.lastW,
                        &const_cast<RefRoadColors&>(s.colors),
                        &const_cast<RefRoadDrawFlags&>(s.flags),
                        &const_cast<RefRoadDimensions&>(s.dims));
    } else {
      refDrawRaceOutdoor(&ref, op.x, op.y, op.w, op.roadYOffset, op.lastX, op.lastW,
                         &const_cast<RefRoadColors&>(s.colors),
                         &const_cast<RefRoadDrawFlags&>(s.flags),
                         &const_cast<RefRoadDimensions&>(s.dims));
    }
  }
  std::vector<uint16_t> out((size_t)kW * kH);
  std::memcpy(out.data(), fb, (size_t)kW * kH * 2);
  ref.deleteSprite();
  return out;
}

void compare(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b,
             const char* what) {
  REQUIRE(a.size() == b.size());
  size_t diffs = 0;
  int firstX = -1, firstY = -1;
  uint16_t av = 0, bv = 0;
  for (size_t i = 0; i < a.size(); i++) {
    if (a[i] != b[i]) {
      if (diffs == 0) {
        firstX = (int)(i % kW);
        firstY = (int)(i / kW);
        av = a[i];
        bv = b[i];
      }
      diffs++;
    }
  }
  INFO(what << ": " << diffs << " diffs, first at (" << firstX << "," << firstY
            << ") a=0x" << std::hex << av << " b=0x" << bv << std::dec);
  REQUIRE(diffs == 0);
}

int nonBlack(const std::vector<uint16_t>& fb) {
  int n = 0;
  for (auto p : fb) n += (p != 0) ? 1 : 0;
  return n;
}

RefRoadColors defaultColors() {
  return RefRoadColors{0x5AEB, 0x8410, 0xF800, 0xFFFF, 0x94A0, 0xCE80, 0xBDF7,
                       0xCE59, 0xBDF7, 0xCE59, 0xFFFF, 0x7BEF, 0xFFFF, 0x001F};
}

}  // namespace

TEST_CASE("native Mode7 op: recorded replay == fork doDrawMode7 transcription",
          "[gfx2d][native][parity]") {
  auto root = pepit_test::makeSdRoot("native_mode7");
  {
    std::ifstream in(std::string(GFX2D_FIXTURE_DIR) + "/flame.bmp", std::ios::binary);
    REQUIRE(in.is_open());
    std::ofstream out((root / "flame.bmp").string(), std::ios::binary);
    out << in.rdbuf();
  }
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(16 * 1024, 4 * 1024));

  // gfx2d texture slot + the fork reference texture (same BMP, same load
  // params — the golden blit scenes already prove the two loaders agree).
  const int slot = gfx2d::gfxSpriteFindFree();
  REQUIRE(slot >= 0);
  REQUIRE(gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(slot), "/flame.bmp", 0, 0x0000));
  TFT_eSprite tex(&tft);
  REQUIRE(loadBmp(&tex, "/flame.bmp"));

  NativeScene s;
  s.colors = defaultColors();
  s.flags = RefRoadDrawFlags{false, false, false, false, false};
  s.dims = RefRoadDimensions{0, 0, 0, 0, 0, 0, 0};
  // Two Mode7 passes: a wide-horizon one (most rows drawn) and the dragon
  // script's params (startY 120 / endY 239 / horizon 100 — skip-heavy).
  {
    s.mode7Slot = slot;
    s.camX = 3.5f; s.camY = -7.25f; s.yaw = 0.7f;
    s.horizon = 50.0f; s.startY = 60; s.endY = 180;
    gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
    recordScene(s);
    std::vector<uint16_t> ref = forkReference(s, &tex);
    std::vector<uint16_t> full = replayFull();
    REQUIRE(nonBlack(ref) > 500);   // the reference really drew something
    REQUIRE(nonBlack(full) > 500);  // ...and so did the replay
    compare(ref, full, "mode7 full-frame replay vs fork transcription");
    compare(full, replayBands(), "mode7 band-clipped vs full-frame replay");
  }
  {
    s.mode7Slot = slot;
    s.camX = 0; s.camY = 0; s.yaw = 0.3f; s.zoom = 1.5f; s.cameraHeight = 5;
    s.horizon = 100.0f; s.startY = 120; s.endY = 239;
    gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
    recordScene(s);
    std::vector<uint16_t> ref = forkReference(s, &tex);
    std::vector<uint16_t> full = replayFull();
    REQUIRE(nonBlack(full) > 0);
    compare(ref, full, "mode7 (dragon params) replay vs fork transcription");
    compare(full, replayBands(), "mode7 (dragon params) bands vs full-frame");
  }

  gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(slot));
  tex.deleteSprite();
  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("native Race ops: recorded replay == fork drawRaceOutdoor/Tunnel transcription",
          "[gfx2d][native][parity]") {
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(16 * 1024, 4 * 1024));

  NativeScene s;
  s.colors = defaultColors();
  s.dims = RefRoadDimensions{0.5f, 0.2f, 0.05f, 0.3f, 0.4f, 0.1f, 0.6f};
  // All flags on: mountains, lamps, rails, center line, tunnel doors.
  s.flags = RefRoadDrawFlags{true, true, true, true, true};

  // Outdoor rows: lamps (ryo%12==1), railTopHeight stripe (ryo%12==6), plain
  // stripes; right-rail dxTotalR both clamped (0) and saturated negative.
  s.raceOps = {
    {false, 160.0f, 40.0f, 158.0f, 42.0f, 215, 13},   // lamps, dxTotalR=0
    {false, 100.0f, 30.0f, 40.0f, 10.0f, 120, 6},     // dxTotalR=-5 (clamped), ryo%12==6
    {false, 250.0f, 50.0f, 300.0f, 8.0f, 60, 5},      // center line on ((ryo/4)%2==1)
  };
  // Tunnel rows: escape sign (ryo%40==0), escape door (ryo%40 in 1..4), lamp
  // ((ryo/2)%6==1), left+right wall dx branches via lastX/lastW.
  s.raceOps.push_back({true, 160.0f, 30.0f, 200.0f, 10.0f, 150, 40});  // sign, left wall
  s.raceOps.push_back({true, 160.0f, 30.0f, 100.0f, 10.0f, 150, 2});   // door, right wall
  s.raceOps.push_back({true, 90.0f, 25.0f, 95.0f, 12.0f, 200, 14});    // lamp, both walls
  s.raceOps.push_back({true, 220.0f, 35.0f, 150.0f, 40.0f, 90, 6});    // stripe B, no extras

  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  recordScene(s);

  std::vector<uint16_t> ref = forkReference(s, nullptr);
  std::vector<uint16_t> full = replayFull();
  REQUIRE(nonBlack(ref) > 1000);
  REQUIRE(nonBlack(full) > 1000);
  compare(ref, full, "race ops replay vs fork transcription");
  compare(full, replayBands(), "race ops band-clipped vs full-frame replay");

  gfx2d::gfx2dAppRecorderRelease();
}