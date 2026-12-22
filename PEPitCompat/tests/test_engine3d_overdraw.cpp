/*
 * PEPitCompat — engine3d overdraw measurement (hidden: run with ./pepit_tests "[overdraw]")
 *
 * Phase 0 gate for strip-streaming early-Z (TASK_INFO/stripstreaming): renders
 * the dragon game's scene (real models/textures from SDCardContent) and reports
 * how many shaded pixels later buckets overwrite — the 3D-on-3D overdraw a
 * per-strip depth buffer with front-to-back early-Z would cut. The count is a
 * property of geometry + bucket sort, so host numbers equal device numbers;
 * only the performance delta needs hardware.
 *
 * Two scenes:
 *   - frame-0: faithful init.lua state (dragon + ground; torches/chests/rubble
 *     spawn during gameplay, hidden at init).
 *   - busy: frame-0 plus a prop-loaded placement (torches, chests, gold,
 *     rubble around the dragon) as an upper-bound estimate of gameplay frames.
 *
 * Requires ENGINE3D_OVERDRAW_STATS=1 (set by the compat CMake for pepit_core).
 */

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "Arduino.h"
#include "TFT_eSPI.h"
#include "engine3d.hpp"
#include "dragon_scene.hpp"

namespace {

World3DOverdrawStats3D renderTwoFrames(TFT_eSprite* disp) {
    // Static scene: two consecutive frames must produce identical counts.
    World3DOverdrawStats3D first, s;
    for (int frame = 0; frame < 2; frame++) {
        beginWorld3DFill3D(disp);
        updateWorld3D(disp);
        drawWorld3D(disp);
        getWorld3DOverdrawStats3D(frame == 0 ? &first : &s);
    }
    REQUIRE(first.shadedWrites == s.shadedWrites);
    REQUIRE(first.uniquePixels == s.uniquePixels);
    REQUIRE(s.uniquePixels > 0);
    REQUIRE(s.shadedWrites >= s.uniquePixels);
    REQUIRE(s.overwrittenWrites == s.shadedWrites - s.uniquePixels);
    REQUIRE(s.hist2 + s.hist3 + s.hist4plus <= s.overwrittenWrites);
    return s;
}

void report(const char* label, const World3DOverdrawStats3D& s) {
    double wastedPct = s.shadedWrites ? 100.0 * s.overwrittenWrites / s.shadedWrites : 0.0;
    std::cout << "overdraw(" << label << ", viewport 320x145):\n"
              << "  shaded writes   = " << s.shadedWrites << "\n"
              << "  unique pixels   = " << s.uniquePixels
              << " (" << 100.0 * s.uniquePixels / (320.0 * 145.0) << "% of viewport)\n"
              << "  overwritten     = " << s.overwrittenWrites
              << " (" << wastedPct << "% of writes)\n"
              << "  hist 2x/3x/4x+  = " << s.hist2 << " / " << s.hist3 << " / " << s.hist4plus
              << std::endl;
}

}  // namespace

TEST_CASE("engine3d overdraw: dragon frame-0 scene", "[overdraw][.disabled]") {
#if ENGINE3D_OVERDRAW_STATS
    dragon_scene::seedSd("engine3d_overdraw");
    dragon_scene::buildDragonScene(false);

    TFT_eSprite disp = TFT_eSprite(&tft);
    disp.setColorDepth(16);
    disp.createSprite(320, 240, 2);
    World3DOverdrawStats3D s = renderTwoFrames(&disp);
    report("dragon frame-0", s);
    disp.deleteSprite();
#else
    SKIP("built without ENGINE3D_OVERDRAW_STATS");
#endif
}

TEST_CASE("engine3d overdraw: dragon + props (busy-frame upper bound)", "[overdraw][.disabled]") {
#if ENGINE3D_OVERDRAW_STATS
    dragon_scene::seedSd("engine3d_overdraw");
    dragon_scene::buildDragonScene(true);

    setWorld3DDebug3D(true);
    TFT_eSprite disp = TFT_eSprite(&tft);
    disp.setColorDepth(16);
    disp.createSprite(320, 240, 2);
    World3DOverdrawStats3D s = renderTwoFrames(&disp);
    setWorld3DDebug3D(false);
    report("dragon + props", s);
    World3DPerf3D pf;
    getWorld3DPerf3D(&pf);
    std::cout << "  perf: trisSubmitted=" << pf.trisSubmitted << " trisClipped=" << pf.trisClipped
              << " spans=" << pf.spans << " pixels=" << pf.pixels << std::endl;
    disp.deleteSprite();
#else
    SKIP("built without ENGINE3D_OVERDRAW_STATS");
#endif
}