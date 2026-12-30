/*
 * PEPitCompat — Phase 3 gates: strip-streamed 3D early-Z identity.
 *
 * Renders the dragon frame-0 scene from one bucket state twice: the strip
 * compositor with early-Z OFF (painter walk) and with early-Z ON (near->far
 * opaque + read-only keyed pass). Spec 4.5 identity gate: early-Z only skips
 * pixels the painter would overwrite, so both states must be byte-identical —
 * including the 0xCD primer (every strip pixel is BG-filled + presented).
 * (The legacy full-frame rasterization reference went with the removed
 * double-buffered pipeline; drawWorld3D is strip-only now.)
 *
 * Second case: ground-only scene (single depth layer). Third: z-fighting
 * probe — a second coplanar ground quad with a distinct tint, so a tie
 * resolution that diverges from the painter's bucket LIFO / early-Z strict
 * test would show; both pin the first-inserted quad (byte-identical).
 */

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "Arduino.h"
#include "sdl_panel.hpp"
#include "engine3d.hpp"
#include "dragon_scene.hpp"

namespace {

std::vector<uint16_t> captureStrip(bool zbuf) {
    initSDLBuffer();
    REQUIRE(sdl_tft_buffer != nullptr);
    memset(sdl_tft_buffer, 0xCD, (size_t)320 * 240 * sizeof(uint16_t));
    setWorld3DBG3D(0x0000);
    setWorld3DZBuffer3D(zbuf);
    updateWorld3D();
    drawWorld3D();
    setWorld3DZBuffer3D(false);
    std::vector<uint16_t> fb((size_t)320 * 240);
    memcpy(fb.data(), sdl_tft_buffer, fb.size() * sizeof(uint16_t));
    return fb;
}

// World/viewport state outlives a test case; without this the next case that
// calls RenderWorld() (e.g. the lua recorder parity gate) composites the
// leftover world into its 3D strip pass.
struct WorldResetGuard {
    ~WorldResetGuard() { resetWorld3D(); }
};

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
    WorldResetGuard resetGuard;
    dragon_scene::seedSd("engine3d_strip_parity");
    dragon_scene::buildDragonScene(false);

    std::vector<uint16_t> painter = captureStrip(false);
    std::vector<uint16_t> earlyZ = captureStrip(true);
    compare(painter, earlyZ, "early-Z vs painter");
}

TEST_CASE("engine3d strip stream: ground-only parity (single depth layer)", "[strip3d][parity]") {
    WorldResetGuard resetGuard;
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

    std::vector<uint16_t> painter = captureStrip(false);
    std::vector<uint16_t> earlyZ = captureStrip(true);
    compare(painter, earlyZ, "ground-only early-Z vs painter");
}

TEST_CASE("engine3d strip stream: z-fighting probe (coplanar ground quads)", "[strip3d][parity]") {
    WorldResetGuard resetGuard;
    dragon_scene::seedSd("engine3d_strip_zfight");
    dragon_scene::buildDragonScene(false);
    // Pin the shading mode the tint probe needs: vertex shading folds the
    // entity color into the plane texels (per-pixel shading ignores it), and
    // an explicitly-run fillbench case would otherwise leave PERPIXEL armed.
    setShadingMode3D(SHADING3D_VERTEX);

    // Second unkeyed plane quad at the same height: equal per-pixel depth.
    // The green tint makes the tie observable — painter (bucket LIFO,
    // last-drawn-wins) and early-Z (insertion-order walk, strict test) both
    // resolve the tie to the first-inserted quad, so both frames must show
    // ground1; a divergent tie-break would paint green ground2 pixels.
    int16_t texGround = loadTexture3D(String("/gfx/ground.bmp"));
    REQUIRE(texGround >= 0);
    int16_t ground2 = createPlane3D(texGround, -1, true, 400);
    REQUIRE(ground2 >= 0);
    scaleEntity3D(ground2, 64, 1, 64);
    positionEntity3D(ground2, 0, 0, 0);
    entityColor3D(ground2, 0, 255, 0);

    std::vector<uint16_t> painter = captureStrip(false);
    std::vector<uint16_t> earlyZ = captureStrip(true);
    compare(painter, earlyZ, "z-fight early-Z vs painter");
}