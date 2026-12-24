#include "higherLevelGfxHandler.hpp"
#include "constants.h"

#define SCREEN_CENTER_F SCREEN_WIDTH * 0.5f

void mode7WorldToScreen(
                Vector2D* worldPos,
                Vector2D* cameraPos,
                float cameraHeight,
                float yawAngle,
                float zoom,
                float horizonHeight,
                int32_t startY,
                int32_t endY,
                Vector3D* output) {
    float scaling = 1.0f/(10.0f*cameraHeight);

    float dx = (worldPos->x - cameraPos->x) * scaling;
    float dy = (worldPos->y - cameraPos->y) * scaling;

    float cosYaw = std::cos(yawAngle);
    float sinYaw = -std::sin(yawAngle);

    // Rotate world position into camera space
    float camX = dx * cosYaw - dy * sinYaw;
    float camY = dx * sinYaw + dy * cosYaw;

    // Perspective projection
    float fov = 120.0f / zoom;
    float px = camX;
    float py = fov;
    float pz = camY;

    if (pz <= 0.1f){ // Behind camera or too close
      output->x = -1000;
      output->y = -1000;
      output->z = -1000;
      return;
    }
    output->x = (px / pz) * (float)SCREEN_WIDTH / 2.0f + (float)SCREEN_WIDTH / 2.0f;
    output->y = (py / pz) + horizonHeight;
    output->z = pz;
}

void projectRoadPointToScreen(
    float roadX, // in pixel at baseline
    float roadZ, // in "meters"
    float horizonY,
    float baselineY,
    float roadXOffset, // determines how much the road turns. In pixel at horizon
    float* outScreenX,
    float* outScreenY,
    float* scale
) {
    if (outScreenX == NULL || outScreenY == NULL || scale == NULL) return;
    if (baselineY <= horizonY) baselineY = horizonY + 1.0f;
    if (roadZ <= 0.0f) roadZ = 0.0001f;

    const float z_near = 100.0f;
    const float zScale = 0.025f;

    float f = z_near * (baselineY - horizonY);

    const float eps = 1e-6f;
    float invz = 1.0f / (roadZ > eps ? roadZ : eps);
    float y = f * zScale / roadZ + horizonY;

    if (y < horizonY) {
      *outScreenX = -1000;
      *outScreenY = -1000;
      return;
    }

    float t = (y - horizonY) / (baselineY - horizonY);

    const float tInv = 1.0f - t;
    float centerOffset = tInv * tInv * roadXOffset;
    float x = SCREEN_CENTER_F + centerOffset;

    *outScreenX = x + roadX * t;
    *outScreenY = y;
    *scale = t;
}

void calculateRoadProperties(float y, float distance, float horizonY, float baselineY, float roadXOffset, float* x, float* w, int32_t* roadYOffset, int scrollMode) {
  if (w == NULL || x == NULL || roadYOffset == NULL) return;
  if (baselineY <= horizonY) baselineY = horizonY + 1.0f;

  float t = (y - horizonY) / (baselineY - horizonY);
  if (t < 0.0f) t = 0.0f;
  if (t > 1.0f) t = 1.0f;

  *w = t;

  const float tInv = 1.0f - t;
  float centerOffset = tInv * tInv * roadXOffset;
  *x = SCREEN_CENTER_F + centerOffset;

  if (scrollMode == ROAD_SCROLL_CLASSIC) {
    // Screen-space scrolling (legacy Turbo Racer): texture/band offset advances
    // uniformly with distance so stripes, lamps and tunnel bands never jump.
    *roadYOffset = (int32_t)floorf(distance + tInv * tInv * tInv * 25.0f);
    return;
  }

  const float eps = 1e-4f;
  const float z_near = 100.0f;
  const float zScale = 0.025f;

  // focal length
  float f = z_near * (baselineY - horizonY);

  float dy = y - horizonY;
  if (dy < eps) dy = eps;
  float z = f / dy;

  *roadYOffset = (int32_t)floorf(distance + z * zScale);
}

/*
  Example road colors:
  
  RoadColors roadColors;
  roadColors.pavementA = 0x5aeb;
  roadColors.pavementB = 0x8410;
  roadColors.embankmentA = 0xf800;
  roadColors.embankmentB = 0xffff;
  roadColors.grassA = 0x94a0;
  roadColors.grassB = 0xce80;
  roadColors.ceilingA = 0x5aeb;
  roadColors.ceilingB = 0x8410;
  roadColors.wallA = 0xbdf7;
  roadColors.wallB = 0xce59;
  roadColors.railA = 0xbdf7;
  roadColors.railB = 0xce59;
  roadColors.lamp = 0xffff;
  roadColors.mountain = 0x7bef;
  roadColors.centerLine = 0xffff;
*/
