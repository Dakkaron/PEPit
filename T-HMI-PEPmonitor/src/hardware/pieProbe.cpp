#include "pieProbe.hpp"
#include <string.h>

#if defined(ESP32)
#include <esp_timer.h>
#endif

#if defined(ESP32)
/* ESP32-S3 PIE-SIMD probe kernel: 8-px light phase of fillBlock4x4Pos5's
 * compact-list loop (dot >> 10, clamp [0,1024], wgt = ndl*att >> 10,
 * acc += color*wgt, l = clamp(acc >> 10, 0, 255)).
 *
 * Register map: q0-q2 nvx/nvy/nvz (persistent), q3 temp, q4 const vector
 * (1024 -> 255), q5 wgt, q6 zero vector, q7 broadcast. a2 nv, a3 lights,
 * a4 nl, a5 out, a6 scratch, a7 consts (v1024@0, v255@16), a8 = 10 (SAR +
 * SRCMB shift). Lights are 16B {ux,uy,uz,att,rQ,gQ,bQ,pad}; EE.VLDBC.16's
 * +2 auto-increment chains the field reads inside each light.
 *
 * Single QACC forces the multi-pass shape: pass 1 computes wgt per light
 * into scratch; passes 2-4 accumulate R/G/B separately, then extract with
 * EE.SRCMB.S16.QACC (40-bit lane -> s16, shift 10, saturating) and clamp.
 * Exactness: dots <= ~9M fit the 40-bit lanes unsaturated; ndl*att >> 10
 * <= 1024 and acc >> 10 <= ~2^13 fit s16; all shifts are arithmetic. */
__asm__(
".text\n"
".align 4\n"
".globl pieProbeAsm8\n"
".type pieProbeAsm8, @function\n"
"pieProbeAsm8:\n"
"    entry   sp, 16\n"
"    movi    a8, 10\n"
"    wsr.sar a8\n"
"    s32i    a6, a1, 0\n"
"    s32i    a3, a1, 4\n"
"    ee.vld.128.ip q0, a2, 16\n"
"    ee.vld.128.ip q1, a2, 16\n"
"    ee.vld.128.ip q2, a2, 16\n"
"    ee.vld.128.ip q4, a7, 16\n"
"    ee.zero.q q6\n"
"    loopgtz a4, 2f\n"
"1:  ee.zero.qacc\n"
"    ee.vldbc.16 q3, a3\n"
"    ee.vmulas.s16.qacc q0, q3\n"
"    ee.vldbc.16 q3, a3\n"
"    ee.vmulas.s16.qacc q1, q3\n"
"    ee.vldbc.16 q3, a3\n"
"    ee.vmulas.s16.qacc q2, q3\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmul.s16 q5, q3, q7\n"
"    ee.vst.128.ip q5, a6, 16\n"
"    addi    a3, a3, 8\n"
"2:  addi    a7, a7, 16\n"
"    ee.vld.128.ip q4, a7, 16\n"
"    l32i    a6, a1, 0\n"
"    l32i    a3, a1, 4\n"
"    addi    a3, a3, 8\n"
"    ee.zero.qacc\n"
"    loopgtz a4, 4f\n"
"3:  ee.vld.128.ip q5, a6, 16\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    addi    a3, a3, 14\n"
"4:  ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    l32i    a6, a1, 0\n"
"    l32i    a3, a1, 4\n"
"    addi    a3, a3, 10\n"
"    ee.zero.qacc\n"
"    loopgtz a4, 6f\n"
"5:  ee.vld.128.ip q5, a6, 16\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    addi    a3, a3, 14\n"
"6:  ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    l32i    a6, a1, 0\n"
"    l32i    a3, a1, 4\n"
"    addi    a3, a3, 12\n"
"    ee.zero.qacc\n"
"    loopgtz a4, 8f\n"
"7:  ee.vld.128.ip q5, a6, 16\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    addi    a3, a3, 14\n"
"8:  ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    retw\n"
);
#endif

static int16_t pieNv[24] __attribute__((aligned(16)));
static PieProbeLight16 pieL[8] __attribute__((aligned(16)));
static int16_t pieOutA[24] __attribute__((aligned(16)));
static int16_t pieOutB[24] __attribute__((aligned(16)));
static int16_t pieScratch[64] __attribute__((aligned(16)));
static const int16_t pieConsts[16] __attribute__((aligned(16))) = {
  1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024,
  255, 255, 255, 255, 255, 255, 255, 255
};

static uint32_t pieSeed = 0x1234ABCDu;
static int32_t pieRand(int32_t mod) {
  pieSeed = pieSeed * 1664525u + 1013904223u;
  return (int32_t)((pieSeed >> 8) % (uint32_t)mod);
}

static void pieProbeFillData(int nl) {
  pieSeed = 0x1234ABCDu;
  for (int i = 0; i < 24; i++) pieNv[i] = (int16_t)(pieRand(5801) - 2900);
  for (int li = 0; li < nl; li++) {
    pieL[li].ux = (int16_t)(pieRand(2049) - 1024);
    pieL[li].uy = (int16_t)(pieRand(2049) - 1024);
    pieL[li].uz = (int16_t)(pieRand(2049) - 1024);
    pieL[li].att = (int16_t)(pieRand(1024) + 1);
    pieL[li].rQ = (int16_t)(pieRand(1025));
    pieL[li].gQ = (int16_t)(pieRand(1025));
    pieL[li].bQ = (int16_t)(pieRand(1025));
    pieL[li].pad = 0;
  }
}

/* Mirror of fillBlock4x4Pos5's per-pixel light loop over its compact
 * BlkL5 list (the path a PIE kernel would replace); light phase only, no
 * ambient, no texel multiply. */
void pieProbeScalar8(const int16_t* nv, const PieProbeLight16* L, int nl, int16_t* out) {
  for (int px = 0; px < 8; px++) {
    int32_t nvx = nv[px], nvy = nv[8 + px], nvz = nv[16 + px];
    int32_t accR = 0, accG = 0, accB = 0;
    for (int li = 0; li < nl; li++) {
      const PieProbeLight16& l = L[li];
      int32_t dot = nvx * l.ux + nvy * l.uy + nvz * l.uz;
      int32_t ndl = dot >> 10;
      if (ndl <= 0) ndl = 0;
      if (ndl > 1024) ndl = 1024;
      int32_t wgt = (ndl * l.att) >> 10;
      accR += (int32_t)l.rQ * wgt;
      accG += (int32_t)l.gQ * wgt;
      accB += (int32_t)l.bQ * wgt;
    }
    int32_t lr = accR >> 10, lg = accG >> 10, lb = accB >> 10;
    lr = lr < 0 ? 0 : (lr > 255 ? 255 : lr);
    lg = lg < 0 ? 0 : (lg > 255 ? 255 : lg);
    lb = lb < 0 ? 0 : (lb > 255 ? 255 : lb);
    out[px] = (int16_t)lr;
    out[8 + px] = (int16_t)lg;
    out[16 + px] = (int16_t)lb;
  }
}

PieProbeResult pieProbeRun(int nl) {
  PieProbeResult r = {};
  if (nl < 1 || nl > 8) nl = 2;
  pieProbeFillData(nl);
  pieProbeScalar8(pieNv, pieL, nl, pieOutA);
#if defined(ESP32)
  pieProbeAsm8(pieNv, pieL, nl, pieOutB, pieScratch, pieConsts);
  int32_t maxd = 0;
  for (int i = 0; i < 24; i++) {
    int32_t d = (int32_t)pieOutA[i] - (int32_t)pieOutB[i];
    if (d < 0) d = -d;
    if (d > maxd) maxd = d;
  }
  r.maxDiff = maxd;
  const int K = 4000;
  volatile int32_t sink = 0;
  int64_t t0 = esp_timer_get_time();
  for (int i = 0; i < K; i++) pieProbeScalar8(pieNv, pieL, nl, pieOutA);
  sink += pieOutA[0];
  int64_t t1 = esp_timer_get_time();
  for (int i = 0; i < K; i++) pieProbeAsm8(pieNv, pieL, nl, pieOutB, pieScratch, pieConsts);
  sink += pieOutB[0];
  int64_t t2 = esp_timer_get_time();
  (void)sink;
  r.scalarUs = t1 - t0;
  r.asmUs = t2 - t1;
  r.scalarCyc = (t1 - t0) * 240;
  r.asmCyc = (t2 - t1) * 240;
  r.speedup = r.asmUs > 0 ? (float)r.scalarUs / (float)r.asmUs : 0.0f;
  r.ran = true;
#else
  r.ran = false;
#endif
  return r;
}