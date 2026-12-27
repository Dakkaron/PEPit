/*
 * PEPitCompat — dragon per-pixel fill bench (hidden: ./pepit_tests "[fillbench]")
 *
 * Renders the dragon frame-0 scene (ground + normal-mapped plane, one flame
 * light, props) in per-pixel block-lighting mode and reports draw timings +
 * engine workload counters. Used to measure proportional effects of fill-path
 * C/C++ changes (option C base-pipeline work). Native timings are NOT ESP32
 * timings — only the relative change between two builds of the engine is
 * meaningful (same caveat as test_engine3d_perf.cpp).
 */

#include "catch_amalgamated.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "Arduino.h"
#include "sdl_panel.hpp"
#include "engine3d.hpp"
#include "dragon_scene.hpp"
#include "test_helpers.h"

TEST_CASE("engine3d fillbench: dragon per-pixel B3 draw timing", "[fillbench][.disabled]") {
    dragon_scene::seedSd("engine3d_fillbench");
    dragon_scene::buildDragonScene(true);

    setShadingMode3D(SHADING3D_PERPIXEL);
    setLightBlockMode3D(4, 4, true);  // B3: 4x4 block, nm per pixel

    initSDLBuffer();
    REQUIRE(sdl_tft_buffer != nullptr);
    setWorld3DDebug3D(true);

    const int WARMUP = 10;
    const int FRAMES = 60;
    double benchUpdateMs = 0, benchDrawMs = 0;
    for (int f = 0; f < WARMUP + FRAMES; f++) {
        auto t0 = std::chrono::steady_clock::now();
        updateWorld3D();
        auto t1 = std::chrono::steady_clock::now();
        drawWorld3D();
        auto t2 = std::chrono::steady_clock::now();
        blitWorld3DFrame3D();
        if (f >= WARMUP) {
            benchUpdateMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
            benchDrawMs += std::chrono::duration<double, std::milli>(t2 - t1).count();
        }
    }

    World3DPerf3D perf;
    getWorld3DPerf3D(&perf);

    int lit = 0;
    for (int i = 0; i < 320 * 240; i++) if (sdl_tft_buffer[i]) lit++;

    printf("dragon fillbench (B3 per-pixel, %d frames, viewport 320x145):\n", FRAMES);
    printf("  host wall   update=%.3f ms  draw=%.3f ms  total=%.3f ms\n",
           benchUpdateMs / FRAMES, benchDrawMs / FRAMES,
           (benchUpdateMs + benchDrawMs) / FRAMES);
    printf("  engine      update=%.3f ms  draw=%.3f ms (us counters / frame)\n",
           perf.updateUs / 1000.0 / FRAMES, perf.drawUs / 1000.0 / FRAMES);
    printf("  workload    tris=%.0f  spans=%.0f  px=%.0f per frame; lit=%d\n",
           (double)perf.trisSubmitted / FRAMES, (double)perf.spans / FRAMES,
           (double)perf.pixels / FRAMES, lit);
    fflush(stdout);

    CHECK(lit > 3000);
    CHECK(perf.pixels > 0);
    CHECK(benchDrawMs > 0.0);
    resetWorld3D();
}