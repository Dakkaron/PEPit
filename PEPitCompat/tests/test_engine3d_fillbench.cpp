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
#include <fstream>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "Arduino.h"
#include "sdl_panel.hpp"
#include "engine3d.hpp"
#include "dragon_scene.hpp"
#include "test_helpers.h"

TEST_CASE("engine3d fillbench: dragon per-pixel B5 draw timing", "[fillbench][.disabled]") {
    dragon_scene::seedSd("engine3d_fillbench");
    dragon_scene::buildDragonScene(true);

    setShadingMode3D(SHADING3D_PERPIXEL);
    setLightBlockMode3D(4, 4, true, false, true);  // B5: 4x4 block, nm per pixel, 2NR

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

    printf("dragon fillbench (B5 per-pixel, %d frames, viewport 320x145):\n", FRAMES);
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
    setShadingMode3D(SHADING3D_VERTEX);  // do not leak PERPIXEL into later cases
}
TEST_CASE("engine3d fillbench: B5 (2-iter NR) vs per-pixel reference full-frame diff on dragon", "[fillbench][.disabled]") {
    dragon_scene::seedSd("engine3d_fillbench_diff");
    dragon_scene::buildDragonScene(true);
    setShadingMode3D(SHADING3D_PERPIXEL);
    initSDLBuffer();
    REQUIRE(sdl_tft_buffer != nullptr);

    struct Stats { int diffPx; int maxCh; long long chSum; long long chN; };
    for (int nearest = 0; nearest <= 1; nearest++) {
        setWorld3DNormalFilter3D(nearest != 0);
        setLightBlockMode3D(1, 1, false);  // per-pixel reference (blkMode 0)
        updateWorld3D();
        drawWorld3D();
        std::vector<uint16_t> a(sdl_tft_buffer, sdl_tft_buffer + 320 * 240);
        setLightBlockMode3D(4, 4, true, false, true);  // B5
        updateWorld3D();
        drawWorld3D();
        Stats st{0, 0, 0, 0};
        for (int i = 0; i < 320 * 240; i++) {
            uint16_t pa = __builtin_bswap16(a[i]), pb = __builtin_bswap16(sdl_tft_buffer[i]);
            if (pa == pb) continue;
            st.diffPx++;
            int dr = std::abs((int)((pa >> 11) & 31) - (int)((pb >> 11) & 31));
            int dg = std::abs((int)((pa >> 5) & 63) - (int)((pb >> 5) & 63));
            int db = std::abs((int)(pa & 31) - (int)(pb & 31));
            st.maxCh = std::max(st.maxCh, std::max(dr, std::max(dg, db)));
            st.chSum += dr + dg + db;
            st.chN += 3;
        }
        printf("reference-vs-B5 (%s nm): diffPx=%d (%.3f%%)  maxChDiff=%d  meanChDiff=%.4f\n",
               nearest ? "nearest" : "bilinear", st.diffPx,
               100.0 * st.diffPx / (320 * 240), st.maxCh,
               st.chN ? (double)st.chSum / st.chN : 0.0);
        fflush(stdout);
        CHECK(st.maxCh <= 2);          // measured: 1 (bilinear + nearest)
        CHECK(st.diffPx < 320 * 240 / 100);  // <1% gate; measured: 0.033% / 0.014%
    }
    setWorld3DNormalFilter3D(false);
    resetWorld3D();
    setShadingMode3D(SHADING3D_VERTEX);  // do not leak PERPIXEL into later cases
}

TEST_CASE("engine3d fillbench: B5 dragon snapshot dump (regression baseline)", "[fillbench][.disabled]") {
    dragon_scene::seedSd("engine3d_fillbench_dump");
    dragon_scene::buildDragonScene(true);
    setShadingMode3D(SHADING3D_PERPIXEL);
    setLightBlockMode3D(4, 4, true, false, true);  // B5
    initSDLBuffer();
    REQUIRE(sdl_tft_buffer != nullptr);
    updateWorld3D();
    drawWorld3D();
    std::ofstream out("/tmp/b5_dump.bin", std::ios::binary);
    if (!out.is_open()) SKIP("dump path /tmp unavailable");
    out.write((const char*)sdl_tft_buffer, 320 * 240 * 2);
    out.close();
    printf("dumped B5 dragon frame to /tmp/opencode/b5_dump.bin\n");
    int litDump = 0;
    for (int i = 0; i < 320 * 240; i++) if (sdl_tft_buffer[i]) litDump++;
    CHECK(litDump > 1000);
    resetWorld3D();
    setShadingMode3D(SHADING3D_VERTEX);  // do not leak PERPIXEL into later cases
}
