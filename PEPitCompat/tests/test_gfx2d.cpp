/*
 * PEPitCompat — gfx2d primitive parity gate (strip-streaming Phase 1)
 *
 * Renders tests/golden_scenes.hpp through gfx2d and memcmp's every frame
 * against the golden captured from the current TFT_eSPI fork
 * (tools/gfx2d_golden_capture). Byte-identical or fail.
 */

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <cstdio>
#include <cmath>
#include <filesystem>
#include <ios>
#include <string>
#include <vector>

#include "gfx2d.hpp"
#include "SD_MMC.h"
#include "sdHandler.h"
#include "TFT_eSPI.h"
#include "hardware/MyFont.h"  // Font5x7Fixed (const => internal linkage per TU)
#include "golden_scenes.hpp"
#include "test_helpers.h"

using namespace golden_scenes;
using pepit_test::makeSdRoot;

#ifndef GFX2D_GOLDEN_DIR
#define GFX2D_GOLDEN_DIR "tests/golden"
#endif

namespace {

std::vector<uint16_t> renderGfx2d(const GfxScene& scene) {
  std::vector<uint16_t> fb((size_t)320 * 240, 0);
  gfx2d::Target t = gfx2d::makeTarget(fb.data(), 320, 240);
  for (int i = 0; i < scene.opCount; i++) {
    const GfxOp& op = scene.ops[i];
    switch (op.kind) {
      case OP_FILLScreen: gfx2d::fillScreen(t, op.color); break;
      case OP_FILLRECT: gfx2d::fillRect(t, op.p[0], op.p[1], op.p[2], op.p[3], op.color); break;
      case OP_DRAWRECT: gfx2d::drawRect(t, op.p[0], op.p[1], op.p[2], op.p[3], op.color); break;
      case OP_HLINE: gfx2d::drawFastHLine(t, op.p[0], op.p[1], op.p[2], op.color); break;
      case OP_VLINE: gfx2d::drawFastVLine(t, op.p[0], op.p[1], op.p[2], op.color); break;
      case OP_LINE: gfx2d::drawLine(t, op.p[0], op.p[1], op.p[2], op.p[3], op.color); break;
      case OP_CIRCLE: gfx2d::drawCircle(t, op.p[0], op.p[1], op.p[2], op.color); break;
      case OP_FCIRCLE: gfx2d::fillCircle(t, op.p[0], op.p[1], op.p[2], op.color); break;
      case OP_TRIANGLE:
        gfx2d::fillTriangle(t, op.p[0], op.p[1], op.p[2], op.p[3], op.p[4], op.p[5], op.color);
        break;
      case OP_BLIT:
        gfx2d::gfxBlitSprite(t, gfx2d::gfxSpriteAt(op.p[0]), op.p[1], op.p[2], op.p[3],
                             op.alpha, op.p[4], op.p[5], op.p[6], op.p[7], op.flags);
        break;
      case OP_BLIT_SCALED: {
        gfx2d::Gfx2DVector2D pos = {op.f[0], op.f[1]};
        gfx2d::Gfx2DVector2D scale = {op.f[2], op.f[3]};
        gfx2d::gfxBlitSpriteScaled(t, gfx2d::gfxSpriteAt(op.p[0]), &pos, &scale, op.flags,
                                   op.p[3], op.p[4], op.p[5], op.p[6], op.alpha);
        break;
      }
      case OP_BLIT_XFORM: {
        // Game-wrapper matrix formula: {c*scaleX, -s, s, c*scaleY}.
        float c = cosf(op.f[2]), s = sinf(op.f[2]);
        gfx2d::Gfx2DMatrix2D m = {c * op.f[3], -s, s, c * op.f[4]};
        gfx2d::Gfx2DVector2D pos = {op.f[0], op.f[1]};
        gfx2d::gfxBlitSpriteTransformed(t, gfx2d::gfxSpriteAt(op.p[0]), &pos, &m, op.flags,
                                        op.p[3], op.p[4], op.p[5], op.p[6], op.alpha);
        break;
      }
      case OP_TEXT: {
        gfx2d::TextStyle style;
        style.color = (uint16_t)op.color;
        style.bgColor = (uint16_t)op.color;  // fork setTextColor(c) sets fg==bg
        style.size = op.p[2] > 0 ? (uint8_t)op.p[2] : (uint8_t)scene.textSize;
        style.datum = op.p[3] >= 0 ? (uint8_t)op.p[3] : (uint8_t)scene.textDatum;
        gfx2d::gfxDrawString(t, scene.strings + op.strIdx, op.p[0], op.p[1], style);
        break;
      }
    }
  }
  return fb;
}

void loadSceneSprites(const std::string& sdRoot, const GfxScene& scene) {
  for (int i = 0; i < scene.spriteCount; i++) {
    std::string path = "/" + std::string(scene.spriteFiles[i]);
    if (!gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(i), path.c_str(), 0, 0)) {
      FAIL("failed to load fixture: " + path);
    }
  }
}

void freeSceneSprites(const GfxScene& scene) {
  for (int i = 0; i < scene.spriteCount; i++) {
    gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(i));
  }
}

std::vector<uint16_t> loadGolden(const std::string& name) {
  std::string path = std::string(GFX2D_GOLDEN_DIR) + "/" + name + ".rgb565";
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) {
    FAIL("golden file missing: " + path + " — run tools/gfx2d_golden_capture");
  }
  std::vector<uint16_t> buf((size_t)320 * 240);
  size_t got = fread(buf.data(), 2, buf.size(), f);
  fclose(f);
  if (got != buf.size()) {
    FAIL("golden file truncated: " + path);
  }
  return buf;
}

}  // namespace

TEST_CASE("gfx2d primitives match fork goldens byte-for-byte", "[gfx2d][parity]") {
  std::string sdRoot = makeSdRoot("gfx2d_parity");
  copySceneFixtures(sdRoot);
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);

  for (int s = 0; s < kSceneCount; s++) {
    const GfxScene& scene = kScenes[s];
    std::vector<uint16_t> golden = loadGolden(scene.name);
    loadSceneSprites(sdRoot, scene);
    std::vector<uint16_t> got = renderGfx2d(scene);
    freeSceneSprites(scene);

    size_t diffs = 0;
    int firstX = -1, firstY = -1;
    uint16_t goldenPx = 0, gotPx = 0;
    for (size_t i = 0; i < golden.size(); i++) {
      if (golden[i] != got[i]) {
        if (diffs == 0) {
          firstX = (int)(i % 320);
          firstY = (int)(i / 320);
          goldenPx = golden[i];
          gotPx = got[i];
        }
        diffs++;
      }
    }

    INFO("scene: " << scene.name);
    if (diffs != 0) {
      INFO("first diff at (" << firstX << "," << firstY << "): golden=0x"
           << std::hex << goldenPx << " gfx2d=0x" << gotPx << std::dec);
      printf("DEBUG %s: first diff (%d,%d) golden=0x%04X gfx2d=0x%04X, total=%zu\n",
             scene.name, firstX, firstY, goldenPx, gotPx, diffs);
    }
    INFO("differing pixels: " << diffs << " / " << golden.size());
    REQUIRE(diffs == 0);
  }
}