/*
 * PEPitCompat — Unit tests: ESP32-S3 PIE probe scalar reference
 *
 * pieProbeScalar8 mirrors the retired B3 fill's per-pixel light loop (fillBlock4x4Pos5, removed 2026-12-29) over its
 * compact light list (dot >> 10, clamp [0,1024], wgt = ndl*att >> 10,
 * acc += color*wgt, l = clamp(acc >> 10, 0, 255)). These tests pin that
 * mirror against an independently written reference, including the clamp
 * edges and the max-accumulation case. The PIE asm kernel itself is
 * device-only (probe builds); this file keeps the scalar path honest.
 */

#include "catch_amalgamated.hpp"
#include "hardware/pieProbe.hpp"
#include <vector>

namespace {

struct NaiveLight { int ux, uy, uz, att, r, g, b; };

std::vector<int> naiveReference(const int16_t* nv, const std::vector<NaiveLight>& L) {
  std::vector<int> out(24, 0);
  int nl = (int)L.size();
  for (int px = 0; px < 8; px++) {
    int nx = nv[px], ny = nv[8 + px], nz = nv[16 + px];
    std::vector<int> acc(3, 0);
    for (int li = 0; li < nl; li++) {
      const NaiveLight& l = L[li];
      int dot = nx * l.ux + ny * l.uy + nz * l.uz;
      int ndl = dot / 1024;  // truncation == >> for dot >= 0; negative clamps to 0 anyway
      if (ndl < 0) ndl = 0;
      if (ndl > 1024) ndl = 1024;
      int w = (ndl * l.att) / 1024;
      acc[0] += l.r * w;
      acc[1] += l.g * w;
      acc[2] += l.b * w;
    }
    for (int ch = 0; ch < 3; ch++) {
      int v = acc[ch] / 1024;  // acc >= 0 always (colors, weights >= 0)
      if (v < 0) v = 0;
      if (v > 255) v = 255;
      out[8 * ch + px] = v;
    }
  }
  return out;
}

PieProbeLight16 toFmt(const NaiveLight& l) {
  return PieProbeLight16{(int16_t)l.ux, (int16_t)l.uy, (int16_t)l.uz,
                         (int16_t)l.att, (int16_t)l.r, (int16_t)l.g, (int16_t)l.b, 0};
}

unsigned lcg(unsigned* s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

}  // namespace

TEST_CASE("pie probe scalar matches naive reference on random data", "[pie]") {
  unsigned s = 777u;
  for (int nl = 1; nl <= 8; nl++) {
    int16_t nv[24];
    for (int i = 0; i < 24; i++) nv[i] = (int16_t)(lcg(&s) % 5801u) - 2900;
    std::vector<NaiveLight> L;
    for (int i = 0; i < nl; i++) {
      NaiveLight l;
      l.ux = (int)(lcg(&s) % 2049u) - 1024;
      l.uy = (int)(lcg(&s) % 2049u) - 1024;
      l.uz = (int)(lcg(&s) % 2049u) - 1024;
      l.att = (int)(lcg(&s) % 1024u) + 1;
      l.r = (int)(lcg(&s) % 1025u);
      l.g = (int)(lcg(&s) % 1025u);
      l.b = (int)(lcg(&s) % 1025u);
      L.push_back(l);
    }
    std::vector<PieProbeLight16> fmt;
    for (auto& l : L) fmt.push_back(toFmt(l));
    int16_t out[24];
    pieProbeScalar8(nv, fmt.data(), nl, out);
    std::vector<int> want = naiveReference(nv, L);
    for (int i = 0; i < 24; i++) {
      CAPTURE(nl, i);
      REQUIRE(out[i] == (int16_t)want[i]);
    }
  }
}

TEST_CASE("pie probe scalar clamp edges", "[pie]") {
  int16_t nv[24] = {0, 0, 0, 0, 0, 0, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0,
                    0, 0, 0, 0, 0, 0, 0, 0};
  nv[0] = 1024;  // px0: normal +x

  SECTION("dot exactly zero -> ndl 0") {
    PieProbeLight16 l{0, 1024, 0, 1024, 1024, 1024, 1024, 0};
    int16_t out[24];
    pieProbeScalar8(nv, &l, 1, out);
    for (int i = 0; i < 24; i++) REQUIRE(out[i] == 0);
  }

  SECTION("negative dot clamps to zero contribution") {
    PieProbeLight16 l{-1024, 0, 0, 1024, 1024, 1024, 1024, 0};
    int16_t out[24];
    pieProbeScalar8(nv, &l, 1, out);
    for (int i = 0; i < 24; i++) REQUIRE(out[i] == 0);
  }

  SECTION("ndl above 1024 clamps (dot/1024 > 1024)") {
    nv[0] = 2900;  // dot = 2900*1024 -> ndl = 2900 -> clamped to 1024
    PieProbeLight16 l{1024, 0, 0, 1024, 1024, 0, 0, 0};
    int16_t out[24];
    pieProbeScalar8(nv, &l, 1, out);
    REQUIRE(out[0] == 255);  // wgt = 1024; acc = 1024*1024 -> >>10 = 1024 -> clamp 255
    REQUIRE(out[1] == 0);
  }

  SECTION("max accumulation stays in range") {
    nv[0] = 2900;
    PieProbeLight16 lights[8];
    for (int i = 0; i < 8; i++) lights[i] = PieProbeLight16{1024, 0, 0, 1024, 1024, 1024, 1024, 0};
    int16_t out[24];
    pieProbeScalar8(nv, lights, 8, out);
    // 8 lights * (1024*1024) = 2^23 -> >>10 = 8192 -> clamp 255
    REQUIRE(out[0] == 255);
    REQUIRE(out[8] == 255);
    REQUIRE(out[16] == 255);
  }

  SECTION("zero lights -> zero output") {
    int16_t out[24];
    pieProbeScalar8(nv, nullptr, 0, out);
    for (int i = 0; i < 24; i++) REQUIRE(out[i] == 0);
  }
}