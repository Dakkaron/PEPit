/*
 * PEPitCompat — gfx2d primitive parity gate (strip-streaming Phase 1)
 *
 * Renders tests/golden_scenes.hpp through gfx2d and memcmp's every frame
 * against the frozen golden frames in tests/golden (captured with the
 * display fork before its removal). Byte-identical or fail.
 */

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <ios>
#include <string>
#include <vector>

#include "gfx2d.hpp"
#include "gfx_backend.h"
#include "SD_MMC.h"
#include "sdHandler.h"
#include "sdl_panel.hpp"
#include "engine3d.hpp"
#include "gfxHandler.hpp"  // L_BASELINE / TL_DATUM (was transitive via engine3d.hpp)
#include "hardware/MyFont.h"  // Font5x7Fixed (const => internal linkage per TU)
#include "golden_scenes.hpp"
#include "test_helpers.h"

using namespace golden_scenes;
using pepit_test::makeSdRoot;

#ifndef GFX2D_GOLDEN_DIR
#define GFX2D_GOLDEN_DIR "tests/golden"
#endif

namespace {

void renderOps(gfx2d::Target& t, const GfxScene& scene, const GfxOp* ops, int count) {
    for (int i = 0; i < count; i++) {
        const GfxOp& op = ops[i];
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
            case OP_SHADED_TEXT: {
                // printShaded: shadow grid + main text; print() draws at the raw
                // cursor, which L_BASELINE mirrors (the capture side prints via the
                // fork's own print()).
                gfx2d::TextStyle style;
                style.color = (uint16_t)op.color;
                style.bgColor = (uint16_t)op.color;
                style.size = op.p[3] > 0 ? (uint8_t)op.p[3] : (uint8_t)scene.textSize;
                style.datum = L_BASELINE;
                gfx2d::gfxDrawStringShaded(t, scene.strings + op.strIdx, op.p[0], op.p[1],
                                           (int8_t)op.p[2], style, (uint16_t)op.shadeColor);
                break;
            }
        }
    }
}

std::vector<uint16_t> renderGfx2d(const GfxScene& scene) {
    std::vector<uint16_t> fb((size_t)320 * 240, 0);
    gfx2d::Target t = gfx2d::makeTarget(fb.data(), 320, 240);
    if (scene.preCount > 0) {
        gfx2d::Sprite& s = gfx2d::gfxSpriteAt(scene.preSlot);
        gfx2d::Target st = gfx2d::makeTarget(s.pixels, s.w, s.h);
        renderOps(st, scene, scene.preOps, scene.preCount);
    }
    renderOps(t, scene, scene.ops, scene.opCount);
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
        FAIL("golden file missing: " + path + " — frozen goldens are committed in tests/golden");
    }
    std::vector<uint16_t> buf((size_t)320 * 240);
    size_t got = fread(buf.data(), 2, buf.size(), f);
    fclose(f);
    if (got != buf.size()) {
        FAIL("golden file truncated: " + path);
    }
    return buf;
}

// Scene -> recorder calls. Everything lands on UNDER; replay with both
// layers set must reproduce the immediate-render pixels exactly.
bool recordScene(gfx2d::Gfx2DRecorder& rec, const GfxScene& scene) {
    constexpr uint8_t L = gfx2d::GFX2D_LAYER_UNDER;
    for (int i = 0; i < scene.opCount; i++) {
        const GfxOp& op = scene.ops[i];
        switch (op.kind) {
            case OP_FILLScreen:
                if (!gfx2d::gfxRecBG(rec, L, op.color)) return false;
                break;
            case OP_FILLRECT:
                if (!gfx2d::gfxRecFillRect(rec, L, op.p[0], op.p[1], op.p[2], op.p[3], op.color)) return false;
                break;
            case OP_DRAWRECT:
                if (!gfx2d::gfxRecDrawRect(rec, L, op.p[0], op.p[1], op.p[2], op.p[3], op.color)) return false;
                break;
            case OP_HLINE:
                if (!gfx2d::gfxRecHLine(rec, L, op.p[0], op.p[1], op.p[2], op.color)) return false;
                break;
            case OP_VLINE:
                if (!gfx2d::gfxRecVLine(rec, L, op.p[0], op.p[1], op.p[2], op.color)) return false;
                break;
            case OP_LINE:
                if (!gfx2d::gfxRecLine(rec, L, op.p[0], op.p[1], op.p[2], op.p[3], op.color)) return false;
                break;
            case OP_CIRCLE:
                if (!gfx2d::gfxRecCircle(rec, L, op.p[0], op.p[1], op.p[2], op.color)) return false;
                break;
            case OP_FCIRCLE:
                if (!gfx2d::gfxRecFCircle(rec, L, op.p[0], op.p[1], op.p[2], op.color)) return false;
                break;
            case OP_TRIANGLE:
                if (!gfx2d::gfxRecTriangle(rec, L, op.p[0], op.p[1], op.p[2], op.p[3],
                                           op.p[4], op.p[5], op.color)) return false;
                break;
            case OP_BLIT:
                if (!gfx2d::gfxRecBlit(rec, L, op.p[0], op.p[1], op.p[2], op.p[3], op.alpha,
                                       op.p[4], op.p[5], op.p[6], op.p[7], op.flags)) return false;
                break;
            case OP_BLIT_SCALED:
                if (!gfx2d::gfxRecBlitScaled(rec, L, op.p[0], op.f[0], op.f[1], op.f[2], op.f[3],
                                             op.flags, op.p[3], op.p[4], op.p[5], op.p[6], op.alpha))
                    return false;
                break;
            case OP_BLIT_XFORM: {
                float c = cosf(op.f[2]), s = sinf(op.f[2]);
                gfx2d::Gfx2DMatrix2D m = {c * op.f[3], -s, s, c * op.f[4]};
                if (!gfx2d::gfxRecBlitXform(rec, L, op.p[0], op.f[0], op.f[1], m, op.flags,
                                            op.p[3], op.p[4], op.p[5], op.p[6], op.alpha))
                    return false;
                break;
            }
            case OP_TEXT: {
                uint8_t size = op.p[2] > 0 ? (uint8_t)op.p[2] : (uint8_t)scene.textSize;
                uint8_t datum = op.p[3] >= 0 ? (uint8_t)op.p[3] : (uint8_t)scene.textDatum;
                if (!gfx2d::gfxRecText(rec, L, scene.strings + op.strIdx, op.p[0], op.p[1],
                                       op.color, size, datum))
                    return false;
                break;
            }
            case OP_SHADED_TEXT: {
                uint8_t size = op.p[3] > 0 ? (uint8_t)op.p[3] : (uint8_t)scene.textSize;
                if (!gfx2d::gfxRecTextShaded(rec, L, scene.strings + op.strIdx, op.p[0],
                                             op.p[1], (int8_t)op.p[2], op.color, op.shadeColor,
                                             size, L_BASELINE))
                    return false;
                break;
            }
        }
    }
    return true;
}

size_t diffPixels(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b) {
    size_t diffs = 0;
    for (size_t i = 0; i < a.size(); i++) diffs += (a[i] != b[i]);
    return diffs;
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
        }
        INFO("differing pixels: " << diffs << " / " << golden.size());
        REQUIRE(diffs == 0);
    }
}

TEST_CASE("gfx2d recorder replay reproduces goldens byte-for-byte", "[gfx2d][recorder]") {
    std::string sdRoot = makeSdRoot("gfx2d_recorder");
    copySceneFixtures(sdRoot);
    gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);

    for (int s = 0; s < kSceneCount; s++) {
        const GfxScene& scene = kScenes[s];
        std::vector<uint16_t> golden = loadGolden(scene.name);
        loadSceneSprites(sdRoot, scene);
        if (scene.preCount > 0) {
            // Offscreen draws are immediate (never recorded); apply before replay
            // exactly as the record pass would.
            gfx2d::Sprite& s = gfx2d::gfxSpriteAt(scene.preSlot);
            gfx2d::Target st = gfx2d::makeTarget(s.pixels, s.w, s.h);
            renderOps(st, scene, scene.preOps, scene.preCount);
        }

        gfx2d::Gfx2DRecorder rec;
        REQUIRE(gfx2d::gfxRecorderInit(rec, 8192, 4096));
        REQUIRE(recordScene(rec, scene));
        REQUIRE(rec.dropped == 0);
        REQUIRE(rec.cmdCount == (uint32_t)scene.opCount);

        std::vector<uint16_t> fb((size_t)320 * 240, 0);
        gfx2d::Target t = gfx2d::makeTarget(fb.data(), 320, 240);
        gfx2d::gfxReplay(rec, t, 3);  // both layers

        freeSceneSprites(scene);
        gfx2d::gfxRecorderFree(rec);

        INFO("scene: " << scene.name);
        REQUIRE(diffPixels(golden, fb) == 0);
    }
}

TEST_CASE("gfx2d recorder band-clipped replay matches goldens", "[gfx2d][recorder]") {
    std::string sdRoot = makeSdRoot("gfx2d_bands");
    copySceneFixtures(sdRoot);
    gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);

    constexpr int16_t kHStrip = 16;  // Q7
    for (int s = 0; s < kSceneCount; s++) {
        const GfxScene& scene = kScenes[s];
        std::vector<uint16_t> golden = loadGolden(scene.name);
        loadSceneSprites(sdRoot, scene);
        if (scene.preCount > 0) {
            gfx2d::Sprite& s = gfx2d::gfxSpriteAt(scene.preSlot);
            gfx2d::Target st = gfx2d::makeTarget(s.pixels, s.w, s.h);
            renderOps(st, scene, scene.preOps, scene.preCount);
        }

        gfx2d::Gfx2DRecorder rec;
        REQUIRE(gfx2d::gfxRecorderInit(rec, 8192, 4096));
        REQUIRE(recordScene(rec, scene));

        std::vector<uint16_t> fb((size_t)320 * 240, 0);
        gfx2d::Target t = gfx2d::makeTarget(fb.data(), 320, 240);
        for (int16_t y0 = 0; y0 < 240; y0 += kHStrip) {
            int16_t y1 = (uint16_t)(y0 + kHStrip - 1) > 239 ? 239 : (int16_t)(y0 + kHStrip - 1);
            gfx2d::setClip(t, 0, y0, 319, y1);
            gfx2d::gfxReplay(rec, t, 3);
        }

        freeSceneSprites(scene);
        gfx2d::gfxRecorderFree(rec);

        INFO("scene: " << scene.name);
        REQUIRE(diffPixels(golden, fb) == 0);
    }
}

TEST_CASE("gfx2d recorder overflow drops commands and counts them", "[gfx2d][recorder]") {
    gfx2d::Gfx2DRecorder rec;
    // Command region holds exactly one 5-word FillRect (4 + 20 = 24 B) +
    // slack for a 4-word HLine (20 B); anything larger must drop.
    REQUIRE(gfx2d::gfxRecorderInit(rec, 48, 64));
    REQUIRE(gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, 0, 0, 10, 10, 0xF800));
    REQUIRE(gfx2d::gfxRecHLine(rec, gfx2d::GFX2D_LAYER_OVER, 0, 0, 5, 0x07E0));
    REQUIRE_FALSE(gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, 0, 0, 10, 10, 0x001F));
    REQUIRE(rec.dropped == 1);
    REQUIRE(rec.cmdCount == 2);

    // Command-count budget: tiny pool, many cheap ops.
    gfx2d::Gfx2DRecorder small;
    REQUIRE(gfx2d::gfxRecorderInit(small, 80, 16));  // 4 HLines (20 B each) max
    for (int i = 0; i < 20; i++) {
        gfx2d::gfxRecHLine(small, gfx2d::GFX2D_LAYER_UNDER, 0, i, 1, 0xFFFF);
    }
    REQUIRE(small.cmdCount == 4);
    REQUIRE(small.dropped == 16);

    // Text string pool exhaustion drops with counter.
    gfx2d::Gfx2DRecorder txt;
    REQUIRE(gfx2d::gfxRecorderInit(txt, 4096, 12));  // "0123456789\0" = 11 B fits
    REQUIRE(gfx2d::gfxRecText(txt, gfx2d::GFX2D_LAYER_UNDER, "0123456789", 0, 0, 0, 1, 0));
    REQUIRE_FALSE(gfx2d::gfxRecText(txt, gfx2d::GFX2D_LAYER_UNDER, "more", 0, 0, 0, 1, 0));
    REQUIRE(txt.dropped == 1);
    gfx2d::gfxRecorderFree(txt);
    gfx2d::gfxRecorderFree(small);
    gfx2d::gfxRecorderFree(rec);
}

TEST_CASE("gfx2d text keeps drawing past a decoded code point 0 (fork parity)",
          "[gfx2d][text]") {
    gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
    std::vector<uint16_t> a((size_t)320 * 240, 0), b((size_t)320 * 240, 0);
    gfx2d::Target ta = gfx2d::makeTarget(a.data(), 320, 240);
    gfx2d::Target tb = gfx2d::makeTarget(b.data(), 320, 240);
    gfx2d::TextStyle style;
    style.color = 0xFFFF;
    style.bgColor = style.color;
    style.size = 1;
    style.datum = TL_DATUM;
    // 0xC0 0x80 is an overlong encoding that decodes to code point 0; the
    // fork's drawString draws nothing for it and continues with the rest.
    // (Adjacent literals keep the hex escape from swallowing the "B".)
    gfx2d::gfxDrawString(ta, "A\xC0\x80" "B", 10, 10, style);
    gfx2d::gfxDrawString(tb, "AB", 10, 10, style);
    REQUIRE(diffPixels(a, b) == 0);
}

TEST_CASE("gfx2d backend presents strips and overlays into the SDL buffer",
          "[gfx2d][backend]") {
    initSDLBuffer();
    REQUIRE(sdl_tft_buffer != nullptr);
    memset(sdl_tft_buffer, 0, 320 * 240 * sizeof(uint16_t));
    // Marker rows around the present region must survive untouched.
    for (int x = 0; x < 320; x++) {
        sdl_tft_buffer[63 * 320 + x] = 0x1234;
        sdl_tft_buffer[80 * 320 + x] = 0x0BAD;
    }

    std::vector<uint16_t> strip((size_t)320 * 16);
    for (size_t i = 0; i < strip.size(); i++) strip[i] = (uint16_t)(i ^ 0xA5A5);
    REQUIRE(gfx2d::gfxBackendPresentStrip(0, 64, 320, 16, strip.data()));
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 320; x++) {
            REQUIRE(sdl_tft_buffer[(64 + y) * 320 + x] == strip[(size_t)y * 320 + x]);
        }
    }
    REQUIRE(sdl_tft_buffer[63 * 320] == 0x1234);
    REQUIRE(sdl_tft_buffer[80 * 320] == 0x0BAD);

    std::vector<uint16_t> hook((size_t)320 * 4, 0xF800);
    presentStrip3D(96, 4, hook.data());
    for (int x = 0; x < 320; x++) REQUIRE(sdl_tft_buffer[96 * 320 + x] == 0xF800);

    std::vector<uint16_t> ov((size_t)8 * 4, 0x07E0);
    REQUIRE(gfx2d::gfxBackendOverlayRect(100, 100, 8, 4, ov.data()));
    REQUIRE(sdl_tft_buffer[100 * 320 + 100] == 0x07E0);
    REQUIRE_FALSE(gfx2d::gfxBackendPresentStrip(0, 230, 320, 16, strip.data()));
    REQUIRE_FALSE(gfx2d::gfxBackendPresentStrip(-1, 0, 8, 8, strip.data()));
    REQUIRE_FALSE(gfx2d::gfxBackendPresentStrip(0, 0, 0, 8, strip.data()));
    REQUIRE_FALSE(gfx2d::gfxBackendPresentStrip(0, 0, 8, 8, nullptr));
}