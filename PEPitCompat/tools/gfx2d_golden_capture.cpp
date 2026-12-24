/*
 * gfx2d golden capture — renders every scene in tests/golden_scenes.hpp
 * through the CURRENT TFT_eSPI fork and writes the 320x240 RGB565 framebuffers
 * to tests/golden/<scene>.rgb565 (153,600 bytes each).
 *
 * The goldens are the Phase 1 parity gate: test_gfx2d.cpp renders the same
 * scenes through gfx2d and memcmp's against these files. Re-run only when the
 * fork's primitive semantics intentionally change (they are frozen).
 *
 * Usage: gfx2d_golden_capture [outputDir]   (default: tests/golden)
 */

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <unistd.h>

#include "Arduino.h"
#include "TFT_eSPI.h"
#include "SD_MMC.h"
#include "fork_sprite_ref.hpp"  // loadBmp, drawSprite, drawSpriteScaled/Transformed (fork reference)
#include "sdHandler.h"     // invalidateFileCaches
#include "hardware/MyFont.h"  // Font5x7Fixed (const => internal linkage per TU)
#include "golden_scenes.hpp"

using namespace golden_scenes;

static TFT_eSprite capSpr = TFT_eSprite(&tft);
static TFT_eSprite capSprs[4] = {
    TFT_eSprite(&tft), TFT_eSprite(&tft), TFT_eSprite(&tft), TFT_eSprite(&tft)};

static void setupSd() {
  std::filesystem::path dir = std::filesystem::temp_directory_path() /
      ("gfx2d_golden_" + std::to_string((long)::getpid())) / "sdroot";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  SD_MMC.setRootDir(dir.generic_string() + "/");
  SD_MMC.setFactorySeeding(false);
  SD_MMC.begin(nullptr, false);
  invalidateFileCaches();
  copySceneFixtures(dir.generic_string());
}

static void loadSceneSprites(const GfxScene& scene) {
  for (int i = 0; i < scene.spriteCount; i++) {
    std::string path = "/" + std::string(scene.spriteFiles[i]);
    if (!loadBmp(&capSprs[i], path.c_str())) {
      fprintf(stderr, "failed to load fixture %s\n", path.c_str());
      exit(1);
    }
  }
}

static void freeSceneSprites(const GfxScene& scene) {
  for (int i = 0; i < scene.spriteCount; i++) {
    capSprs[i].deleteSprite();
  }
}

static void runOps(TFT_eSprite& spr, const GfxScene& scene, const GfxOp* ops, int count) {
  for (int i = 0; i < count; i++) {
    const GfxOp& op = ops[i];
    switch (op.kind) {
      case OP_FILLScreen:
        // fillSprite, not fillScreen: the fork's fillScreen uses the raw
        // _width member (host TFT_WIDTH=240 portrait default), which does not
        // fill a 320x240 sprite on the host. fillSprite fills the viewport
        // (= whole sprite) and is what the firmware tests use.
        spr.fillSprite(op.color);
        break;
      case OP_FILLRECT:
        spr.fillRect(op.p[0], op.p[1], op.p[2], op.p[3], op.color);
        break;
      case OP_DRAWRECT:
        spr.drawRect(op.p[0], op.p[1], op.p[2], op.p[3], op.color);
        break;
      case OP_HLINE:
        spr.drawFastHLine(op.p[0], op.p[1], op.p[2], op.color);
        break;
      case OP_VLINE:
        spr.drawFastVLine(op.p[0], op.p[1], op.p[2], op.color);
        break;
      case OP_LINE:
        spr.drawLine(op.p[0], op.p[1], op.p[2], op.p[3], op.color);
        break;
      case OP_CIRCLE:
        spr.drawCircle(op.p[0], op.p[1], op.p[2], op.color);
        break;
      case OP_FCIRCLE:
        spr.fillCircle(op.p[0], op.p[1], op.p[2], op.color);
        break;
      case OP_TRIANGLE:
        // spr.fillTriangle (TFT_eSPI::fillTriangle, the Adafruit scanline the
        // firmware's spr.fillTriangle calls) — NOT gfxHandler::fillTriangle
        // (a dead fillQuad port with a different algorithm).
        spr.fillTriangle(op.p[0], op.p[1], op.p[2], op.p[3], op.p[4], op.p[5], op.color);
        break;
      case OP_TEXT: {
        uint8_t size = op.p[2] > 0 ? (uint8_t)op.p[2] : scene.textSize;
        uint8_t datum = op.p[3] >= 0 ? (uint8_t)op.p[3] : scene.textDatum;
        spr.setTextColor(op.color);
        spr.setTextSize(size);
        spr.setTextDatum(datum);
        spr.drawString(scene.strings + op.strIdx, op.p[0], op.p[1]);
        break;
      }
      case OP_BLIT:
        drawSprite(&spr, &capSprs[op.p[0]], op.p[1], op.p[2], op.p[3], op.alpha,
                   op.p[4], op.p[5], op.p[6], op.p[7], op.flags);
        break;
      case OP_BLIT_SCALED: {
        Vector2D pos = {op.f[0], op.f[1]};
        Vector2D scale = {op.f[2], op.f[3]};
        drawSpriteScaled(&spr, &capSprs[op.p[0]], &pos, &scale, op.flags,
                         (uint16_t)op.p[3], op.p[4], op.p[5], op.p[6], op.alpha);
        break;
      }
      case OP_BLIT_XFORM: {
        // Game-wrapper matrix formula: {c*scaleX, -s, s, c*scaleY}.
        float c = cosf(op.f[2]), s = sinf(op.f[2]);
        Matrix2D m = {c * op.f[3], -s, s, c * op.f[4]};
        Vector2D pos = {op.f[0], op.f[1]};
        drawSpriteTransformed(&spr, &capSprs[op.p[0]], &pos, &m, op.flags,
                              (uint16_t)op.p[3], op.p[4], op.p[5], op.p[6], op.alpha);
        break;
      }
      case OP_SHADED_TEXT: {
        // Transcription of the fork's gfxHandler printShaded: a shadow grid
        // drawn with print() at offset cursors, then the main text at the
        // original cursor. print() draws at the raw cursor ignoring datum —
        // the L_BASELINE datum the gfx2d runner uses is its exact equivalent.
        // p = {x, y, strength, sizeOverride}.
        uint8_t size = op.p[3] > 0 ? (uint8_t)op.p[3] : scene.textSize;
        spr.setTextSize(size);
        const char* str = scene.strings + op.strIdx;
        const int8_t strength = (int8_t)op.p[2];
        spr.setTextColor((uint16_t)op.shadeColor);
        for (int16_t xOffset = -(int8_t)strength; xOffset <= strength; xOffset += 2) {
          for (int16_t yOffset = -(int8_t)strength; yOffset <= strength; yOffset += 2) {
            spr.setCursor(op.p[0] + xOffset, op.p[1] + yOffset);
            spr.print(str);
          }
        }
        spr.setTextColor((uint16_t)op.color);
        spr.setCursor(op.p[0], op.p[1]);
        spr.print(str);
        break;
      }
    }
  }
}

static void runScene(const GfxScene& scene, uint16_t* fb) {
  (void)fb;
  if (scene.preCount > 0) runOps(capSprs[scene.preSlot], scene, scene.preOps, scene.preCount);
  runOps(capSpr, scene, scene.ops, scene.opCount);
}

int main(int argc, char** argv) {
  std::string outDir = (argc > 1) ? argv[1] : "tests/golden";
  std::filesystem::create_directories(outDir);

  setupSd();

  capSpr.setFreeFont(&Font5x7Fixed);
  capSpr.setColorDepth(16);
  uint16_t* fb = (uint16_t*)capSpr.createSprite(320, 240);
  if (!fb) {
    fprintf(stderr, "createSprite failed\n");
    return 1;
  }

  for (int s = 0; s < kSceneCount; s++) {
    loadSceneSprites(kScenes[s]);
    runScene(kScenes[s], fb);
    freeSceneSprites(kScenes[s]);
    std::string path = outDir + "/" + kScenes[s].name + ".rgb565";
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
      fprintf(stderr, "cannot open %s\n", path.c_str());
      return 1;
    }
    size_t written = fwrite(fb, 2, 320 * 240, f);
    fclose(f);
    if (written != 320 * 240) {
      fprintf(stderr, "short write %s\n", path.c_str());
      return 1;
    }
    printf("captured %s (%d ops)\n", kScenes[s].name, kScenes[s].opCount);
  }

  capSpr.deleteSprite();
  printf("done: %d scenes -> %s\n", kSceneCount, outDir.c_str());
  return 0;
}