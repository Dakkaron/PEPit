/*
 * PEPitCompat — Phase 3 gates: strip-streamed 3D == full-frame 3D.
 *
 * Renders the dragon frame-0 scene from one bucket state: legacy full-frame
 * rasterization into the display framebuffer, the strip compositor with
 * early-Z OFF (painter walk), and with early-Z ON (near->far opaque +
 * read-only keyed pass). Spec 4.5 identity gate: early-Z only skips pixels
 * the painter would overwrite, so every state must be byte-identical —
 * including the 0xCD primer (every strip pixel is BG-filled + presented).
 *
 * Second case: ground-only scene (single depth layer). Third: z-fighting
 * probe — a second coplanar ground quad (equal depth; the painter resolves
 * ties by bucket LIFO order, early-Z by strict-test + insertion-order walk).
 */

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "Arduino.h"
#include "TFT_eSPI.h"
#include "engine3d.hpp"
#include "dragon_scene.hpp"

namespace {

std::vector<uint16_t> captureLegacy(TFT_eSprite& disp) {
    disp.fillSprite(0x0000);
    updateWorld3D(&disp);
    drawWorld3D(&disp);
    std::vector<uint16_t> fb((size_t)320 * 240);
    memcpy(fb.data(), disp.getPointer(), fb.size() * sizeof(uint16_t));
    return fb;
}

// Bucket state comes from the preceding legacy pass; drawWorld3D only needs
// the display for its width/height probe in strip mode.
std::vector<uint16_t> captureStrip(TFT_eSprite& disp, bool zbuf) {
    initSDLBuffer();
    REQUIRE(sdl_tft_buffer != nullptr);
    memset(sdl_tft_buffer, 0xCD, (size_t)320 * 240 * sizeof(uint16_t));
    setWorld3DStrip3D(true);
    setWorld3DBG3D(0x0000);
    setWorld3DZBuffer3D(zbuf);
    disp.fillSprite(0x0000);
    drawWorld3D(&disp);
    setWorld3DZBuffer3D(false);
    setWorld3DStrip3D(false);
    std::vector<uint16_t> fb((size_t)320 * 240);
    memcpy(fb.data(), sdl_tft_buffer, fb.size() * sizeof(uint16_t));
    return fb;
}

void compare(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b, const char* tag) {
    size_t diffs = 0;
    int firstX = -1, firstY = -1;
    uint16_t av = 0, bv = 0;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i] != b[i]) {
            if (diffs == 0) {
                firstX = (int)(i % 320);
                firstY = (int)(i / 320);
                av = a[i];
                bv = b[i];
            }
            diffs++;
        }
    }
    if (diffs != 0) {
        printf("%s: FIRST DIFF (%d,%d): a=0x%04X b=0x%04X\n", tag, firstX, firstY, av, bv);
        INFO(tag << " differing pixels: " << diffs << " / " << a.size());
    }
    REQUIRE(diffs == 0);
}

}  // namespace

TEST_CASE("engine3d strip stream: dragon parity, early-Z off and on", "[strip3d][parity]") {
    dragon_scene::seedSd("engine3d_strip_parity");
    dragon_scene::buildDragonScene(false);

    TFT_eSprite disp = TFT_eSprite(&tft);
    disp.setColorDepth(16);
    REQUIRE(disp.createSprite(320, 240, 1) != nullptr);

    std::vector<uint16_t> legacy = captureLegacy(disp);
    std::vector<uint16_t> painter = captureStrip(disp, false);
    compare(legacy, painter, "painter vs legacy");

    std::vector<uint16_t> earlyZ = captureStrip(disp, true);
    compare(legacy, earlyZ, "early-Z vs legacy");
    compare(painter, earlyZ, "early-Z vs painter");
    disp.deleteSprite();
}

TEST_CASE("engine3d strip stream: ground-only parity (single depth layer)", "[strip3d][parity]") {
    dragon_scene::seedSd("engine3d_strip_ground");
    resetWorld3D();
    int16_t texGround = loadTexture3D(String("/gfx/ground.bmp"));
    REQUIRE(texGround >= 0);
    int16_t ground = createPlane3D(texGround, -1, true, 400);
    REQUIRE(ground >= 0);
    scaleEntity3D(ground, 64, 1, 64);
    positionEntity3D(ground, 0, 0, 0);
    setWorld3DViewport3D(0, 30, 320, 145);
    int16_t cam = createCamera3D();
    REQUIRE(cam >= 0);
    cameraZoom3D(cam, 1.0f);
    cameraRange3D(cam, 20, 780);
    positionCamera3D(cam, 0, 115, -150);
    rotateCamera3D(cam, -34, 0, 0);
    ambientLight3D(12, 14, 22);

    TFT_eSprite disp = TFT_eSprite(&tft);
    disp.setColorDepth(16);
    REQUIRE(disp.createSprite(320, 240, 1) != nullptr);

    std::vector<uint16_t> legacy = captureLegacy(disp);
    std::vector<uint16_t> earlyZ = captureStrip(disp, true);
    compare(legacy, earlyZ, "ground-only early-Z vs legacy");
    disp.deleteSprite();
}

TEST_CASE("engine3d strip stream: z-fighting probe (coplanar ground quads)", "[strip3d][parity]") {
    dragon_scene::seedSd("engine3d_strip_zfight");
    dragon_scene::buildDragonScene(false);

    // Second unkeyed plane quad at the same height: equal per-pixel depth.
    int16_t texGround = loadTexture3D(String("/gfx/ground.bmp"));
    REQUIRE(texGround >= 0);
    int16_t ground2 = createPlane3D(texGround, -1, true, 400);
    REQUIRE(ground2 >= 0);
    scaleEntity3D(ground2, 64, 1, 64);
    positionEntity3D(ground2, 0, 0, 0);

    TFT_eSprite disp = TFT_eSprite(&tft);
    disp.setColorDepth(16);
    REQUIRE(disp.createSprite(320, 240, 1) != nullptr);

    std::vector<uint16_t> legacy = captureLegacy(disp);
    std::vector<uint16_t> earlyZ = captureStrip(disp, true);
    compare(legacy, earlyZ, "z-fight early-Z vs legacy");
    disp.deleteSprite();
}