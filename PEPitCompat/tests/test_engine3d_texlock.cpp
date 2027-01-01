/*
 * PEPitCompat — engine3d texture-lock regression tests.
 *
 * Guards the perspective-correct texture path against the slide/skew class of
 * bugs: a textured face must keep its texels locked to the geometry as the
 * camera rotates, including when a vertex sits above the viewport. Each test
 * compares the rendered frame against a double-precision perspective-correct
 * reference sampled at the pixel center (the ideal), or against the scanline
 * path for the block-walker A/B.
 */

#include "catch_amalgamated.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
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

class Lock3D {
public:
    Lock3D() { initSDLBuffer(); }
    void render() { updateWorld3D(); drawWorld3D(); }
    uint16_t pixel(int x, int y) {
        return __builtin_bswap16(sdl_tft_buffer[y * 320 + x]);
    }
    std::vector<uint16_t> snapshot() {
        std::vector<uint16_t> fb;
        fb.reserve(320 * 240);
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 320; x++) fb.push_back(pixel(x, y));
        return fb;
    }
};

// 24-bit uncompressed BMP, bottom-up rows (device format).
std::string makeBmp24L(int w, int h, void (*color)(int, int, uint8_t*, uint8_t*, uint8_t*)) {
    uint32_t rowSize = (w * 3 + 3) & ~3u;
    uint32_t imageSize = rowSize * h;
    std::string out(54, 0);
    auto put32 = [&out](size_t off, uint32_t v) {
        for (int i = 0; i < 4; i++) out[off + i] = char((v >> (8 * i)) & 0xFF);
    };
    auto put16 = [&out](size_t off, uint16_t v) {
        out[off] = char(v & 0xFF);
        out[off + 1] = char((v >> 8) & 0xFF);
    };
    out[0] = 'B'; out[1] = 'M';
    put32(2, 54 + imageSize);
    put32(10, 54);
    put32(14, 40);
    put32(18, w);
    put32(22, (uint32_t)h);
    put16(26, 1);
    put16(28, 24);
    put32(30, 0);
    put32(34, imageSize);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t r, g, b;
            color(x, h - 1 - y, &r, &g, &b);
            out += char(b);
            out += char(g);
            out += char(r);
        }
        out.append(rowSize - w * 3, 0);
    }
    return out;
}

// Unique texel: (i,j) -> r5=2i, g6=32, b5=2j. White/neutral light keeps each
// axis injective after the 565 scale, so a rendered pixel decodes to its texel.
void gridColorL(int x, int y, uint8_t* r, uint8_t* g, uint8_t* b) {
    *r = (uint8_t)(16 * x);
    *g = 128;
    *b = (uint8_t)(16 * y);
}

// decodeLut[axis][encoded channel] -> texel index, or -1. BMP rows load
// bottom-up, so the b5 channel of buffer row yy encodes source j = 15-yy.
void buildDecodeLutsL(int decodeLut[2][32]) {
    for (int k = 0; k < 32; k++) { decodeLut[0][k] = -1; decodeLut[1][k] = -1; }
    for (int i = 0; i < 16; i++) {
        int r5 = (2 * i * 31) >> 5;
        if (decodeLut[0][r5] < 0) decodeLut[0][r5] = i;
        int b5 = (2 * i * 31) >> 5;
        if (decodeLut[1][b5] < 0) decodeLut[1][b5] = 15 - i;
    }
}

struct RefTriL {
    double x[3], y[3];        // Q8 screen
    double ru[3], rv[3], rz[3];
};

bool baryInsideL(const RefTriL& t, double px, double py, double margin,
                 double* b0, double* b1, double* b2) {
    double ax = t.x[0] / 256.0, ay = t.y[0] / 256.0;
    double bx = t.x[1] / 256.0, by = t.y[1] / 256.0;
    double cx = t.x[2] / 256.0, cy = t.y[2] / 256.0;
    double d = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (fabs(d) < 1e-9) return false;
    double s = (d > 0.0) ? 1.0 : -1.0;
    double w0 = ((bx - px) * (cy - py) - (by - py) * (cx - px)) / d;
    double w1 = ((px - ax) * (cy - ay) - (py - ay) * (cx - ax)) / d;
    double w2 = 1.0 - w0 - w1;
    auto edgeSD = [&](double x1, double y1, double x2, double y2) {
        double ex = x2 - x1, ey = y2 - y1;
        return s * (ex * (py - y1) - ey * (px - x1)) / sqrt(ex * ex + ey * ey);
    };
    if (edgeSD(ax, ay, bx, by) < margin) return false;
    if (edgeSD(bx, by, cx, cy) < margin) return false;
    if (edgeSD(cx, cy, ax, ay) < margin) return false;
    *b0 = w0; *b1 = w1; *b2 = w2;
    return true;
}

// Ideal texel at the pixel center, engine quantization included.
bool refTexelL(const RefTriL& t, int px, int py, int tw, int th, int* tx, int* ty) {
    double b0, b1, b2;
    if (!baryInsideL(t, px + 0.5, py + 0.5, 1.25, &b0, &b1, &b2)) return false;
    double ru = b0 * t.ru[0] + b1 * t.ru[1] + b2 * t.ru[2];
    double rv = b0 * t.rv[0] + b1 * t.rv[1] + b2 * t.rv[2];
    double rz = b0 * t.rz[0] + b1 * t.rz[1] + b2 * t.rz[2];
    int32_t uu = (int32_t)(ru / rz), vv = (int32_t)(rv / rz);
    int32_t rx = (uu * tw) >> 16, ry = (vv * th) >> 16;
    if (tw == th && (tw & (tw - 1)) == 0) { rx &= tw - 1; ry &= th - 1; }
    else { rx %= tw; if (rx < 0) rx += tw; ry %= th; if (ry < 0) ry += th; }
    *tx = rx; *ty = ry;
    return true;
}

// Reference triangles for entity yaw (deg), entity at (0,0,ez), default camera
// at (0,0,-100), zoom 1: view = R_yaw * local + (0,0,ez+100).
std::vector<RefTriL> buildRefTrisL(float yawDeg, float ez) {
    float yRad = yawDeg * 0.01745329252f;
    double cy = cos((double)yRad), sy = sin((double)yRad);
    double ps = (double)(1.0f * 240.0f * 0.8660254f);
    struct LV { double x, y, z; int u, v; };
    LV lv[4] = {
        { 150,   90, 0, 65536, 65536},
        {-150,   90, 0,     0, 65536},
        {-150,  -90, 0,     0,     0},
        { 150,  -90, 0, 65536,     0},
    };
    int faceIdx[2][3] = {{0, 3, 2}, {0, 2, 1}};
    std::vector<RefTriL> tris(2);
    for (int ti = 0; ti < 2; ti++) {
        RefTriL& t = tris[ti];
        for (int k = 0; k < 3; k++) {
            const LV& p = lv[faceIdx[ti][k]];
            double wx = cy * p.x + sy * p.z;
            double wy = p.y;
            double wz = -sy * p.x + cy * p.z + (double)ez;
            double vx = wx, vy = wy, vz = wz + 100.0;
            double iz = 1.0 / vz;
            t.x[k] = (160.0 + vx * ps * iz) * 256.0;
            t.y[k] = (120.0 - vy * ps * iz) * 256.0;
            t.ru[k] = (double)p.u * iz;
            t.rv[k] = (double)p.v * iz;
            t.rz[k] = iz;
        }
    }
    return tris;
}

// Max abs texel error and mean signed error over every pixel the reference
// covers and the renderer paints.
void measureLockL(Lock3D& d, const std::vector<RefTriL>& tris, int tw, int th,
                  int decodeLut[2][32], double* maxAbs, double* meanAbs) {
    double sum = 0; int n = 0; double mx = 0;
    for (int py = 0; py < 240; py++) {
        for (int px = 0; px < 320; px++) {
            for (const RefTriL& t : tris) {
                int tx, ty;
                if (!refTexelL(t, px, py, tw, th, &tx, &ty)) continue;
                uint16_t c = d.pixel(px, py);
                if (c == 0) continue;
                int i = decodeLut[0][c >> 11], j = decodeLut[1][c & 31];
                if (i < 0 || j < 0) continue;
                int di = fabs(i - tx), dj = fabs(j - ty);
                int e = di > dj ? di : dj;
                if (e > mx) mx = e;
                sum += di + dj; n++;
                break;
            }
        }
    }
    *maxAbs = mx;
    *meanAbs = n ? sum / n : 0.0;
}

// Building-face quad: 300x180 centered on the entity origin, normal -z.
const char* BLDG_OBJL =
    "mtllib bldg.mtl\n"
    "v 150 90 0\nv -150 90 0\nv -150 -90 0\nv 150 -90 0\n"
    "vt 1 1\nvt 0 1\nvt 0 0\nvt 1 0\n"
    "usemtl grid\n"
    "f 1/1 4/4 3/3\nf 1/1 3/3 2/2\n";

void writeGridFixtures(const std::string& name) {
    std::filesystem::path root = makeSdRoot("engine3d_texlock_" + name);
    writeSdFile(root, "models/bldg.obj", BLDG_OBJL);
    writeSdFile(root, "models/bldg.mtl", "newmtl grid\nmap_Kd grid.bmp\n");
    writeSdFile(root, "models/grid.bmp", makeBmp24L(16, 16, gridColorL));
}

}  // namespace

TEST_CASE("engine3d: textured face stays texel-locked while the camera yaws past", "[engine3d]") {
    writeGridFixtures("yaw");
    resetWorld3D();
    ambientLight3D(255, 255, 255);
    int16_t mesh = loadMesh3D(String("/models/bldg.obj"));
    REQUIRE(mesh >= 0);
    int16_t ent = createEntity3D(mesh);
    REQUIRE(ent >= 0);
    positionEntity3D(ent, 0, 0, 200);
    int decodeLut[2][32];
    buildDecodeLutsL(decodeLut);
    Lock3D d;
    // A slide/skew shows up as texel error growing with viewpoint; the ideal
    // reference leaves only nearest-neighbour boundary flips (<= 1 texel).
    for (float yaw : {-25.0f, -10.0f, 0.0f, 10.0f, 25.0f}) {
        rotateEntity3D(ent, 0, yaw, 0);
        d.render();
        std::vector<RefTriL> tris = buildRefTrisL(yaw, 200.0f);
        double maxAbs, meanAbs;
        measureLockL(d, tris, 16, 16, decodeLut, &maxAbs, &meanAbs);
        INFO("yaw " << yaw << " max " << maxAbs << " mean " << meanAbs);
        CHECK(maxAbs <= 1.0);
        CHECK(meanAbs <= 0.1);
    }
    resetWorld3D();
}

TEST_CASE("engine3d: face with its top vertex above the viewport renders unshifted", "[engine3d]") {
    std::filesystem::path root = makeSdRoot("engine3d_texlock_apex");
    // Trapezoid: narrow top pushed off-screen (world y=400 -> screen y<-290),
    // wide bottom on-screen. Constant view z=200, so screen x = 160 + wx*k.
    writeSdFile(root, "models/trap.obj",
        "mtllib trap.mtl\n"
        "v 120 400 0\nv -120 400 0\nv -200 -100 0\nv 200 -100 0\n"
        "vt 0 1\nvt 1 1\nvt 0 0\nvt 1 0\n"
        "usemtl grid\n"
        "f 1/1 4/4 3/3\nf 1/1 3/3 2/2\n");
    writeSdFile(root, "models/trap.mtl", "newmtl grid\nmap_Kd grid.bmp\n");
    writeSdFile(root, "models/grid.bmp", makeBmp24L(16, 16, gridColorL));
    resetWorld3D();
    ambientLight3D(255, 255, 255);
    int16_t mesh = loadMesh3D(String("/models/trap.obj"));
    REQUIRE(mesh >= 0);
    int16_t ent = createEntity3D(mesh);
    REQUIRE(ent >= 0);
    positionEntity3D(ent, 0, 0, 100);
    Lock3D d;
    d.render();
    const double k = (double)(1.0f * 240.0f * 0.8660254f) / 200.0;
    int bad = 0, rows = 0;
    for (int sy = 0; sy < 240; sy++) {
        int rl = -1, rr = -1;
        for (int x = 0; x < 320; x++) if (d.pixel(x, sy)) { if (rl < 0) rl = x; rr = x; }
        if (rl < 0) continue;
        rows++;
        double wy = (120.0 - (sy + 0.5)) / k;
        double al = 160.0 + (-120.0 + 0.16 * (wy - 400.0)) * k;
        double ar = 160.0 + (120.0 - 0.16 * (wy - 400.0)) * k;
        int expL = (int)ceil(al - 0.5); if (expL < 0) expL = 0;
        int expR = (int)floor(ar - 0.5); if (expR > 319) expR = 319;
        if (rl < expL || rl > expL + 1 || rr < expR - 1 || rr > expR) bad++;
    }
    INFO("rows " << rows << " bad " << bad);
    REQUIRE(rows > 100);
    CHECK(bad == 0);
    resetWorld3D();
}

TEST_CASE("engine3d: mode-5 block walker samples the same texels as the scanline path", "[engine3d]") {
    writeGridFixtures("blk");
    resetWorld3D();
    // Far point light: near-parallel rays keep the block-center light sample
    // within a couple of LSB of the per-pixel scanline light, so any larger
    // probe difference would be a texture mismatch, not the light approximation.
    ambientLight3D(120, 120, 120);
    int16_t mesh = loadMesh3D(String("/models/bldg.obj"));
    REQUIRE(mesh >= 0);
    int16_t ent = createEntity3D(mesh);
    REQUIRE(ent >= 0);
    positionEntity3D(ent, 0, 0, 200);
    int16_t light = createLight3D(255, 255, 255, 0, 0, -900, 0, LIGHT3D_TYPE_POINT);
    REQUIRE(light >= 0);
    setShadingMode3D(SHADING3D_PERPIXEL);
    Lock3D d;
    rotateEntity3D(ent, 0, 12.0f, 0);
    setLightBlockMode3D(4, 4, true, false, true);  // device 4x4 block path
    d.render();
    std::vector<uint16_t> fbA = d.snapshot();
    setLightBlockMode3D(0, 0, false, false, false);  // scanline reference
    d.render();
    std::vector<uint16_t> fbB = d.snapshot();
    long litA = 0, litB = 0;
    for (size_t i = 0; i < fbA.size(); i++) { if (fbA[i]) litA++; if (fbB[i]) litB++; }
    CHECK(litA == litB);  // block walker paints the same geometry, drops no rows
    static const int probeX[9] = {100, 160, 220, 100, 160, 220, 100, 160, 220};
    static const int probeY[9] = {90, 90, 90, 120, 120, 120, 150, 150, 150};
    for (int i = 0; i < 9; i++) {
        uint16_t a = fbA[probeY[i] * 320 + probeX[i]];
        uint16_t b = fbB[probeY[i] * 320 + probeX[i]];
        CHECK(std::abs((long)(a >> 11) - (long)(b >> 11)) <= 3);
        CHECK(std::abs((long)((a >> 5) & 63) - (long)((b >> 5) & 63)) <= 3);
        CHECK(std::abs((long)(a & 31) - (long)(b & 31)) <= 3);
    }
    setShadingMode3D(SHADING3D_VERTEX);
    resetWorld3D();
}

TEST_CASE("engine3d: pixel-center rows past a vertex do not extrapolate the edges", "[engine3d]") {
    std::filesystem::path root = makeSdRoot("engine3d_texlock_dragline");
    const double k = (double)(1.0f * 240.0f * 0.8660254f) / 200.0;
    /* Two degenerate screen-space shapes (target spans in Q8): triA's mid vertex
     * leaves its row's pixel center past y1 while the row index still reads as
     * the upper half; triB's bottom edge is 1 Q8 tall over 16 px of width and the
     * last row's pixel center falls below y2. Both used to drag a span from the
     * triangle out to the screen edge (the drag-line artifact). */
    static const int TA[3][2] = {{60, 33000}, {300, 33344}, {20, 33348}};
    static const int TB[3][2] = {{160, 45704}, {168, 46080}, {152, 46081}};
    double wx[6], wy[6];
    for (int i = 0; i < 3; i++) {
        wx[i] = (TA[i][0] - 160) / k; wy[i] = (120.0 - TA[i][1] / 256.0) / k;
        wx[i + 3] = (TB[i][0] - 160) / k; wy[i + 3] = (120.0 - TB[i][1] / 256.0) / k;
    }
    char buf[64];
    std::string obj = "mtllib drag.mtl\n";
    for (int i = 0; i < 6; i++) {
        snprintf(buf, sizeof(buf), "v %.9f %.9f 0\n", wx[i], wy[i]);
        obj += buf;
    }
    obj += "vt 1 1\nvt 0 1\nvt 0 0\nusemtl grid\nf 1/1 2/2 3/3\nf 4/1 5/2 6/3\n";
    writeSdFile(root, "models/drag.obj", obj);
    writeSdFile(root, "models/drag.mtl", "newmtl grid\nmap_Kd grid.bmp\n");
    writeSdFile(root, "models/grid.bmp", makeBmp24L(16, 16, gridColorL));
    resetWorld3D();
    ambientLight3D(255, 255, 255);
    int16_t mesh = loadMesh3D(String("/models/drag.obj"));
    REQUIRE(mesh >= 0);
    int16_t ent = createEntity3D(mesh);
    REQUIRE(ent >= 0);
    positionEntity3D(ent, 0, 0, 100);
    Lock3D d;
    d.render();
    std::vector<RefTriL> tris(2);
    for (int i = 0; i < 3; i++) {
        tris[0].x[i] = (160.0 + wx[i] * k) * 256.0;
        tris[0].y[i] = (120.0 - wy[i] * k) * 256.0;
        tris[1].x[i] = (160.0 + wx[i + 3] * k) * 256.0;
        tris[1].y[i] = (120.0 - wy[i + 3] * k) * 256.0;
    }
    int bad = 0, rows = 0;
    /* Pixel-center span convention in double precision: the row's center-y must
     * lie inside the vertex y-extent and its center-x inside the true edge-x
     * pair at that height, with the engine's half-pixel span bias (px0 ceil,
     * px1 floor). */
    auto covered = [&](const RefTriL& t, double cx, double cy) {
        int o[3] = {0, 1, 2};
        if (t.y[o[1]] < t.y[o[0]]) std::swap(o[0], o[1]);
        if (t.y[o[2]] < t.y[o[0]]) std::swap(o[0], o[2]);
        if (t.y[o[1]] < t.y[o[2]]) std::swap(o[1], o[2]);
        if (cy < t.y[o[0]] / 256.0 || cy > t.y[o[2]] / 256.0) return false;
        auto ex = [&](int a, int b) {
            double dy = t.y[b] - t.y[a];
            return t.x[a] + (dy == 0.0 ? 0.0 : (t.x[b] - t.x[a]) * (cy * 256.0 - t.y[a]) / dy);
        };
        double xa = ex(o[0], o[2]);
        double xb = (cy * 256.0 <= t.y[o[1]]) ? ex(o[0], o[1]) : ex(o[1], o[2]);
        double lo = xa < xb ? xa : xb, hi = xa < xb ? xb : xa;
        return cx >= lo / 256.0 - 0.02 && cx <= hi / 256.0 + 0.52;
    };
    for (int sy = 0; sy < 240; sy++) {
        bool any = false;
        for (int x = 0; x < 320; x++) {
            if (!d.pixel(x, sy)) continue;
            any = true;
            bool ok = false;
            for (const RefTriL& t : tris) {
                if (covered(t, x + 0.5, sy + 0.5)) { ok = true; break; }
            }
            if (!ok) bad++;
        }
        if (any) rows++;
    }
    INFO("rows " << rows << " bad " << bad);
    REQUIRE(rows >= 2);
    CHECK(bad == 0);
    resetWorld3D();
}
