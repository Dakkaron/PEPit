#ifndef RACE_ROAD_REF_HPP
#define RACE_ROAD_REF_HPP

// Race road reference transcription of main@2fcfa6a
// (T-HMI-PEPmonitor/src/hardware/higherLevelGfxHandler.cpp: calculateRoadProperties /
// drawRaceOutdoor / drawRaceTunnel), retargeted from the fork's TFT_eSprite
// display to a plain pixel buffer. The draw helpers reproduce the fork-era
// TFT_eSPI semantics the renderers relied on: int32_t parameters (float
// arguments truncate toward zero at the call site) and viewport clipping
// against the full buffer with datum 0. Pixels are stored in gfx2d Target
// order (RGB565 panel byte order) so frames memcmp directly. Host-only —
// never compiled into the firmware.

#include <cstdint>
#include <cstddef>
#include <cmath>

#include "constants.h"  // SCREEN_WIDTH

namespace race_road_ref {

#define SCREEN_CENTER_F SCREEN_WIDTH * 0.5f

#define ROAD_SCROLL_WORLD 0
#define ROAD_SCROLL_CLASSIC 1

struct Colors {
  uint16_t pavementA, pavementB, embankmentA, embankmentB, grassA, grassB;
  uint16_t wallA, wallB, railA, railB, lamp, mountain, centerLine, sky;
};

struct Flags {
  bool drawMountain, drawLamps, drawRails, drawCenterLine, drawTunnelDoors;
};

struct Dimensions {
  float roadWidth, embankmentWidth, centerlineWidth, railingDistance;
  float railingHeight, railingThickness, lampHeight;
};

struct Target {
  uint16_t* pixels;
  int32_t w, h;
};

inline void drawPixel(Target& t, int32_t x, int32_t y, uint32_t color) {
  if ((x < 0) || (y < 0) || (x >= t.w) || (y >= t.h)) return;
  t.pixels[(size_t)y * (size_t)t.w + (size_t)x] =
      __builtin_bswap16((uint16_t)color);
}

inline void drawFastHLine(Target& t, int32_t x, int32_t y, int32_t w,
                          uint32_t color) {
  if ((y < 0) || (x >= t.w) || (y >= t.h)) return;
  if (x < 0) { w += x; x = 0; }
  if ((x + w) > t.w) w = t.w - x;
  if (w < 1) return;
  const uint16_t c = __builtin_bswap16((uint16_t)color);
  uint16_t* dst = t.pixels + (size_t)y * (size_t)t.w + (size_t)x;
  for (int32_t i = 0; i < w; i++) dst[i] = c;
}

inline void drawFastVLine(Target& t, int32_t x, int32_t y, int32_t h,
                          uint32_t color) {
  if ((x < 0) || (x >= t.w) || (y >= t.h)) return;
  if (y < 0) { h += y; y = 0; }
  if ((y + h) > t.h) h = t.h - y;
  if (h < 1) return;
  const uint16_t c = __builtin_bswap16((uint16_t)color);
  uint16_t* dst = t.pixels + (size_t)y * (size_t)t.w + (size_t)x;
  for (int32_t i = 0; i < h; i++) dst[(size_t)i * (size_t)t.w] = c;
}

inline int32_t refMin(int32_t a, int32_t b) { return a < b ? a : b; }
inline int32_t refMax(int32_t a, int32_t b) { return a > b ? a : b; }
inline int32_t refConstrain(int32_t v, int32_t lo, int32_t hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

inline void calculateRoadProperties(float y, float distance, float horizonY,
                                    float baselineY, float roadXOffset,
                                    float* x, float* w, int32_t* roadYOffset,
                                    int scrollMode) {
  if (w == nullptr || x == nullptr || roadYOffset == nullptr) return;
  if (baselineY <= horizonY) baselineY = horizonY + 1.0f;

  float t = (y - horizonY) / (baselineY - horizonY);
  if (t < 0.0f) t = 0.0f;
  if (t > 1.0f) t = 1.0f;

  *w = t;

  const float tInv = 1.0f - t;
  float centerOffset = tInv * tInv * roadXOffset;
  *x = SCREEN_CENTER_F + centerOffset;

  if (scrollMode == ROAD_SCROLL_CLASSIC) {
    *roadYOffset = (int32_t)floorf(distance + tInv * tInv * tInv * 25.0f);
    return;
  }

  const float eps = 1e-4f;
  const float z_near = 100.0f;
  const float zScale = 0.025f;

  float f = z_near * (baselineY - horizonY);

  float dy = y - horizonY;
  if (dy < eps) dy = eps;
  float z = f / dy;

  *roadYOffset = (int32_t)floorf(distance + z * zScale);
}

inline void drawRoadSurface(Target& display, float x, float y, float w,
                            int32_t roadYOffset, const Colors& colors,
                            const Flags& flags, const Dimensions& rd) {
  float roadW = ceilf(rd.roadWidth * w);
  float halfRoadW = roadW * .5f;
  float embankmentW = ceilf(rd.embankmentWidth * w);
  float centerlineW = ceilf(rd.centerlineWidth * w);
  drawFastHLine(display, x - halfRoadW, y, roadW,
                (roadYOffset / 6) % 2 ? colors.pavementA : colors.pavementB);
  drawFastHLine(display, x - halfRoadW - embankmentW, y, embankmentW,
                (roadYOffset / 3) % 2 ? colors.embankmentA : colors.embankmentB);
  drawFastHLine(display, x + halfRoadW, y, embankmentW,
                (roadYOffset / 3) % 2 ? colors.embankmentA : colors.embankmentB);
  if (flags.drawCenterLine && (roadYOffset / 4) % 2) {
    drawFastHLine(display, x - centerlineW * 0.5f, y, centerlineW,
                  colors.centerLine);
  }
}

inline void drawRaceOutdoor(Target& display, float x, int32_t y, float w,
                            int32_t roadYOffset, float lastX, float lastW,
                            const Colors& colors, const Flags& flags,
                            const Dimensions& rd) {
  drawRoadSurface(display, x, y, w, roadYOffset, colors, flags, rd);

  float railTopHeight = ceilf(rd.railingHeight * w);
  float railThickness = ceilf(rd.railingThickness * w);
  float lampHeight = ceilf(rd.lampHeight * w);
  float halfRoadWithEmbankmentW = (rd.embankmentWidth + rd.roadWidth * 0.5f) * w;
  int32_t dxTotal = 5;
  drawFastHLine(display, 0, y, x - halfRoadWithEmbankmentW,
                (roadYOffset / 6) % 2 ? colors.grassA : colors.grassB);
  {
    float gx = x + halfRoadWithEmbankmentW;
    drawFastHLine(display, (0 > gx) ? 0 : gx, y, 320,
                  (roadYOffset / 6) % 2 ? colors.grassA : colors.grassB);
  }

  if (flags.drawRails) {
    float centerToRailOffset = halfRoadWithEmbankmentW + rd.railingDistance * w;
    for (int8_t dx = 0; dx <= dxTotal; dx++) {
      drawFastVLine(display, x - centerToRailOffset + dx, y - railTopHeight,
                    (roadYOffset % 12) == 6 ? railTopHeight : railThickness,
                    (roadYOffset / 6) % 2 ? colors.railA : colors.railB);
    }
    float lastCenterToRailOffset =
        (rd.embankmentWidth + rd.roadWidth * 0.5f + rd.railingDistance) * lastW;
    int32_t dxTotalR = refConstrain(
        (int32_t)floorf((lastX + lastCenterToRailOffset) - (x + centerToRailOffset)),
        -5, 0);
    for (int8_t dx = dxTotalR; dx <= 0; dx++) {
      drawFastVLine(display, x + centerToRailOffset + dx, y - railTopHeight,
                    (roadYOffset % 12) == 6 ? railTopHeight : railThickness,
                    (roadYOffset / 6) % 2 ? colors.railA : colors.railB);
    }
  }

  if (flags.drawLamps && ((roadYOffset) % 12) == 1) {
    float roadW = rd.roadWidth * w;
    float mastX = x - 0.7f * roadW;
    for (int32_t dx = refMin(dxTotal, 0); dx < refMax(dxTotal + 1, 1); dx++) {
      drawFastVLine(display, mastX + dx, y - lampHeight, lampHeight,
                    (roadYOffset / 6) % 2 ? colors.railA : colors.railB);
    }
    for (uint32_t i = 0; i < (roadW * 0.02f) + 1; i++) {
      drawFastHLine(display, mastX, y - lampHeight + i, roadW * 0.825f,
                    (roadYOffset / 6) % 2 ? colors.railA : colors.railB);
    }
  }

  if (flags.drawLamps && ((roadYOffset) % 12) == 1) {
    float roadW = rd.roadWidth * w;
    for (uint32_t i = 1; i < (roadW * 0.05f) + 1; i++) {
      drawFastHLine(display, x - 0.125f * roadW, y - lampHeight + i,
                    0.25f * roadW, colors.lamp);
    }
  }
}

inline void drawRaceTunnel(Target& display, float x, int32_t y, float w,
                           int32_t roadYOffset, float lastX, float lastW,
                           const Colors& colors, const Flags& flags,
                           const Dimensions& rd) {
  drawRoadSurface(display, x, y, w, roadYOffset, colors, flags, rd);

  float roadW = rd.roadWidth * w;
  float lastRoadW = rd.roadWidth * lastW;
  float wallHeight = roadW;
  float leftWall = x - 0.7f * roadW;
  float rightWall = x + 0.7f * roadW;
  uint16_t stripe = (roadYOffset / 6) % 2 ? colors.wallA : colors.wallB;

  drawFastHLine(display, leftWall, y - wallHeight, 1.4f * roadW,
                (roadYOffset / 6) % 2 ? colors.pavementA : colors.pavementB);

  if (flags.drawMountain && (roadYOffset % 1000) == 0) {
    for (int32_t mY = 0; mY < y - wallHeight; mY++) {
      drawFastHLine(display, 0, mY, 320, colors.mountain);
    }
    for (int32_t mY = y - wallHeight; mY < y; mY++) {
      drawFastHLine(display, 0, mY, leftWall, colors.mountain);
      drawFastHLine(display, rightWall, mY, 320, colors.mountain);
    }
  }

  int32_t dxTotal = refConstrain(
      (int32_t)floorf((lastX - lastRoadW * 0.7f) - (x - roadW * 0.7f)), -5, 5);
  if (dxTotal >= 0) {
    for (int32_t dx = 0; dx <= dxTotal; dx++) {
      drawFastVLine(display, leftWall + dx, y - wallHeight, wallHeight, stripe);
    }
  }
  dxTotal = refConstrain(
      (int32_t)floorf((lastX + lastRoadW * 0.7f) - (x + roadW * 0.7f)), -5, 5);
  if (dxTotal <= 0) {
    for (int32_t dx = dxTotal; dx <= 0; dx++) {
      drawFastVLine(display, rightWall + dx, y - wallHeight, wallHeight, stripe);
    }

    if (flags.drawTunnelDoors && (roadYOffset % 40) == 0) {
      for (int32_t dx = refMin(dxTotal, 0); dx < refMax(dxTotal + 1, 1); dx++) {
        drawFastVLine(display, rightWall + dx, y - 0.5f * roadW, roadW / 10,
                      0x0540);
        drawPixel(display, rightWall + dx, y - 0.5f * roadW, 0x0000);
        drawPixel(display, rightWall + dx, y - 0.4f * roadW, 0x0000);
      }
    }

    if (flags.drawTunnelDoors && (roadYOffset % 40) > 1 &&
        (roadYOffset % 40) < 4) {
      for (int32_t dx = refMin(dxTotal, 0); dx < refMax(dxTotal + 1, 1); dx++) {
        drawFastVLine(display, rightWall + dx, y - 0.5f * roadW, 0.5f * roadW,
                      0x3166);
      }
    }
  }

  if (flags.drawLamps && ((roadYOffset / 2) % 6) == 1) {
    for (uint32_t i = 1; i < (roadW * 0.05f) + 1; i++) {
      drawFastHLine(display, x - 0.25f * roadW, y - wallHeight + i,
                    0.5f * roadW, colors.lamp);
    }
  }
}

}  // namespace race_road_ref

#endif  // RACE_ROAD_REF_HPP