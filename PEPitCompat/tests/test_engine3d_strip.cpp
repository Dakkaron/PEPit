/*
 * PEPitCompat — Phase 3 gate: strip-streamed 3D == full-frame 3D.
 *
 * Renders the dragon frame-0 scene twice from one bucket state: legacy
 * full-frame rasterization into the display framebuffer, and the strip
 * compositor (per-band BG fill + band-clipped raster + present through
 * gfx_backend into sdl_tft_buffer). Every pixel must match — the strip
 * path writes the whole frame (BG + 15 bands), so even the 0xCD primer
 * must not survive.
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

TEST_CASE("engine3d strip stream: dragon parity vs full-frame path", "[strip3d][parity]") {
    dragon_scene::seedSd("engine3d_strip_parity");
    dragon_scene::buildDragonScene(false);

    TFT_eSprite disp = TFT_eSprite(&tft);
    disp.setColorDepth(16);
    REQUIRE(disp.createSprite(320, 240, 1) != nullptr);

    // Legacy: full-frame 3D into the display fb (BG-primed like the game's
    // frame-start fillSprite).
    disp.fillSprite(0x0000);
    updateWorld3D(&disp);
    drawWorld3D(&disp);
    std::vector<uint16_t> legacy((size_t)320 * 240);
    memcpy(legacy.data(), disp.getPointer(), legacy.size() * sizeof(uint16_t));

    // Strip: same bucket state; each band BG-filled, rasterized, presented.
    initSDLBuffer();
    REQUIRE(sdl_tft_buffer != nullptr);
    memset(sdl_tft_buffer, 0xCD, 320 * 240 * sizeof(uint16_t));
    setWorld3DStrip3D(true);
    setWorld3DBG3D(0x0000);
    drawWorld3D(&disp);
    setWorld3DStrip3D(false);

    size_t diffs = 0;
    int firstX = -1, firstY = -1;
    uint16_t legacyPx = 0, stripPx = 0;
    int rowDiffs[240] = {0};
    int missing = 0, extra = 0, changed = 0;
    for (size_t i = 0; i < legacy.size(); i++) {
        if (legacy[i] != sdl_tft_buffer[i]) {
            int row = (int)(i / 320);
            if (diffs == 0) { firstX = (int)(i % 320); firstY = row; legacyPx = legacy[i]; stripPx = sdl_tft_buffer[i]; }
            rowDiffs[row]++;
            if (legacy[i] == 0x0000) extra++;
            else if (sdl_tft_buffer[i] == 0x0000) missing++;
            else changed++;
            diffs++;
        }
    }
    if (diffs != 0) {
        printf("FIRST DIFF (%d,%d): legacy=0x%04X strip=0x%04X\n", firstX, firstY, legacyPx, stripPx);
        printf("missing(strip=0)=%d extra(legacy=0)=%d changed=%d\n", missing, extra, changed);
        printf("rows with diffs:");
        for (int r = 0; r < 240; r++) if (rowDiffs[r]) printf(" %d:%d", r, rowDiffs[r]);
        printf("\n");
    }
    INFO("differing pixels: " << diffs << " / " << legacy.size());
    REQUIRE(diffs == 0);
    disp.deleteSprite();
}
