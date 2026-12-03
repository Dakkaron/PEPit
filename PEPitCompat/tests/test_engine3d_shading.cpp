/*
 * PEPitCompat — Unit tests: fixed-point shading modes (raster 4/5/6)
 *
 * Covers the SHADING3D_HYBRID / SHADING3D_PERPIXEL / SHADING3D_GRID pipeline:
 * mode selection and fallbacks, the biased normal-map encoding (texel code
 * minus the mid code, unit scales 16/32/16), the fixed-point light model
 * against the float formula ambient + color*ndl*att, the Gouraud light basis
 * of the hybrid mode, the screen-grid sample/blend against the per-pixel
 * reference, and the per-entity shading override.
 *
 * Engine conventions used here (resetWorld3D()): implicit camera entity at
 * (0,0,-100) with identity basis, so view position = world - camPos, zoom 1,
 * near 1, far 5000, 50% grey ambient, display 320x240,
 * projScale = 240 * 0.8660254.
 *
 * The half-25 cube fixture at the origin has its uv-mapped camera-facing face
 * at world z=-25 (view z 75, view normal -z), projecting to screen
 * x [91,229], y [51,189]; its center is the pixel (160,120). Front-face uv
 * increases along world +x, so the right screen half samples texture u>=32.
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
#include "TFT_eSPI.h"
#include "engine3d.hpp"
#include "test_helpers.h"

using pepit_test::makeSdRoot;
using pepit_test::writeSdFile;

namespace {

constexpr double kProjScaleD = 240.0 * 0.8660254;  // zoom 1, display height 240

class Display3D {
public:
    Display3D() {
        disp.setColorDepth(16);
        disp.createSprite(320, 240);
    }
    ~Display3D() { disp.deleteSprite(); }
    void render() {
        disp.fillSprite(0);
        updateWorld3D(&disp);
        drawWorld3D(&disp);
    }
    uint16_t pixel(int x, int y) {
        return __builtin_bswap16(reinterpret_cast<uint16_t*>(disp.getPointer())[y * 320 + x]);
    }
    int litPixels() {
        const uint16_t* fb = reinterpret_cast<const uint16_t*>(disp.getPointer());
        int n = 0;
        for (int i = 0; i < 320 * 240; i++) if (fb[i]) n++;
        return n;
    }
    std::vector<uint16_t> snapshot() {
        std::vector<uint16_t> fb;
        fb.reserve(320 * 240);
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 320; x++) fb.push_back(pixel(x, y));
        return fb;
    }
private:
    TFT_eSprite disp = TFT_eSprite(&tft);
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

// Flat normal (0, 0, +1): mid codes R=15, G=31, B=31.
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

TEST_CASE("engine3d: hybrid and per-pixel shading fall back to vertex without a matching normal map", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("fallback");

    // Wrong dimensions: the setter must refuse the map.
    setMeshNormalTexture3D(fx.mesh, fx.badTex);

    int16_t light = createLight3D(130, 80, 30, 0, 0, -40, 100, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);

    Display3D d;
    setShadingMode3D(SHADING3D_VERTEX);
    d.render();
    auto vertex = d.snapshot();

    setShadingMode3D(SHADING3D_HYBRID);
    d.render();
    CHECK(d.snapshot() == vertex);          // no normal map: stays on the vertex path

    setShadingMode3D(SHADING3D_PERPIXEL);
    d.render();
    auto perPixel = d.snapshot();
    CHECK(perPixel != vertex);              // per-pixel needs no map: it renders differently

    // A correctly sized map now loads, and hybrid becomes its own path.
    setMeshNormalTexture3D(fx.mesh, fx.flatTex);
    setShadingMode3D(SHADING3D_HYBRID);
    d.render();
    CHECK(d.snapshot() != vertex);
    CHECK(d.snapshot() != perPixel);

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

TEST_CASE("engine3d: hybrid shading reads the per-texel normal map", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("hybrid_tilt");

    setMeshNormalTexture3D(fx.mesh, fx.tiltTex);

    // Directional beam (0, 0.6, 0.8): constant attenuation and flat-normal ndl,
    // so every difference across the face comes from the normal map. This
    // face's uv runs along view -y, so the map's halves are the upper and
    // lower screen halves, and the tilt axis is the uv tangent T = -y:
    // upper half n = N - 0.75T -> ndl 0.35, lower half n = N + 0.75T -> 1.25.
    int16_t dir = createLight3D(120, 80, 40, 0, 0, -40, 0, LIGHT3D_TYPE_DIRECTIONAL);
    REQUIRE(dir >= 0);
    setLightDirection3D(dir, 0.0f, 0.6f, 0.8f);

    int dimR = wantR5(128 + (int)(120 * 0.35 + 0.5));   // 170 -> 20
    int litR = wantR5(128 + 120);                       // ndl clamps at 1 -> 248 -> 31

    setShadingMode3D(SHADING3D_HYBRID);
    Display3D d;
    d.render();
    // Gouraud basis: the per-texel map still drives the response, but the
    // light term is interpolated from the face corners, so each screen half
    // sits between the flat-normal extremes instead of matching them.
    int upper = red5(d.pixel(160, 70)), lower = red5(d.pixel(160, 170));
    CHECK(upper >= dimR);                // blended toward the lit corner
    CHECK(upper < litR);                 // ... but not fully lit
    CHECK(lower >= 29);                  // ndl 1.25 clamps at 1
    CHECK(lower > upper);
    // The blend must be smooth: monotone along the tilt axis.
    int prev = red5(d.pixel(160, 50));
    for (int y = 56; y <= 190; y += 6) {
        int cur = red5(d.pixel(160, y));
        CHECK(cur >= prev);
        prev = cur;
    }

    // The per-pixel path reads the same map with the same asymmetry.
    setShadingMode3D(SHADING3D_PERPIXEL);
    d.render();
    CHECK(std::abs(red5(d.pixel(160, 70)) - dimR) <= 1);
    CHECK(red5(d.pixel(160, 170)) > red5(d.pixel(160, 70)));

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
    // lit (dist 15, att 0.85), a corner 77 units off-axis falls outside the
    // cone and stays at ambient.
    int16_t spot = createLight3D(255, 255, 255, 0, 0, -40, 150, LIGHT3D_TYPE_SPOT);
    REQUIRE(spot >= 0);
    setLightDirection3D(spot, 0, 0, 1);
    setLightCone3D(spot, 10, 15);
    freeLight3D(dir);
    d.render();
    CHECK(std::abs(red5(d.pixel(160, 120)) - wantR5(128 + (int)(255 * 0.85 + 0.5))) <= 2);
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

TEST_CASE("engine3d: hybrid corner terms stay bound to their vertices under y-sort", "[engine3d][shading]") {
    std::filesystem::path root = makeSdRoot("shading_hybrid_perm");
    writeSdFile(root, "gfx/solid64.bmp", makeBmp24(64, 64, solidColor));
    writeSdFile(root, "gfx/flat64.bmp", makeBmp24(64, 64, flatNormal));

    /* One triangle on the z=-25 plane with winding normal -z. Model A lists
     * the vertices out of screen-y order so rasterTriPart3D must swap them;
     * model B is the cyclic permutation of the same triangle (same winding,
     * same vertex-to-uv pairs) already in y order. If the hybrid corner terms
     * travel with their vertices the two renders are identical. */
    const char* OBJ_A =
        "v 25 25 -25\nv 25 -25 -25\nv -25 -5 -25\n"
        "vt 0 0\nvt 1 0\nvt 1 1\n"
        "f 1/1/1 2/2/1 3/3/1\n";
    const char* OBJ_B =
        "v 25 -25 -25\nv -25 -5 -25\nv 25 25 -25\n"
        "vt 1 0\nvt 1 1\nvt 0 0\n"
        "f 1/1/1 2/2/1 3/3/1\n";

    writeSdFile(root, "models/a.obj", OBJ_A);
    writeSdFile(root, "models/b.obj", OBJ_B);

    int16_t light = createLight3D(200, 60, 40, 0, 0, -40, 100, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);
    setShadingMode3D(SHADING3D_HYBRID);

    Display3D d;
    resetWorld3D();
    int16_t meshA = loadMesh3D(String("/models/a.obj"));
    int16_t texA = loadTexture3D(String("/gfx/solid64.bmp"));
    int16_t mapA = loadTexture3D(String("/gfx/flat64.bmp"));
    REQUIRE(meshA >= 0); REQUIRE(texA >= 0); REQUIRE(mapA >= 0);
    setMeshTexture3D(meshA, texA);
    setMeshNormalTexture3D(meshA, mapA);
    int16_t entA = createEntity3D(meshA);
    REQUIRE(entA >= 0);
    d.render();
    auto snapA = d.snapshot();
    CHECK(d.litPixels() > 4000);

    resetWorld3D();
    int16_t meshB = loadMesh3D(String("/models/b.obj"));
    int16_t texB = loadTexture3D(String("/gfx/solid64.bmp"));
    int16_t mapB = loadTexture3D(String("/gfx/flat64.bmp"));
    REQUIRE(meshB >= 0); REQUIRE(texB >= 0); REQUIRE(mapB >= 0);
    setMeshTexture3D(meshB, texB);
    setMeshNormalTexture3D(meshB, mapB);
    int16_t entB = createEntity3D(meshB);
    REQUIRE(entB >= 0);
    d.render();
    auto snapB = d.snapshot();

    int maxDev = 0, mismatch = 0;
    for (int i = 0; i < 320 * 240; i++) {
        if (snapA[i] == snapB[i]) continue;
        mismatch++;
        int dev = std::abs(red5(snapA[i]) - red5(snapB[i]));
        if (dev > maxDev) maxDev = dev;
    }
    CHECK(maxDev <= 1);
    CHECK(mismatch == 0);

    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}

TEST_CASE("engine3d: shading grid API range and getter", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("grid_api");
    CHECK(getShadingGridSize3D() == 5);
    setShadingGridSize3D(8);
    CHECK(getShadingGridSize3D() == 8);
    setShadingGridSize3D(2);   // below the minimum: refused
    CHECK(getShadingGridSize3D() == 8);
    setShadingGridSize3D(64);  // above the maximum: refused
    CHECK(getShadingGridSize3D() == 8);
    setShadingGridSize3D(1);   // degenerate cell size: refused
    CHECK(getShadingGridSize3D() == 8);
    setShadingGridSize3D(5);
    setShadingGridSize3D(3);
    CHECK(getShadingGridSize3D() == 3);
    setShadingGridSize3D(32);
    CHECK(getShadingGridSize3D() == 32);
    setShadingGridSize3D(5);
}

TEST_CASE("engine3d: grid shading approximates per-pixel lighting", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("grid_parity");

    int16_t light = createLight3D(200, 200, 200, 0, 0, -40, 100, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);

    setShadingMode3D(SHADING3D_PERPIXEL);
    Display3D d;
    d.render();
    auto perPixel = d.snapshot();

    setShadingMode3D(SHADING3D_VERTEX);
    d.render();
    auto vertex = d.snapshot();

    // Fine grid: every pixel has its own sample, so it must reproduce the
    // per-pixel path up to the Q4 sample quantisation.
    setShadingGridSize3D(3);
    setShadingMode3D(SHADING3D_GRID);
    d.render();
    auto fine = d.snapshot();
    CHECK(fine != vertex);
    int maxDev = 0, mismatch = 0;
    for (int y = 60; y <= 180; y += 5) {
        for (int x = 100; x <= 220; x += 5) {
            int dev = std::abs(red5(fine[y * 320 + x]) - red5(perPixel[y * 320 + x]));
            if (dev > 0) mismatch++;
            if (dev > maxDev) maxDev = dev;
        }
    }
    CHECK(maxDev <= 2);
    // The chunked grid kernel blends with window-truncating mulshifts (the PIE
    // semantics the device also uses), mode 5 rounds: a wide ±1 quantum drift
    // is expected, magnitude is what must stay bounded.
    CHECK(mismatch <= 400);

    // Coarse grid: still close to per-pixel in the lit face's interior, and
    // the cell blend keeps the light continuous across cell borders.
    setShadingGridSize3D(16);
    d.render();
    auto coarse = d.snapshot();
    maxDev = 0;
    for (int y = 90; y <= 150; y += 5) {
        for (int x = 120; x <= 200; x += 5) {
            int dev = std::abs(red5(coarse[y * 320 + x]) - red5(perPixel[y * 320 + x]));
            if (dev > maxDev) maxDev = dev;
        }
    }
    CHECK(maxDev <= 5);

    int breaks = 0;
    for (int y = 90; y <= 150; y++)
        for (int x = 120; x <= 199; x++) {
            int a = red5(coarse[y * 320 + x]), b = red5(coarse[y * 320 + x + 1]);
            if (std::abs(a - b) > 1) breaks++;
        }
    CHECK(breaks == 0);

    // A grid-shaded frame is stable: the same scene renders identically.
    d.render();
    CHECK(d.snapshot() == coarse);

    setShadingMode3D(SHADING3D_VERTEX);
    setShadingGridSize3D(5);
    resetWorld3D();
}

TEST_CASE("engine3d: grid shading works on lit planes", "[engine3d][shading]") {
    std::filesystem::path root = makeSdRoot("shading_grid_plane");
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
    auto perPixel = d.snapshot();
    CHECK(d.litPixels() > 18000);

    // Same ground below the light as the per-pixel plane test: view offset
    // (0,80,-3.9), dist 80.1, att 0.466, ndl 0.999 -> light 247 red/blue.
    double dist = std::sqrt(80.0 * 80.0 + 3.9 * 3.9);
    int light8 = (int)(128.0 + 255.0 * (80.0 / dist) * (1.0 - dist / 150.0) + 0.5);

    setShadingGridSize3D(4);
    setShadingMode3D(SHADING3D_GRID);
    d.render();
    auto grid = d.snapshot();
    CHECK(grid != perPixel);
    uint16_t px = d.pixel(160, 180);
    CHECK(std::abs(red5(px) - wantR5(light8)) <= 2);
    CHECK(blue5(px) == red5(px));
    CHECK(std::abs(green6(px) - wantG6(128)) <= 1);

    // The 4px grid covers the whole ground smoothly: adjacent pixels never
    // jump more than one 5-bit step across cell borders in the central area.
    int breaks = 0;
    for (int y = 170; y <= 190; y++)
        for (int x = 140; x <= 179; x++) {
            int a = red5(d.pixel(x, y)), b = red5(d.pixel(x + 1, y));
            if (std::abs(a - b) > 1) breaks++;
        }
    CHECK(breaks == 0);

    setShadingMode3D(SHADING3D_VERTEX);
    setShadingGridSize3D(5);
    resetWorld3D();
}

TEST_CASE("engine3d: grid shading samples pre-normal-map and applies the map per pixel", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("grid_prenormal");

    /* Directional beam, same as the hybrid tilt test: the light vector is
     * position-independent, so a vector-field grid must reproduce the per-pixel
     * path exactly up to sample quantisation - every difference across the
     * face comes from the per-pixel map, which the grid may not bake into its
     * coarse samples. Baking the tilt would stair-case the half boundary. */
    setMeshNormalTexture3D(fx.mesh, fx.tiltTex);
    int16_t dir = createLight3D(120, 80, 40, 0, 0, -40, 0, LIGHT3D_TYPE_DIRECTIONAL);
    REQUIRE(dir >= 0);
    setLightDirection3D(dir, 0.0f, 0.6f, 0.8f);

    setShadingMode3D(SHADING3D_PERPIXEL);
    Display3D d;
    d.render();
    auto perPixel = d.snapshot();

    setShadingGridSize3D(8);
    setShadingMode3D(SHADING3D_GRID);
    d.render();
    auto grid = d.snapshot();

    int maxDev = 0;
    for (int y = 55; y <= 185; y += 4)
        for (int x = 100; x <= 220; x += 4) {
            int dev = std::abs(red5(grid[y * 320 + x]) - red5(perPixel[y * 320 + x]));
            if (dev > maxDev) maxDev = dev;
        }
    CHECK(maxDev <= 2);

    // The tilt response must still be present in grid mode (map read per
    // pixel), not averaged away: lower screen half is clearly brighter.
    CHECK(red5(grid[170 * 320 + 160]) - red5(grid[70 * 320 + 160]) >= 5);

    setShadingMode3D(SHADING3D_VERTEX);
    setShadingGridSize3D(5);
    resetWorld3D();
}

TEST_CASE("engine3d: grid shading falls back to uniform ambient when no light reaches", "[engine3d][shading]") {
    CubeFixture fx = makeCubeFixture("grid_farlight");

    // Beyond every quad's reach: the quad light masks are empty, the grid is
    // never filled, and the raster lands on the uniform-ambient path.
    int16_t light = createLight3D(200, 100, 40, 0, 0, -400, 80, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);

    setShadingGridSize3D(4);
    setShadingMode3D(SHADING3D_GRID);
    Display3D d;
    d.render();
    uint16_t px = d.pixel(160, 120);
    CHECK(std::abs(red5(px) - wantR5(128)) <= 1);
    CHECK(std::abs(green6(px) - wantG6(128)) <= 1);
    CHECK(std::abs(blue5(px) - wantB5(128)) <= 1);

    setShadingMode3D(SHADING3D_VERTEX);
    setShadingGridSize3D(5);
    resetWorld3D();
}
