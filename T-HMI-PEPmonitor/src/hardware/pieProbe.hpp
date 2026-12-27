#ifndef PIE_PROBE_HPP
#define PIE_PROBE_HPP

#include <stdint.h>

struct PieProbeLight16 { int16_t ux, uy, uz, att, rQ, gQ, bQ, pad; };

struct PieProbeResult {
  bool ran;
  int maxDiff;
  int64_t scalarUs, asmUs;
  int64_t scalarCyc, asmCyc;
  float speedup;
};

void pieProbeScalar8(const int16_t* nv, const PieProbeLight16* L, int nl, int16_t* out);
PieProbeResult pieProbeRun(int nl);
void pieProbeRunStaged(void (*emit)(const char*));

#if defined(ESP32)
extern "C" void pieProbeAsm8(const int16_t* nv, const PieProbeLight16* L, int nl,
                             int16_t* out, int16_t* scratch, const int16_t* consts);
extern "C" void pieProbeAsm8NoZol(const int16_t* nv, const PieProbeLight16* L, int nl,
                                  int16_t* out, int16_t* scratch, const int16_t* consts);
extern "C" void pieProbeSt1(const int16_t* a, const int16_t* b, int16_t* out, int* sarOut);
extern "C" void pieProbeSt2(const int16_t* a, const int16_t* b, int16_t* out);
extern "C" void pieProbeSt3(const int16_t* a, const int16_t* b, int16_t* out);
extern "C" void pieProbeSt4(const int16_t* a, const int16_t* b, int16_t* out);
extern "C" void pieProbeSt5(const int16_t* a, const int16_t* b255, int16_t* out);
extern "C" void pieProbeSt6(const int16_t* a, const int16_t* b, int16_t* out);
extern "C" void pieProbeSt8(const int16_t* f, int32_t* out4);
extern "C" void pieProbeSt9(const int16_t* wgt, const int16_t* color, int16_t* out,
                            const int16_t* consts);
extern "C" void pieProbeSt10(const int16_t* wgt0, const int16_t* wgt1, const int16_t* colors,
                             int16_t* out, const int16_t* consts);
extern "C" void pieProbeSt11(const int16_t* wgt0, const int16_t* wgt1, const int16_t* colors,
                             int16_t* out2, const int16_t* consts);
extern "C" void pieProbeSt12(const int16_t* wgt0, const int16_t* wgt1, const int16_t* colors,
                             int16_t* out2, const int16_t* consts);
extern "C" void pieProbeSt13(const int16_t* wgt0, const int16_t* wgt1, const int16_t* colors,
                             int16_t* out2, const int16_t* consts);
extern "C" void pieProbePhase1(const int16_t* nv, const PieProbeLight16* L, int nl,
                               int16_t* scratch, const int16_t* consts);
extern "C" void pieProbeColor8(const int16_t* scratch, const PieProbeLight16* L, int nl,
                               int chOff, int16_t* out, const int16_t* consts);
extern "C" void pieProbeEcho6(const int16_t* nv, const PieProbeLight16* L, int nl,
                              int16_t* out, int16_t* scratch, const int16_t* consts);
#endif

#endif