/*
 * PEPitCompat — race road parity gate (main a462269 race fixes ported into
 * the gfx2d race kernels).
 *
 * Renders a grid of rows through gfx2d gfxDrawRaceOutdoor /
 * gfxDrawRaceTunnel and the race_road_ref.hpp transcription of main@2fcfa6a
 * (plain pixel target) and memcmp's the frames byte-for-byte; also checks
 * the record->replay path carries fractional x end-to-end and that
 * calculateRoadProperties matches the reference in both scroll modes.
 */

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

#include "gfx2d.hpp"
#include "race_road_ref.hpp"
#include "hardware/higherLevelGfxHandler.hpp"

namespace {

constexpr int32_t kW = 320;
constexpr int32_t kH = 240;
constexpr size_t kPixBytes = (size_t)kW * (size_t)kH * sizeof(uint16_t);

race_road_ref::Colors refColors() {
  race_road_ref::Colors c;
  c.pavementA = 0x5aeb; c.pavementB = 0x8410;
  c.embankmentA = 0xf800; c.embankmentB = 0xffff;
  c.grassA = 0x94a0; c.grassB = 0xce80;
  c.wallA = 0xbdf7; c.wallB = 0xce59;
  c.railA = 0xbdf7; c.railB = 0xce59;
  c.lamp = 0xffff; c.mountain = 0x7bef;
  c.centerLine = 0xffff; c.sky = 0x001f;
  return c;
}

gfx2d::Gfx2DRoadColors gfxColors(const race_road_ref::Colors& c) {
  gfx2d::Gfx2DRoadColors g;
  g.pavementA = c.pavementA; g.pavementB = c.pavementB;
  g.embankmentA = c.embankmentA; g.embankmentB = c.embankmentB;
  g.grassA = c.grassA; g.grassB = c.grassB;
  g.wallA = c.wallA; g.wallB = c.wallB;
  g.railA = c.railA; g.railB = c.railB;
  g.lamp = c.lamp; g.mountain = c.mountain;
  g.centerLine = c.centerLine; g.sky = c.sky;
  return g;
}

gfx2d::Gfx2DRoadDrawFlags gfxFlags(int mask) {
  gfx2d::Gfx2DRoadDrawFlags f;
  f.drawMountain = (mask & 1) != 0;
  f.drawLamps = (mask & 2) != 0;
  f.drawRails = (mask & 4) != 0;
  f.drawCenterLine = (mask & 8) != 0;
  f.drawTunnelDoors = (mask & 16) != 0;
  return f;
}

race_road_ref::Flags refFlags(int mask) {
  race_road_ref::Flags f;
  f.drawMountain = (mask & 1) != 0;
  f.drawLamps = (mask & 2) != 0;
  f.drawRails = (mask & 4) != 0;
  f.drawCenterLine = (mask & 8) != 0;
  f.drawTunnelDoors = (mask & 16) != 0;
  return f;
}

gfx2d::Gfx2DRoadDimensions gfxDims(const race_road_ref::Dimensions& d) {
  gfx2d::Gfx2DRoadDimensions g;
  g.roadWidth = d.roadWidth; g.embankmentWidth = d.embankmentWidth;
  g.centerlineWidth = d.centerlineWidth; g.railingDistance = d.railingDistance;
  g.railingHeight = d.railingHeight; g.railingThickness = d.railingThickness;
  g.lampHeight = d.lampHeight;
  return g;
}

int firstPixelDiff(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b) {
  for (size_t i = 0; i < a.size(); i++) {
    if (a[i] != b[i]) return (int)i;
  }
  return -1;
}

}  // namespace

TEST_CASE("race road kernels match the main-branch reference",
          "[gfx2d][parity][race]") {
  const race_road_ref::Colors rc = refColors();
  const gfx2d::Gfx2DRoadColors gc = gfxColors(rc);

  const race_road_ref::Dimensions refDims[] = {
      {0.55f, 0.15f, 0.04f, 0.06f, 0.09f, 0.012f, 0.28f},
      {0.9f, 0.05f, 0.12f, 0.02f, 0.5f, 0.08f, 0.4f},
  };

  const float xs[] = {3.5f, 87.25f, 160.0f, 233.75f, 316.5f};
  const float ws[] = {0.03f, 0.2f, 0.6f, 1.0f};
  const int32_t ys[] = {60, 150};
  const int32_t ryos[] = {0, 1, 6, 12, 13, 40, 41, 1000};
  const float shearX[] = {0.0f, -3.5f, 4.25f};
  const float shearW[] = {1.0f, 0.7f, 1.3f};
  const int flagMasks[] = {0x1f, 0x00, 0x02, 0x04, 0x10, 0x09};

  SECTION("outdoor grid") {
    for (int fi = 0; fi < 6; fi++) {
      const race_road_ref::Flags rf = refFlags(flagMasks[fi]);
      const gfx2d::Gfx2DRoadDrawFlags gf = gfxFlags(flagMasks[fi]);
      for (int di = 0; di < 2; di++) {
        const race_road_ref::Dimensions& rd = refDims[di];
        const gfx2d::Gfx2DRoadDimensions gd = gfxDims(rd);
        for (const float x : xs) {
          for (const float w : ws) {
            for (const int32_t y : ys) {
              for (const int32_t ryo : ryos) {
                for (int si = 0; si < 3; si++) {
                  for (int wi = 0; wi < 3; wi++) {
                    const float lastX = x + shearX[si];
                    const float lastW = w * shearW[wi];
                    std::vector<uint16_t> a((size_t)kW * kH, 0xA5A5);
                    std::vector<uint16_t> b((size_t)kW * kH, 0xA5A5);
                    gfx2d::Target ta = gfx2d::makeTarget(a.data(), kW, kH);
                    race_road_ref::Target rb{b.data(), kW, kH};
                    gfx2d::gfxDrawRaceOutdoor(ta, x, y, w, ryo, lastX, lastW,
                                              gc, gf, gd);
                    race_road_ref::drawRaceOutdoor(rb, x, y, w, ryo, lastX,
                                                   lastW, rc, rf, rd);
                    CAPTURE(x, w, y, ryo, lastX, lastW, di, flagMasks[fi]);
                    const int diff = firstPixelDiff(a, b);
                    if (diff >= 0) {
                      INFO("first diff at pixel " << diff << " (x="
                           << (diff % kW) << ", y=" << (diff / kW) << ")");
                    }
                    REQUIRE(diff < 0);
                  }
                }
              }
            }
          }
        }
      }
    }
  }

  SECTION("tunnel grid") {
    for (int fi = 0; fi < 6; fi++) {
      const race_road_ref::Flags rf = refFlags(flagMasks[fi]);
      const gfx2d::Gfx2DRoadDrawFlags gf = gfxFlags(flagMasks[fi]);
      for (int di = 0; di < 2; di++) {
        const race_road_ref::Dimensions& rd = refDims[di];
        const gfx2d::Gfx2DRoadDimensions gd = gfxDims(rd);
        for (const float x : xs) {
          for (const float w : ws) {
            for (const int32_t y : ys) {
              for (const int32_t ryo : ryos) {
                for (int si = 0; si < 3; si++) {
                  for (int wi = 0; wi < 3; wi++) {
                    const float lastX = x + shearX[si];
                    const float lastW = w * shearW[wi];
                    std::vector<uint16_t> a((size_t)kW * kH, 0xA5A5);
                    std::vector<uint16_t> b((size_t)kW * kH, 0xA5A5);
                    gfx2d::Target ta = gfx2d::makeTarget(a.data(), kW, kH);
                    race_road_ref::Target rb{b.data(), kW, kH};
                    gfx2d::gfxDrawRaceTunnel(ta, x, y, w, ryo, lastX, lastW,
                                             gc, gf, gd);
                    race_road_ref::drawRaceTunnel(rb, x, y, w, ryo, lastX,
                                                  lastW, rc, rf, rd);
                    CAPTURE(x, w, y, ryo, lastX, lastW, di, flagMasks[fi]);
                    const int diff = firstPixelDiff(a, b);
                    if (diff >= 0) {
                      INFO("first diff at pixel " << diff << " (x="
                           << (diff % kW) << ", y=" << (diff / kW) << ")");
                    }
                    REQUIRE(diff < 0);
                  }
                }
              }
            }
          }
        }
      }
    }
  }

  SECTION("record/replay carries fractional x end-to-end") {
    gfx2d::Gfx2DRecorder rec;
    REQUIRE(gfx2d::gfxRecorderInit(rec, 64 * 1024, 4 * 1024));
    const float x = 160.37f;
    REQUIRE(gfx2d::gfxRecRaceOutdoor(rec, 1, x, 150, 0.6f, 13, x - 3.5f, 0.42f,
                                     gc, gfxFlags(0x1f), gfxDims(refDims[0])));
    REQUIRE(gfx2d::gfxRecRaceTunnel(rec, 1, x + 0.25f, 120, 0.31f, 41, x, 0.5f,
                                    gc, gfxFlags(0x1f), gfxDims(refDims[1])));
    std::vector<uint16_t> imm((size_t)kW * kH, 0xA5A5);
    std::vector<uint16_t> rep((size_t)kW * kH, 0xA5A5);
    gfx2d::Target ti = gfx2d::makeTarget(imm.data(), kW, kH);
    gfx2d::Target tr = gfx2d::makeTarget(rep.data(), kW, kH);
    gfx2d::gfxDrawRaceOutdoor(ti, x, 150, 0.6f, 13, x - 3.5f, 0.42f, gc,
                              gfxFlags(0x1f), gfxDims(refDims[0]));
    gfx2d::gfxDrawRaceTunnel(ti, x + 0.25f, 120, 0.31f, 41, x, 0.5f, gc,
                             gfxFlags(0x1f), gfxDims(refDims[1]));
    gfx2d::gfxReplay(rec, tr, 3, 0);
    REQUIRE(memcmp(imm.data(), rep.data(), kPixBytes) == 0);
    gfx2d::gfxRecorderFree(rec);
  }

  SECTION("calculateRoadProperties matches the reference in both scroll modes") {
    const float yVals[] = {-20.0f, 0.0f, 30.5f, 90.0f, 120.0f, 179.5f, 180.0f,
                           260.0f};
    const float distVals[] = {0.0f, 7.5f, 1234.25f};
    const float horizons[] = {55.0f, 90.0f};
    const float bases[] = {56.0f, 120.0f, 180.0f, 240.0f};
    const float offsets[] = {-63.5f, 0.0f, 41.25f};
    for (const float y : yVals) {
      for (const float distance : distVals) {
        for (const float horizonY : horizons) {
          for (const float baselineY : bases) {
            for (const float roadXOffset : offsets) {
              for (int mode = ROAD_SCROLL_WORLD; mode <= ROAD_SCROLL_CLASSIC;
                   mode++) {
                float fx = 0, fw = 0, rx = 0, rw = 0;
                int32_t fr = 0, rr = 0;
                calculateRoadProperties(y, distance, horizonY, baselineY,
                                        roadXOffset, &fx, &fw, &fr, mode);
                race_road_ref::calculateRoadProperties(
                    y, distance, horizonY, baselineY, roadXOffset, &rx, &rw,
                    &rr, mode);
                CAPTURE(y, distance, horizonY, baselineY, roadXOffset, mode);
                REQUIRE(memcmp(&fx, &rx, sizeof(float)) == 0);
                REQUIRE(memcmp(&fw, &rw, sizeof(float)) == 0);
                REQUIRE(fr == rr);
              }
            }
          }
        }
      }
    }
  }
}