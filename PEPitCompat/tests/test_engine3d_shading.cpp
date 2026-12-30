/*
 * PEPitCompat — Unit tests: shading modes (VERTEX / PERPIXEL, raster 0-3 / 5)
 *
 * Covers the SHADING3D_VERTEX / SHADING3D_PERPIXEL pipeline: mode selection and
 * fallbacks, the biased normal-map encoding (texel code minus the mid code,
 * unit scales 16/32/16), the fixed-point light model against the float formula
 * ambient + color*ndl*att, the hardcoded block-lighting fills against the
 * per-pixel reference, the normal-map bilinear/nearest filter flag, and the
 * per-entity shading override. (SHADING3D_HYBRID and SHADING3D_PERPIXEL_FP
 * were removed 2026-12-29: glitchy / slower than the block options with no
 * visual gain; their tests went with them.)
 *
 * Engine conventions used here (resetWorld3D()): implicit camera entity at
 * (0,0,-100) with identity basis, so view position = world - camPos, zoom 1,
 * near 1, far 5000, 50% grey ambient, display 320x240,
 * projScale = 240 * 0.8660254.
 *
 * The half-25 cube fixture at the origin has its uv-mapped camera-facing face
 * at world z=-25 (view z 75, view normal -z), projecting to screen
 * x [91,229], y [51,189]; its center is the pixel (160,120). Front-face u
 * increases along world -y (OBJ vt mapping), so the lower screen half samples
 * texture u>=32.
 * A light that lights that face sits between camera and face (world z < -25);
 * a directional beam pointing +z shines onto it.
 */

#include "catch_amalgamated.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "Arduino.h"
#include "sdl_panel.hpp"
#include "engine3d.hpp"
#include "test_helpers.h"

using pepit_test::makeSdRoot;
using pepit_test::writeSdFile;

namespace {

constexpr double kProjScaleD = 240.0 * 0.8660254;  // zoom 1, display height 240

class Display3D {
public:
    Display3D() {
        initSDLBuffer();
    }
    void render() {
        updateWorld3D();
        drawWorld3D();
    }
    uint16_t pixel(int x, int y) {
        return __builtin_bswap16(sdl_tft_buffer[y * 320 + x]);
    }
    int litPixels() {
        int n = 0;
        for (int i = 0; i < 320 * 240; i++) if (sdl_tft_buffer[i]) n++;
        return n;
    }
    std::vector<uint16_t> snapshot() {
        std::vector<uint16_t> fb;
        fb.reserve(320 * 240);
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 320; x++) fb.push_back(pixel(x, y));
        return fb;
    }
};

std::string makeBmp24(int w, int h, void (*color)(int, int, uint8_t*, uint8_t*, uint8_t*)) {
    uint32_t rowSize = (w * 3 + 3) & ~3u;
    uint32_t imageSize = rowSize * h;
    std::string out(54, 0);
    auto put32 = [&out](size_t off, uint32_t v) {
        for (int i = 0; i < 4; i++) out[off + i] = char((v >> (8 * i)) & 0xFF);
    };
    auto put16 = [&out](size_t off, uint16_t v) {
        out[off] = char(v & 0xFF); out[off + 1] = char((v >> 8) & 0xFF);
    };
    out[0] = 'B'; out[1] = 'M';
    put32(2, 54 + imageSize);
    put32(10, 54);
    put32(14, 40);
    put32(18, w);
    put32(22, (uint32_t)h);
    put16(26, 1);
    put16(28, 24);
    for (int y = 0; y < h; y++) {  // bottom-up rows
        for (int x = 0; x < w; x++) {
            uint8_t r, g, b;
            color(x, h - 1 - y, &r, &g, &b);
            out += char(b); out += char(g); out += char(r);
        }
        out.append(rowSize - w * 3, 0);
    }
    return out;
}

// loadBmp narrows bytes with COMPOSE_RGB565 (R bits 3..7, G bits 2..7, B bits
// 3..7), so pre-scaling a 5-bit code by 8 and a 6-bit code by 4 stores the
// code exactly in the stored texel.
inline uint8_t c5(int code) { return (uint8_t)(code * 8); }
inline uint8_t c6(int code) { return (uint8_t)(code * 4); }

// Solid texture: 565 channels (31, 63, 31). Different widths per channel keep
// a channel mix-up from hiding behind equal values.
void solidColor(int, int, uint8_t* r, uint8_t* g, uint8_t* b) {
    *r = 248; *g = 255; *b = 248;
}

// Flat normal (0, 0, +1): mid codes R=15, G=31; B=31 is the +z endpoint
// (B mid would be 15 → nz=0).
void flatNormal(int, int, uint8_t* r, uint8_t* g, uint8_t* b) {
    *r = c5(15); *g = c6(31); *b = c5(31);
}

// Left texture half tilts the normal -T by 12/16, right half +T by 12/16.
void tiltNormal(int x, int, uint8_t* r, uint8_t* g, uint8_t* b) {
    *r = c5(x < 32 ? 3 : 27); *g = c6(31); *b = c5(31);
}

int red5(uint16_t c) { return (c >> 11) & 31; }
int green6(uint16_t c) { return (c >> 5) & 63; }
int blue5(uint16_t c) { return c & 31; }

// The solid texel modulated by a light level in 0..255.
int wantR5(int light8) { if (light8 < 0) light8 = 0; else if (light8 > 255) light8 = 255; return (31 * light8 + 128) >> 8; }
int wantG6(int light8) { if (light8 < 0) light8 = 0; else if (light8 > 255) light8 = 255; return (63 * light8 + 128) >> 8; }
int wantB5(int light8) { if (light8 < 0) light8 = 0; else if (light8 > 255) light8 = 255; return (31 * light8 + 128) >> 8; }

/*
 * Half-25 cube at the origin with per-face uv (each face covers the texture
 * once), loaded with the solid texture. resetWorld3D() wipes every pool, so
 * the fixture performs it itself and what it returns is valid until the next
 * reset.
 */
struct CubeFixture {
    std::filesystem::path root;
    int16_t mesh;
    int16_t cube;
    int16_t solidTex;
    int16_t flatTex;
    int16_t tiltTex;
    int16_t badTex;
};

CubeFixture makeCubeFixture(const char* name) {
    CubeFixture fx;
    fx.root = makeSdRoot(std::string("shading_") + name);
    writeSdFile(fx.root, "gfx/solid64.bmp", makeBmp24(64, 64, solidColor));
    writeSdFile(fx.root, "gfx/flat64.bmp", makeBmp24(64, 64, flatNormal));
    writeSdFile(fx.root, "gfx/tilt64.bmp", makeBmp24(64, 64, tiltNormal));
    writeSdFile(fx.root, "gfx/flat32.bmp", makeBmp24(32, 32, flatNormal));

    static const char* OBJ =
        "v 25 25 -25\nv -25 25 -25\nv -25 -25 -25\nv 25 -25 -25\n"
        "v 25 25 25\nv -25 25 25\nv -25 -25 25\nv 25 -25 25\n"
        "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
        "f 1/1/1 4/2/1 3/3/1\nf 1/1/1 3/3/1 2/4/1\n"
        "f 7/1/1 8/2/1 5/3/1\nf 7/1/1 5/3/1 6/4/1\n"
        "f 4/1/1 1/2/1 5/3/1\nf 4/1/1 5/3/1 8/4/1\n"
        "f 2/1/1 3/2/1 7/3/1\nf 2/1/1 7/3/1 6/4/1\n"
        "f 6/1/1 5/2/1 1/3/1\nf 6/1/1 1/3/1 2/4/1\n"
        "f 8/1/1 7/2/1 3/3/1\nf 8/1/1 3/3/1 4/4/1\n";
    writeSdFile(fx.root, "models/cube.obj", OBJ);

    resetWorld3D();
    fx.mesh = loadMesh3D(String("/models/cube.obj"));
    REQUIRE(fx.mesh >= 0);
    fx.solidTex = loadTexture3D(String("/gfx/solid64.bmp"));
    fx.flatTex = loadTexture3D(String("/gfx/flat64.bmp"));
    fx.tiltTex = loadTexture3D(String("/gfx/tilt64.bmp"));
    fx.badTex = loadTexture3D(String("/gfx/flat32.bmp"));
    REQUIRE(fx.solidTex >= 0);
    REQUIRE(fx.flatTex >= 0);
    REQUIRE(fx.tiltTex >= 0);
    REQUIRE(fx.badTex >= 0);
    setMeshTexture3D(fx.mesh, fx.solidTex);
    fx.cube = createEntity3D(fx.mesh);
    REQUIRE(fx.cube >= 0);
    return fx;
}

/*
 * Float reference for the front face of the fixture cube lit by a point light
 * on the face axis at world (0,0,-40): texel-center view position (vx, vy, 75),
 * light view position (0,0,60). The face normal is view -z, so
 * ndl = 15/dist and att = 1 - dist/range with dist = |texel - light|.
 */
double faceLight8(double px, double py, double lightR, double range) {
    double dx = -px, dy = -py, dz = -15.0;   // texel -> light
    double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    double ndl = 15.0 / dist;
    double att = 1.0 - dist / range;
    if (att < 0.0) att = 0.0;
    return 128.0 + lightR * ndl * att;
}

// View-space position of the center of cube-face pixel (x,y) at depth 75.
void facePixelView(int x, int y, double& vx, double& vy) {
    vx = (x + 0.5 - 160.0) * 75.0 / kProjScaleD;
    vy = (120.0 - (y + 0.5)) * 75.0 / kProjScaleD;
}

}  // namespace

TEST_CASE("engine3d: shading mode setter/getter and per-entity override", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("override");
    setShadingMode3D(SHADING3D_VERTEX);        // the world default is persistent state
    CHECK(getShadingMode3D() == SHADING3D_VERTEX);
    setShadingMode3D(SHADING3D_PERPIXEL + 1);   // above the maximum: refused
    CHECK(getShadingMode3D() == SHADING3D_VERTEX);
    setShadingMode3D(SHADING3D_PERPIXEL);
    CHECK(getShadingMode3D() == SHADING3D_PERPIXEL);
    setShadingMode3D(SHADING3D_VERTEX);

    int16_t light = createLight3D(130, 80, 30, 0, 0, -40, 100, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);

    setShadingMode3D(SHADING3D_PERPIXEL);
    Display3D d;
    d.render();

    // Face center: dist 15, ndl 1, att 0.85 -> light 238/196/153.
    uint16_t px = d.pixel(160, 120);
    CHECK(std::abs(red5(px) - wantR5(238)) <= 1);
    CHECK(std::abs(green6(px) - wantG6(196)) <= 1);
    CHECK(std::abs(blue5(px) - wantB5(153)) <= 1);

    auto perPixel = d.snapshot();

    // The vertex override re-shades the same geometry per-vertex (corner-lit
    // Gouraud), so the frames differ even though both light the face.
    setEntityShadingMode3D(fx.cube, SHADING3D_VERTEX);
    d.render();
    auto vertex = d.snapshot();
    bool differs = false;
    for (int i = 0; i < 320 * 240 && !differs; i++)
        if (vertex[i] != perPixel[i]) differs = true;
    CHECK(differs);
    CHECK(d.litPixels() > 15000);

    // -1 inherits the world default again: the exact same frame as before.
    setEntityShadingMode3D(fx.cube, -1);
    d.render();
    CHECK(d.snapshot() == perPixel);

    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}

TEST_CASE("engine3d: per-pixel shading renders without a usable normal map", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("fallback");

    // Wrong dimensions: the setter must refuse the map.
    setMeshNormalTexture3D(fx.mesh, fx.badTex);

    int16_t light = createLight3D(130, 80, 30, 0, 0, -40, 100, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);

    Display3D d;
    setShadingMode3D(SHADING3D_VERTEX);
    d.render();
    auto vertex = d.snapshot();

    setShadingMode3D(SHADING3D_PERPIXEL);
    d.render();
    auto perPixel = d.snapshot();
    CHECK(perPixel != vertex);              // per-pixel needs no map: it renders differently

    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}

TEST_CASE("engine3d: per-pixel shading matches the float light model across the face", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("parity");

    int16_t light = createLight3D(200, 200, 200, 0, 0, -40, 100, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);

    setShadingMode3D(SHADING3D_PERPIXEL);
    Display3D d;
    d.render();

    int checked = 0, slack = 0;
    for (int x = 100; x <= 220; x += 6) {
        for (int y = 60; y <= 180; y += 6) {
            double vx, vy;
            facePixelView(x, y, vx, vy);
            int want = wantR5((int)std::floor(faceLight8(vx, vy, 200.0, 100.0) + 0.5));
            int got = red5(d.pixel(x, y));
            if (got != want) {
                if (std::abs(got - want) <= 1) slack++;
                else FAIL("pixel " << x << "," << y << ": want " << want << " got " << got);
            }
            checked++;
        }
    }
    CHECK(checked >= 300);
    CHECK(slack <= 60);             // Q5/rsqrt rounding slack; more is a bug

    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}

TEST_CASE("engine3d: per-pixel shading handles directional lights and spotlight cones", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("dir_spot");

    // Beam along world -z shines away from the face: ambient only.
    int16_t dir = createLight3D(255, 255, 255, 0, 0, -40, 0, LIGHT3D_TYPE_DIRECTIONAL);
    REQUIRE(dir >= 0);
    setLightDirection3D(dir, 0, 0, -1);

    Display3D d;
    setShadingMode3D(SHADING3D_PERPIXEL);
    d.render();
    CHECK(std::abs(red5(d.pixel(160, 120)) - wantR5(128)) <= 1);

    // A beam along +z shines straight onto the face: 0.5 + 1.0 clamps to 1.
    setLightDirection3D(dir, 0, 0, 1);
    d.render();
    CHECK(std::abs(red5(d.pixel(160, 120)) - 31) <= 1);
    CHECK(std::abs(green6(d.pixel(160, 120)) - 63) <= 1);

    // Spotlight 15 in front of the face, 10/15 deg cone onto it: the center is
    // lit (dist 15, range 150 → att 0.90; both clamp to full red anyway),
    // a corner ~31 units off-axis (~64 deg from the beam) falls outside the
    // cone and stays at ambient.
    int16_t spot = createLight3D(255, 255, 255, 0, 0, -40, 150, LIGHT3D_TYPE_SPOT);
    REQUIRE(spot >= 0);
    setLightDirection3D(spot, 0, 0, 1);
    setLightCone3D(spot, 10, 15);
    freeLight3D(dir);
    d.render();
    CHECK(std::abs(red5(d.pixel(160, 120)) - wantR5(128 + (int)(255 * 0.90 + 0.5))) <= 2);
    CHECK(std::abs(red5(d.pixel(220, 180)) - wantR5(128)) <= 1);

    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}

TEST_CASE("engine3d: lit planes shade per-pixel with their own normal map", "[engine3d][shading]") {
    std::filesystem::path root = makeSdRoot("shading_plane");
    writeSdFile(root, "gfx/solid64.bmp", makeBmp24(64, 64, solidColor));
    writeSdFile(root, "gfx/flat64.bmp", makeBmp24(64, 64, flatNormal));

    resetWorld3D();
    int16_t tex = loadTexture3D(String("/gfx/solid64.bmp"));
    REQUIRE(tex >= 0);
    int16_t plane = createPlane3D(tex, -1, true, 48);
    REQUIRE(plane >= 0);
    positionEntity3D(plane, 0, -30, 0);

    // Light 50 above the ground plane: the plane normal is view +y so a light
    // above it lights it, and red/blue (both 255) must match exactly.
    int16_t light = createLight3D(255, 0, 255, 0, 20, 0, 150, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);

    setShadingMode3D(SHADING3D_PERPIXEL);
    Display3D d;
    d.render();
    CHECK(d.litPixels() > 18000);

    // Pixel (160,180) is on the ground below the light: view (0,-30,103.9),
    // light view (0,50,100) -> offset (0,80,-3.9), dist 80.1, att 0.466,
    // ndl 0.999 -> light 247 red/blue, 128 green.
    double dist = std::sqrt(80.0 * 80.0 + 3.9 * 3.9);
    int light8 = (int)(128.0 + 255.0 * (80.0 / dist) * (1.0 - dist / 150.0) + 0.5);
    uint16_t px = d.pixel(160, 180);
    CHECK(std::abs(red5(px) - wantR5(light8)) <= 2);
    CHECK(blue5(px) == red5(px));
    CHECK(std::abs(green6(px) - wantG6(128)) <= 1);

    // A plane normal map of matching size keeps the flat normal: same level.
    int16_t ntex = loadTexture3D(String("/gfx/flat64.bmp"));
    REQUIRE(ntex >= 0);
    setPlaneNormalTexture3D(plane, ntex);
    d.render();
    CHECK(std::abs(red5(d.pixel(160, 180)) - red5(px)) <= 1);

    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}

TEST_CASE("engine3d: 4x4 block lighting (B5) stays within tolerance of per-pixel; retired configs fall back to it exactly", "[engine3d][shading]") {
    std::filesystem::path root = makeSdRoot("shading_blocks");
    writeSdFile(root, "gfx/solid64.bmp", makeBmp24(64, 64, solidColor));

    resetWorld3D();
    int16_t tex = loadTexture3D(String("/gfx/solid64.bmp"));
    REQUIRE(tex >= 0);
    int16_t plane = createPlane3D(tex, -1, true, 48);
    REQUIRE(plane >= 0);
    positionEntity3D(plane, 0, -30, 0);
    int16_t light = createLight3D(255, 0, 255, 0, 20, 0, 150, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);

    setShadingMode3D(SHADING3D_PERPIXEL);
    Display3D d;
    d.render();
    REQUIRE(d.litPixels() > 18000);

    // Probes across the lit ground; shared light comes from the block origin,
    // so allow the position-error gradient (range 150 at ~80 distance).
    static const int16_t probeX[9] = {40, 160, 280, 40, 160, 280, 40, 160, 280};
    static const int16_t probeY[9] = {150, 150, 150, 180, 180, 180, 210, 210, 210};
    uint16_t base[9];
    for (int i = 0; i < 9; i++) base[i] = d.pixel(probeX[i], probeY[i]);
    auto refSnap = d.snapshot();

    // B5 (4x4, nm per pixel, 2NR reciprocal): the one surviving block fill.
    setLightBlockMode3D(4, 4, true, false, true);
    d.render();
    for (int i = 0; i < 9; i++) {
      uint16_t p = d.pixel(probeX[i], probeY[i]);
      CHECK(std::abs(red5(p) - red5(base[i])) <= 2);
      CHECK(std::abs(blue5(p) - blue5(base[i])) <= 2);
      CHECK(std::abs(green6(p) - green6(base[i])) <= 1);
    }

    // The retired configs (2x2, 3x3, B3, B4) collapse to the per-pixel
    // reference (blkMode 0): their frames must equal the reference exactly.
    static const int retired[4][5] = {{2, 2, 0, 0, 0}, {3, 3, 1, 0, 0},
                                      {4, 4, 1, 0, 0}, {4, 4, 1, 1, 0}};
    for (int i = 0; i < 4; i++) {
      setLightBlockMode3D(retired[i][0], retired[i][1], retired[i][2] != 0,
                          retired[i][3] != 0, retired[i][4] != 0);
      d.render();
      CHECK(d.snapshot() == refSnap);
    }
    setLightBlockMode3D(1, 1, false);
    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}

// Apex/skew-class parity guard for the B5 head-span clamp (fillBlock4x4PosNr2):
// the head fill must never paint past the row's true right edge px1[r]. The
// overshoot window is narrow (near-apex rows with px0 % 4 in {1,2} inside a
// 4-aligned band); instrumented runs over the B5 plane scene, the dragon walk
// and this fixture show zero overshoot events on current geometry — the clamp
// is hardening for future/skewed meshes, and this fixture pins the class.
TEST_CASE("engine3d: B5 head spans stay inside the row span on apex/skew geometry", "[engine3d][shading]") {
    std::filesystem::path root = makeSdRoot("shading_skew");
    writeSdFile(root, "models/skewTri.obj",
        "vn 0 0 -1\n"
        "v 0.000 30.500 -0.000\n"
        "v -7.000 -10 -0.000\n"
        "v 7.000 -10 -0.000\n"
        "v 1.443 30.500 -0.050\n"
        "v -5.557 -10 -0.050\n"
        "v 8.443 -10 -0.050\n"
        "v 2.886 30.500 -0.100\n"
        "v -4.114 -10 -0.100\n"
        "v 9.886 -10 -0.100\n"
        "v 4.329 30.500 -0.150\n"
        "v -2.671 -10 -0.150\n"
        "v 11.329 -10 -0.150\n"
        "v 5.772 30.500 -0.200\n"
        "v -1.228 -10 -0.200\n"
        "v 12.772 -10 -0.200\n"
        "v 7.215 30.500 -0.250\n"
        "v 0.215 -10 -0.250\n"
        "v 14.215 -10 -0.250\n"
        "v 8.658 30.500 -0.300\n"
        "v 1.658 -10 -0.300\n"
        "v 15.658 -10 -0.300\n"
        "v 10.101 30.500 -0.350\n"
        "v 3.101 -10 -0.350\n"
        "v 17.101 -10 -0.350\n"
        "v 0.000 30.650 -0.400\n"
        "v -7.000 -10 -0.400\n"
        "v 7.000 -10 -0.400\n"
        "v 1.443 30.650 -0.450\n"
        "v -5.557 -10 -0.450\n"
        "v 8.443 -10 -0.450\n"
        "v 2.886 30.650 -0.500\n"
        "v -4.114 -10 -0.500\n"
        "v 9.886 -10 -0.500\n"
        "v 4.329 30.650 -0.550\n"
        "v -2.671 -10 -0.550\n"
        "v 11.329 -10 -0.550\n"
        "v 5.772 30.650 -0.600\n"
        "v -1.228 -10 -0.600\n"
        "v 12.772 -10 -0.600\n"
        "v 7.215 30.650 -0.650\n"
        "v 0.215 -10 -0.650\n"
        "v 14.215 -10 -0.650\n"
        "v 8.658 30.650 -0.700\n"
        "v 1.658 -10 -0.700\n"
        "v 15.658 -10 -0.700\n"
        "v 10.101 30.650 -0.750\n"
        "v 3.101 -10 -0.750\n"
        "v 17.101 -10 -0.750\n"
        "v 0.000 30.800 -0.800\n"
        "v -7.000 -10 -0.800\n"
        "v 7.000 -10 -0.800\n"
        "v 1.443 30.800 -0.850\n"
        "v -5.557 -10 -0.850\n"
        "v 8.443 -10 -0.850\n"
        "v 2.886 30.800 -0.900\n"
        "v -4.114 -10 -0.900\n"
        "v 9.886 -10 -0.900\n"
        "v 4.329 30.800 -0.950\n"
        "v -2.671 -10 -0.950\n"
        "v 11.329 -10 -0.950\n"
        "v 5.772 30.800 -1.000\n"
        "v -1.228 -10 -1.000\n"
        "v 12.772 -10 -1.000\n"
        "v 7.215 30.800 -1.050\n"
        "v 0.215 -10 -1.050\n"
        "v 14.215 -10 -1.050\n"
        "v 8.658 30.800 -1.100\n"
        "v 1.658 -10 -1.100\n"
        "v 15.658 -10 -1.100\n"
        "v 10.101 30.800 -1.150\n"
        "v 3.101 -10 -1.150\n"
        "v 17.101 -10 -1.150\n"
        "v 0.000 30.950 -1.200\n"
        "v -7.000 -10 -1.200\n"
        "v 7.000 -10 -1.200\n"
        "v 1.443 30.950 -1.250\n"
        "v -5.557 -10 -1.250\n"
        "v 8.443 -10 -1.250\n"
        "v 2.886 30.950 -1.300\n"
        "v -4.114 -10 -1.300\n"
        "v 9.886 -10 -1.300\n"
        "v 4.329 30.950 -1.350\n"
        "v -2.671 -10 -1.350\n"
        "v 11.329 -10 -1.350\n"
        "v 5.772 30.950 -1.400\n"
        "v -1.228 -10 -1.400\n"
        "v 12.772 -10 -1.400\n"
        "v 7.215 30.950 -1.450\n"
        "v 0.215 -10 -1.450\n"
        "v 14.215 -10 -1.450\n"
        "v 8.658 30.950 -1.500\n"
        "v 1.658 -10 -1.500\n"
        "v 15.658 -10 -1.500\n"
        "v 10.101 30.950 -1.550\n"
        "v 3.101 -10 -1.550\n"
        "v 17.101 -10 -1.550\n"
        "v 0.000 31.100 -1.600\n"
        "v -7.000 -10 -1.600\n"
        "v 7.000 -10 -1.600\n"
        "v 1.443 31.100 -1.650\n"
        "v -5.557 -10 -1.650\n"
        "v 8.443 -10 -1.650\n"
        "v 2.886 31.100 -1.700\n"
        "v -4.114 -10 -1.700\n"
        "v 9.886 -10 -1.700\n"
        "v 4.329 31.100 -1.750\n"
        "v -2.671 -10 -1.750\n"
        "v 11.329 -10 -1.750\n"
        "v 5.772 31.100 -1.800\n"
        "v -1.228 -10 -1.800\n"
        "v 12.772 -10 -1.800\n"
        "v 7.215 31.100 -1.850\n"
        "v 0.215 -10 -1.850\n"
        "v 14.215 -10 -1.850\n"
        "v 8.658 31.100 -1.900\n"
        "v 1.658 -10 -1.900\n"
        "v 15.658 -10 -1.900\n"
        "v 10.101 31.100 -1.950\n"
        "v 3.101 -10 -1.950\n"
        "v 17.101 -10 -1.950\n"
        "v 0.000 28.600 -2.000\n"
        "v -7.000 -10 -2.000\n"
        "v 7.000 -10 -2.000\n"
        "v 1.443 28.600 -2.050\n"
        "v -5.557 -10 -2.050\n"
        "v 8.443 -10 -2.050\n"
        "v 2.886 28.600 -2.100\n"
        "v -4.114 -10 -2.100\n"
        "v 9.886 -10 -2.100\n"
        "v 4.329 28.600 -2.150\n"
        "v -2.671 -10 -2.150\n"
        "v 11.329 -10 -2.150\n"
        "v 5.772 28.600 -2.200\n"
        "v -1.228 -10 -2.200\n"
        "v 12.772 -10 -2.200\n"
        "v 7.215 28.600 -2.250\n"
        "v 0.215 -10 -2.250\n"
        "v 14.215 -10 -2.250\n"
        "v 8.658 28.600 -2.300\n"
        "v 1.658 -10 -2.300\n"
        "v 15.658 -10 -2.300\n"
        "v 10.101 28.600 -2.350\n"
        "v 3.101 -10 -2.350\n"
        "v 17.101 -10 -2.350\n"
        "v 0.000 28.750 -2.400\n"
        "v -7.000 -10 -2.400\n"
        "v 7.000 -10 -2.400\n"
        "v 1.443 28.750 -2.450\n"
        "v -5.557 -10 -2.450\n"
        "v 8.443 -10 -2.450\n"
        "v 2.886 28.750 -2.500\n"
        "v -4.114 -10 -2.500\n"
        "v 9.886 -10 -2.500\n"
        "v 4.329 28.750 -2.550\n"
        "v -2.671 -10 -2.550\n"
        "v 11.329 -10 -2.550\n"
        "v 5.772 28.750 -2.600\n"
        "v -1.228 -10 -2.600\n"
        "v 12.772 -10 -2.600\n"
        "v 7.215 28.750 -2.650\n"
        "v 0.215 -10 -2.650\n"
        "v 14.215 -10 -2.650\n"
        "v 8.658 28.750 -2.700\n"
        "v 1.658 -10 -2.700\n"
        "v 15.658 -10 -2.700\n"
        "v 10.101 28.750 -2.750\n"
        "v 3.101 -10 -2.750\n"
        "v 17.101 -10 -2.750\n"
        "v 0.000 28.900 -2.800\n"
        "v -7.000 -10 -2.800\n"
        "v 7.000 -10 -2.800\n"
        "v 1.443 28.900 -2.850\n"
        "v -5.557 -10 -2.850\n"
        "v 8.443 -10 -2.850\n"
        "v 2.886 28.900 -2.900\n"
        "v -4.114 -10 -2.900\n"
        "v 9.886 -10 -2.900\n"
        "v 4.329 28.900 -2.950\n"
        "v -2.671 -10 -2.950\n"
        "v 11.329 -10 -2.950\n"
        "v 5.772 28.900 -3.000\n"
        "v -1.228 -10 -3.000\n"
        "v 12.772 -10 -3.000\n"
        "v 7.215 28.900 -3.050\n"
        "v 0.215 -10 -3.050\n"
        "v 14.215 -10 -3.050\n"
        "v 8.658 28.900 -3.100\n"
        "v 1.658 -10 -3.100\n"
        "v 15.658 -10 -3.100\n"
        "v 10.101 28.900 -3.150\n"
        "v 3.101 -10 -3.150\n"
        "v 17.101 -10 -3.150\n"
        "v 0.000 29.050 -3.200\n"
        "v -7.000 -10 -3.200\n"
        "v 7.000 -10 -3.200\n"
        "v 1.443 29.050 -3.250\n"
        "v -5.557 -10 -3.250\n"
        "v 8.443 -10 -3.250\n"
        "v 2.886 29.050 -3.300\n"
        "v -4.114 -10 -3.300\n"
        "v 9.886 -10 -3.300\n"
        "v 4.329 29.050 -3.350\n"
        "v -2.671 -10 -3.350\n"
        "v 11.329 -10 -3.350\n"
        "v 5.772 29.050 -3.400\n"
        "v -1.228 -10 -3.400\n"
        "v 12.772 -10 -3.400\n"
        "v 7.215 29.050 -3.450\n"
        "v 0.215 -10 -3.450\n"
        "v 14.215 -10 -3.450\n"
        "v 8.658 29.050 -3.500\n"
        "v 1.658 -10 -3.500\n"
        "v 15.658 -10 -3.500\n"
        "v 10.101 29.050 -3.550\n"
        "v 3.101 -10 -3.550\n"
        "v 17.101 -10 -3.550\n"
        "f 1//1 3//1 2//1\n"
        "f 4//1 6//1 5//1\n"
        "f 7//1 9//1 8//1\n"
        "f 10//1 12//1 11//1\n"
        "f 13//1 15//1 14//1\n"
        "f 16//1 18//1 17//1\n"
        "f 19//1 21//1 20//1\n"
        "f 22//1 24//1 23//1\n"
        "f 25//1 27//1 26//1\n"
        "f 28//1 30//1 29//1\n"
        "f 31//1 33//1 32//1\n"
        "f 34//1 36//1 35//1\n"
        "f 37//1 39//1 38//1\n"
        "f 40//1 42//1 41//1\n"
        "f 43//1 45//1 44//1\n"
        "f 46//1 48//1 47//1\n"
        "f 49//1 51//1 50//1\n"
        "f 52//1 54//1 53//1\n"
        "f 55//1 57//1 56//1\n"
        "f 58//1 60//1 59//1\n"
        "f 61//1 63//1 62//1\n"
        "f 64//1 66//1 65//1\n"
        "f 67//1 69//1 68//1\n"
        "f 70//1 72//1 71//1\n"
        "f 73//1 75//1 74//1\n"
        "f 76//1 78//1 77//1\n"
        "f 79//1 81//1 80//1\n"
        "f 82//1 84//1 83//1\n"
        "f 85//1 87//1 86//1\n"
        "f 88//1 90//1 89//1\n"
        "f 91//1 93//1 92//1\n"
        "f 94//1 96//1 95//1\n"
        "f 97//1 99//1 98//1\n"
        "f 100//1 102//1 101//1\n"
        "f 103//1 105//1 104//1\n"
        "f 106//1 108//1 107//1\n"
        "f 109//1 111//1 110//1\n"
        "f 112//1 114//1 113//1\n"
        "f 115//1 117//1 116//1\n"
        "f 118//1 120//1 119//1\n"
        "f 121//1 123//1 122//1\n"
        "f 124//1 126//1 125//1\n"
        "f 127//1 129//1 128//1\n"
        "f 130//1 132//1 131//1\n"
        "f 133//1 135//1 134//1\n"
        "f 136//1 138//1 137//1\n"
        "f 139//1 141//1 140//1\n"
        "f 142//1 144//1 143//1\n"
        "f 145//1 147//1 146//1\n"
        "f 148//1 150//1 149//1\n"
        "f 151//1 153//1 152//1\n"
        "f 154//1 156//1 155//1\n"
        "f 157//1 159//1 158//1\n"
        "f 160//1 162//1 161//1\n"
        "f 163//1 165//1 164//1\n"
        "f 166//1 168//1 167//1\n"
        "f 169//1 171//1 170//1\n"
        "f 172//1 174//1 173//1\n"
        "f 175//1 177//1 176//1\n"
        "f 178//1 180//1 179//1\n"
        "f 181//1 183//1 182//1\n"
        "f 184//1 186//1 185//1\n"
        "f 187//1 189//1 188//1\n"
        "f 190//1 192//1 191//1\n"
        "f 193//1 195//1 194//1\n"
        "f 196//1 198//1 197//1\n"
        "f 199//1 201//1 200//1\n"
        "f 202//1 204//1 203//1\n"
        "f 205//1 207//1 206//1\n"
        "f 208//1 210//1 209//1\n"
        "f 211//1 213//1 212//1\n"
        "f 214//1 216//1 215//1\n"
        "");

    resetWorld3D();
    int16_t mesh = loadMesh3D(String("/models/skewTri.obj"));
    REQUIRE(mesh >= 0);
    int16_t ent = createEntity3D(mesh);
    REQUIRE(ent >= 0);
    int16_t light = createLight3D(255, 255, 255, 0, 20, -60, 300, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);

    setShadingMode3D(SHADING3D_PERPIXEL);
    Display3D d;
    d.render();
    REQUIRE(d.litPixels() > 800);
    auto refSnap = d.snapshot();

    setLightBlockMode3D(4, 4, true, false, true);
    d.render();
    auto b5Snap = d.snapshot();
    int bad = 0;
    for (size_t i = 0; i < refSnap.size(); i++) {
        uint16_t p = b5Snap[i], b = refSnap[i];
        if (std::abs(red5(p) - red5(b)) > 2 || std::abs(blue5(p) - blue5(b)) > 2 ||
            std::abs(green6(p) - green6(b)) > 1) bad++;
    }
    CHECK(bad == 0);

    setLightBlockMode3D(1, 1, false);
    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}

TEST_CASE("engine3d: normal filter flag switches the nm sampler", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("nm_filter");

    setMeshNormalTexture3D(fx.mesh, fx.tiltTex);
    int16_t dir = createLight3D(120, 80, 40, 0, 0, -40, 0, LIGHT3D_TYPE_DIRECTIONAL);
    REQUIRE(dir >= 0);
    setLightDirection3D(dir, 0.0f, 0.6f, 0.8f);
    setShadingMode3D(SHADING3D_PERPIXEL);
    Display3D d;

    // Default is bilinear: the first frame is the reference.
    d.render();
    auto bilinear = d.snapshot();

    setWorld3DNormalFilter3D(true);
    d.render();
    auto nearest = d.snapshot();
    CHECK(nearest != bilinear);    // the tilt map's texel-wide half boundary
                                   // blends under bilinear, steps under nearest

    // The flag off again reproduces the default frame exactly.
    setWorld3DNormalFilter3D(false);
    d.render();
    CHECK(d.snapshot() == bilinear);

    // A flat normal map samples the same constant under both filters.
    setMeshNormalTexture3D(fx.mesh, fx.flatTex);
    setWorld3DNormalFilter3D(false);
    d.render();
    auto flatBilinear = d.snapshot();
    setWorld3DNormalFilter3D(true);
    d.render();
    CHECK(d.snapshot() == flatBilinear);

    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}
