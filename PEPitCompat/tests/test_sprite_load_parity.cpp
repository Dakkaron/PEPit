/*
 * PEPitCompat — sprite LOAD parity gate (all BMP formats x load options).
 *
 * The golden blit scenes load their fixtures at options=0 / 24bpp only, so
 * the 16bpp (BI_BITFIELDS, with and without the 0x43 alpha flag), 32bpp
 * (alpha) parse branches and the FLIPPED_H/V + DITHER_TRANSPARENCY options
 * had no independent gate — yet shipped games use them heavily (the dragon
 * and farm content is mostly 16/32bpp, the race pitstop cars load FLIPPED_H,
 * LoadSprite passes flip options). This test generates one BMP per
 * format/option/mask combination, loads it through the fork's loadBmp and
 * through gfx2d's gfxSpriteLoadBmp, and memcmp's the raw sprite buffers.
 */

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "Arduino.h"
#include "SD_MMC.h"
#include "gfx2d.hpp"
#include "TFT_eSPI.h"
#include "hardware/gfxHandler.hpp"  // tft
#include "fork_sprite_ref.hpp"      // fork loadBmp reference
#include "test_helpers.h"

namespace {

constexpr int kSW = 13;  // odd width -> exercises row padding (1/2/0 bytes)
constexpr int kSH = 7;   // odd height -> exercises the oddRow dither parity

struct BmpSpec {
  const char* name;
  uint16_t bitCount;
  uint32_t compression;
  uint16_t mask;
  uint8_t options;      // gfxHandler options (== gfx2d option bits)
  bool alphaFlag16;     // 16bpp: byte 0x43 == 0x80
};

// Deterministic pixel value per (x, y): probe pixels first (mask color,
// near-mask variants, alpha 0/1 for the alpha formats), then a pattern.
static uint32_t pixelRGB(int x, int y, uint16_t mask) {
  if (x == 1 && y == 1) return mask;                       // exact mask hit
  if (x == 2 && y == 1) return (mask & 0xFFDF) | 0x0020;   // dither-flipped variant
  if (x == 3 && y == 2) return 0x0000;                     // black
  if (x == 4 && y == 3) return 0xF800;                     // red
  if (x == 5 && y == 4) return 0x07E0;                     // green
  if (x == 6 && y == 5) return 0x001F;                     // blue
  return (uint32_t)(((x * 7 + y * 13) * 2654435761u) & 0xFFFF);
}

static void put16(std::string& s, uint16_t v) {
  s.push_back((char)(v & 0xFF));
  s.push_back((char)((v >> 8) & 0xFF));
}
static void put32(std::string& s, uint32_t v) {
  s.push_back((char)(v & 0xFF));
  s.push_back((char)((v >> 8) & 0xFF));
  s.push_back((char)((v >> 16) & 0xFF));
  s.push_back((char)((v >> 24) & 0xFF));
}

// Builds the BMP for the spec; rows bottom-up, rows padded to 4 bytes.
static std::string makeBmp(const BmpSpec& spec) {
  const int bpp = spec.bitCount / 8;
  const int rowBytes = (kSW * bpp + 3) & ~3;
  const int imgBytes = rowBytes * kSH;
  std::string s;
  s.push_back('B');
  s.push_back('M');
  put32(s, 14 + 40 + imgBytes);
  put16(s, 0);
  put16(s, 0);
  put32(s, 14 + 40);
  put32(s, 40);
  put32(s, (uint32_t)kSW);
  put32(s, (uint32_t)kSH);
  put16(s, 1);
  put16(s, spec.bitCount);
  put32(s, spec.compression);
  put32(s, (uint32_t)imgBytes);
  put32(s, 2835);
  put32(s, 2835);
  put32(s, 0);
  put32(s, 0);

  for (int y = kSH - 1; y >= 0; y--) {  // bottom-up
    for (int x = 0; x < kSW; x++) {
      const uint32_t rgb = pixelRGB(x, y, spec.mask);
      const uint8_t r = (rgb >> 11) & 0x1F, g = (rgb >> 5) & 0x3F, b = rgb & 0x1F;
      if (spec.bitCount == 24) {
        s.push_back((char)(b * 255 / 31));
        s.push_back((char)(g * 255 / 63));
        s.push_back((char)(r * 255 / 31));
      } else if (spec.bitCount == 32) {
        // Alpha 0 probe pixels: (x==7,y==1) fully transparent, (x==8,y==1)
        // alpha 255. The parse branch keys on a == 0 exactly.
        const uint8_t a = (x == 7 && y == 1) ? 0 : 255;
        s.push_back((char)(b * 255 / 31));
        s.push_back((char)(g * 255 / 63));
        s.push_back((char)(r * 255 / 31));
        s.push_back((char)a);
      } else {  // 16bpp
        if (spec.alphaFlag16) {
          // Little-endian 16-bit, bit 15 = alpha. (x==9,y==1) alpha 0.
          const uint16_t v = (uint16_t)((x == 9 && y == 1) ? 0x0000 : (rgb | 0x8000));
          s.push_back((char)(v & 0xFF));
          s.push_back((char)(v >> 8));
        } else {
          // Big-endian RGB565, stored verbatim by the parser.
          s.push_back((char)(rgb >> 8));
          s.push_back((char)(rgb & 0xFF));
        }
      }
    }
    for (int p = kSW * bpp; p < rowBytes; p++) s.push_back((char)0);
  }

  // The 16bpp alpha flag lives at file offset 0x43 — inside the first pixel
  // row. Force it after assembly so the flag byte is exactly 0x80/0x00.
  if (spec.bitCount == 16) {
    s[0x43] = spec.alphaFlag16 ? (char)0x80 : (char)0x00;
  }
  return s;
}

}  // namespace

TEST_CASE("sprite load parity: gfx2d loaders == fork loadBmp for every format/option",
          "[gfx2d][load][parity]") {
  auto root = pepit_test::makeSdRoot("sprite_load_parity");

  const BmpSpec specs[] = {
    // 24bpp (the golden-covered format) — regression anchor.
    {"b24_plain", 24, 0, 0x0000, 0, false},
    {"b24_flipHV", 24, 0, 0x0000, GFX2D_FLIPPED_H | GFX2D_FLIPPED_V, false},
    {"b24_dither", 24, 0, 0x0000, GFX2D_DITHER_TRANSPARENCY, false},
    {"b24_mask5a27", 24, 0, 0x5A27, 0, false},
    {"b24_mask_dither", 24, 0, 0x5A27, GFX2D_DITHER_TRANSPARENCY, false},
    // 16bpp BI_BITFIELDS, no alpha flag — verbatim big-endian store.
    {"b16_plain", 16, 3, 0x0000, 0, false},
    {"b16_flipH", 16, 3, 0x0000, GFX2D_FLIPPED_H, false},
    {"b16_dither", 16, 3, 0x5A27, GFX2D_DITHER_TRANSPARENCY, false},
    // 16bpp with the 0x43 alpha flag — bit-15 alpha, mask dither on the raw
    // 16-bit value.
    {"b16a_plain", 16, 3, 0x0000, 0, true},
    {"b16a_mask", 16, 3, 0x5A27, 0, true},
    // 32bpp BI_BITFIELDS — alpha-0 pixels key to the mask color.
    {"b32_plain", 32, 3, 0x0000, 0, false},
    {"b32_mask", 32, 3, 0x5A27, 0, false},
    {"b32_dither_flip", 32, 3, 0x0000, GFX2D_DITHER_TRANSPARENCY | GFX2D_FLIPPED_V, false},
  };

  for (const auto& spec : specs) {
    const std::string relPath = "gfx/" + std::string(spec.name) + ".bmp";
    const std::string path = "/" + relPath;  // app-visible path
    pepit_test::writeSdFile(root, relPath, makeBmp(spec));

    // Fork reference.
    TFT_eSprite sprFork(&tft);
    sprFork.setColorDepth(16);
    REQUIRE(loadBmp(&sprFork, path.c_str(), spec.options, spec.mask));
    REQUIRE(sprFork.width() == kSW);
    REQUIRE(sprFork.height() == kSH);

    // gfx2d.
    const int slot = gfx2d::gfxSpriteFindFree();
    REQUIRE(slot >= 0);
    REQUIRE(gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(slot), path.c_str(),
                                    spec.options, spec.mask));
    gfx2d::Sprite& s = gfx2d::gfxSpriteAt(slot);
    REQUIRE(s.w == kSW);
    REQUIRE(s.h == kSH);

    const uint16_t* forkFb = (const uint16_t*)sprFork.getPointer();
    int diffs = 0;
    int firstX = -1, firstY = -1;
    for (int y = 0; y < kSH; y++) {
      for (int x = 0; x < kSW; x++) {
        const uint16_t a = forkFb[y * kSW + x];
        const uint16_t b = s.pixels[y * kSW + x];
        if (a != b) {
          diffs++;
          if (firstX < 0) { firstX = x; firstY = y; }
        }
      }
    }
    INFO(spec.name << ": " << diffs << " diffs, first at (" << firstX << "," << firstY
                    << ") fork=0x" << std::hex << (firstX >= 0 ? forkFb[firstY * kSW + firstX] : 0)
                    << " gfx2d=0x" << (firstX >= 0 ? s.pixels[firstY * kSW + firstX] : 0)
                    << std::dec);
    REQUIRE(diffs == 0);

    // Sanity: the load produced non-trivial content (not two empty buffers).
    // DITHER_TRANSPARENCY on 24bpp legitimately collapses most pixels: the
    // fork's dither branch does NOT advance the source pointer, so the byte
    // stream misaligns after the first dithered pixel — gfx2d mirrors that
    // quirk byte-for-byte (the diffs==0 check above is the gate); the floor
    // only guards against a tautological empty-vs-empty pass.
    const bool dithered = (spec.options & GFX2D_DITHER_TRANSPARENCY) != 0;
    int nonBlack = 0;
    for (int i = 0; i < kSW * kSH; i++) nonBlack += (s.pixels[i] != 0) ? 1 : 0;
    INFO(spec.name << ": non-black " << nonBlack);
    REQUIRE(nonBlack > (dithered ? 0 : 10));

    gfx2d::gfxSpriteFree(s);
    sprFork.deleteSprite();
  }
}