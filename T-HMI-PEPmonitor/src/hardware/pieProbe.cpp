#include "pieProbe.hpp"
#include <stdio.h>
#include <string.h>

#if defined(ESP32)
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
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
"    addi    a3, a3, 2\n"
"    ee.vldbc.16 q3, a3\n"
"    ee.vmulas.s16.qacc q1, q3\n"
"    addi    a3, a3, 2\n"
"    ee.vldbc.16 q3, a3\n"
"    ee.vmulas.s16.qacc q2, q3\n"
"    addi    a3, a3, 2\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmul.s16 q5, q3, q7\n"
"    ee.vst.128.ip q5, a6, 16\n"
"    addi    a3, a3, 10\n"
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
"    addi    a3, a3, 16\n"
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
"    addi    a3, a3, 16\n"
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
"    addi    a3, a3, 16\n"
"8:  ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    retw\n"
/* Diagnostic stages: isolate the instruction class that traps on silicon.
 * st1 = plain EE load/add/store + SAR round-trip; st2 = QACC MAC + SRCMB
 * extract; st3 = VLDBC broadcast; st4 = zero-overhead loop. Each is called
 * between serial markers, so the last marker printed localizes a trap. */
".align 4\n"
".globl pieProbeSt1\n"
".type pieProbeSt1, @function\n"
"pieProbeSt1:\n"
"    entry   sp, 16\n"
"    ee.vld.128.ip q0, a2, 16\n"
"    ee.vld.128.ip q1, a3, 16\n"
"    ee.vadds.s16 q2, q0, q1\n"
"    ee.vst.128.ip q2, a4, 16\n"
"    movi    a6, 10\n"
"    wsr.sar a6\n"
"    rsr.sar a6\n"
"    s32i    a6, a5, 0\n"
"    retw\n"
".align 4\n"
".globl pieProbeSt2\n"
".type pieProbeSt2, @function\n"
"pieProbeSt2:\n"
"    entry   sp, 16\n"
"    movi    a6, 10\n"
"    wsr.sar a6\n"
"    ee.zero.qacc\n"
"    ee.vld.128.ip q0, a2, 16\n"
"    ee.vld.128.ip q1, a3, 16\n"
"    ee.vmulas.s16.qacc q0, q1\n"
"    ee.srcmb.s16.qacc q2, a6, 0\n"
"    ee.vst.128.ip q2, a4, 16\n"
"    retw\n"
".align 4\n"
".globl pieProbeSt3\n"
".type pieProbeSt3, @function\n"
"pieProbeSt3:\n"
"    entry   sp, 16\n"
"    ee.vld.128.ip q0, a2, 16\n"
"    ee.vldbc.16 q1, a3\n"
"    ee.vadds.s16 q2, q0, q1\n"
"    ee.vst.128.ip q2, a4, 16\n"
"    retw\n"
".align 4\n"
".globl pieProbeSt4\n"
".type pieProbeSt4, @function\n"
"pieProbeSt4:\n"
"    entry   sp, 16\n"
"    movi    a7, 1\n"
"    loopgtz a7, 9f\n"
"    ee.vld.128.ip q0, a2, 16\n"
"    ee.vld.128.ip q1, a3, 16\n"
"    ee.vadds.s16 q2, q0, q1\n"
"    ee.vst.128.ip q2, a4, 16\n"
"9:  retw\n"
/* st8: VLDBC.16 auto-increment chaining — 4 broadcast loads from one
 * pointer, lane0 of each extracted, stored. Wants {1111,2222,3333,4444}. */
".align 4\n"
".globl pieProbeSt8\n"
".type pieProbeSt8, @function\n"
"pieProbeSt8:\n"
"    entry   sp, 16\n"
"    ee.vldbc.16 q0, a2\n"
"    ee.vldbc.16 q1, a2\n"
"    ee.vldbc.16 q2, a2\n"
"    ee.vldbc.16 q3, a2\n"
"    ee.movi.32.a q0, a4, 0\n"
"    ee.movi.32.a q1, a5, 0\n"
"    ee.movi.32.a q2, a6, 0\n"
"    ee.movi.32.a q3, a7, 0\n"
"    s32i    a4, a3, 0\n"
"    s32i    a5, a3, 4\n"
"    s32i    a6, a3, 8\n"
"    s32i    a7, a3, 12\n"
"    retw\n"
/* echo6: store the six incoming arg registers into the scratch arg (a6) —
 * proves 6-arg delivery; l32r to .bss is out of range from flash, and
 * 6x4B = 24B stays below the 32B guard offset in pieScratch. */
".align 4\n"
".globl pieProbeEcho6\n"
".type pieProbeEcho6, @function\n"
"pieProbeEcho6:\n"
"    entry   sp, 16\n"
"    s32i    a2, a6, 0\n"
"    s32i    a3, a6, 4\n"
"    s32i    a4, a6, 8\n"
"    s32i    a5, a6, 12\n"
"    s32i    a6, a6, 16\n"
"    s32i    a7, a6, 20\n"
"    retw\n"
/* st5: ZERO.Q + VMAX.S16 + VMIN.S16 — the clamp primitives, standalone. */
".align 4\n"
".globl pieProbeSt5\n"
".type pieProbeSt5, @function\n"
"pieProbeSt5:\n"
"    entry   sp, 16\n"
"    ee.vld.128.ip q0, a2, 16\n"
"    ee.zero.q q6\n"
"    ee.vld.128.ip q4, a3, 16\n"
"    ee.vmax.s16 q2, q0, q6\n"
"    ee.vmin.s16 q2, q2, q4\n"
"    ee.vst.128.ip q2, a4, 16\n"
"    retw\n"
/* st6: VMUL.S16 with SAR=10, incl. negative lanes. */
".align 4\n"
".globl pieProbeSt6\n"
".type pieProbeSt6, @function\n"
"pieProbeSt6:\n"
"    entry   sp, 16\n"
"    movi    a6, 10\n"
"    wsr.sar a6\n"
"    ee.vld.128.ip q0, a2, 16\n"
"    ee.vld.128.ip q1, a3, 16\n"
"    ee.vmul.s16 q2, q0, q1\n"
"    ee.vst.128.ip q2, a4, 16\n"
"    retw\n"
/* st7: the full kernel with MANUAL loops (addi/bnez) — no loopgtz anywhere.
 * Production candidate if ZOL x EE.* is the malfunction. Same math, same
 * register map as pieProbeAsm8; nl saved at a1+8 (entry sp, 32). */
".align 4\n"
".globl pieProbeAsm8NoZol\n"
".type pieProbeAsm8NoZol, @function\n"
"pieProbeAsm8NoZol:\n"
"    entry   sp, 32\n"
"    movi    a8, 10\n"
"    wsr.sar a8\n"
"    s32i    a6, a1, 0\n"
"    s32i    a3, a1, 4\n"
"    s32i    a4, a1, 8\n"
"    ee.vld.128.ip q0, a2, 16\n"
"    ee.vld.128.ip q1, a2, 16\n"
"    ee.vld.128.ip q2, a2, 16\n"
"    ee.vld.128.ip q4, a7, 16\n"
"    ee.zero.q q6\n"
"    beqz    a4, 2f\n"
"1:  ee.zero.qacc\n"
"    ee.vldbc.16 q3, a3\n"
"    ee.vmulas.s16.qacc q0, q3\n"
"    addi    a3, a3, 2\n"
"    ee.vldbc.16 q3, a3\n"
"    ee.vmulas.s16.qacc q1, q3\n"
"    addi    a3, a3, 2\n"
"    ee.vldbc.16 q3, a3\n"
"    ee.vmulas.s16.qacc q2, q3\n"
"    addi    a3, a3, 2\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmul.s16 q5, q3, q7\n"
"    ee.vst.128.ip q5, a6, 16\n"
"    addi    a3, a3, 10\n"
"    addi    a4, a4, -1\n"
"    bnez    a4, 1b\n"
"2:  addi    a7, a7, 16\n"
"    ee.vld.128.ip q4, a7, 16\n"
"    l32i    a6, a1, 0\n"
"    l32i    a3, a1, 4\n"
"    addi    a3, a3, 8\n"
"    ee.zero.qacc\n"
"    l32i    a4, a1, 8\n"
"    beqz    a4, 4f\n"
"3:  ee.vld.128.ip q5, a6, 16\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    addi    a3, a3, 16\n"
"    addi    a4, a4, -1\n"
"    bnez    a4, 3b\n"
"4:  ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    l32i    a6, a1, 0\n"
"    l32i    a3, a1, 4\n"
"    addi    a3, a3, 10\n"
"    ee.zero.qacc\n"
"    l32i    a4, a1, 8\n"
"    beqz    a4, 6f\n"
"5:  ee.vld.128.ip q5, a6, 16\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    addi    a3, a3, 16\n"
"    addi    a4, a4, -1\n"
"    bnez    a4, 5b\n"
"6:  ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    l32i    a6, a1, 0\n"
"    l32i    a3, a1, 4\n"
"    addi    a3, a3, 12\n"
"    ee.zero.qacc\n"
"    l32i    a4, a1, 8\n"
"    beqz    a4, 8f\n"
"7:  ee.vld.128.ip q5, a6, 16\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    addi    a3, a3, 16\n"
"    addi    a4, a4, -1\n"
"    bnez    a4, 7b\n"
"8:  ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    retw\n"
/* st9: color-pass sequence standalone — zero.qacc, wgt x color-broadcast MAC,
 * SRCMB >>10 extract, vmax/vmin clamp, store. a2=wgt vec, a3=color scalar,
 * a4=out, a5=consts (v255 at +16). Wants 48x8 for wgt=100,color=500 and
 * 0x8 for wgt=-100 (clamp). */
".align 4\n"
".globl pieProbeSt9\n"
".type pieProbeSt9, @function\n"
"pieProbeSt9:\n"
"    entry   sp, 16\n"
"    movi    a8, 10\n"
"    wsr.sar a8\n"
"    ee.zero.q q6\n"
"    addi    a5, a5, 16\n"
"    ee.vld.128.ip q4, a5, 16\n"
"    ee.vld.128.ip q5, a2, 16\n"
"    ee.vldbc.16 q7, a3\n"
"    ee.zero.qacc\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a4, 16\n"
"    retw\n"
/* st10: TWO-light color accumulation standalone (the untested gap): zero,
 * wgt0 x color0 MAC, wgt1 x color1 MAC, one srcmb, clamp, store.
 * a2=wgt0, a3=wgt1, a4=colors{c0,c1}, a5=out, a6=consts(v255@+16).
 * Real data: wgt0/wgt1 = device scr, colors = rQ L0/L1 -> want outR
 * {255,0,255,22,4,0,10,0}. */
".align 4\n"
".globl pieProbeSt10\n"
".type pieProbeSt10, @function\n"
"pieProbeSt10:\n"
"    entry   sp, 16\n"
"    movi    a8, 10\n"
"    wsr.sar a8\n"
"    ee.zero.q q6\n"
"    addi    a6, a6, 16\n"
"    ee.vld.128.ip q4, a6, 16\n"
"    ee.vld.128.ip q5, a2, 16\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.zero.qacc\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.vld.128.ip q5, a3, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    retw\n"
/* st11: TWO-pass sequence (R then G) with zero.qacc between — tests SRCMB
 * writeback carry-over across passes. a2=wgt0, a3=wgt1, a4=colors
 * {cR0,cR1,cG0,cG1}, a5=out(2x8), a6=consts. Real data -> want outR
 * {255,0,255,22,4,0,10,0} + outG {76,0,76,7,0,0,3,0}. */
".align 4\n"
".globl pieProbeSt11\n"
".type pieProbeSt11, @function\n"
"pieProbeSt11:\n"
"    entry   sp, 16\n"
"    movi    a8, 10\n"
"    wsr.sar a8\n"
"    ee.zero.q q6\n"
"    addi    a6, a6, 16\n"
"    ee.vld.128.ip q4, a6, 16\n"
"    ee.vld.128.ip q5, a2, 16\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.zero.qacc\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.vld.128.ip q5, a3, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    ee.zero.qacc\n"
"    ee.vld.128.ip q5, a2, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.vld.128.ip q5, a3, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    retw\n"
/* st12: st11 + a 4-instruction gap between the R pass store and the G pass
 * zero.qacc — tests the srcmb-writeback commit-gap hazard. Same data/wants
 * as st11 (R {255,...} + G {76,...}). */
".align 4\n"
".globl pieProbeSt12\n"
".type pieProbeSt12, @function\n"
"pieProbeSt12:\n"
"    entry   sp, 16\n"
"    movi    a8, 10\n"
"    wsr.sar a8\n"
"    ee.zero.q q6\n"
"    addi    a6, a6, 16\n"
"    ee.vld.128.ip q4, a6, 16\n"
"    ee.vld.128.ip q5, a2, 16\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.zero.qacc\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.vld.128.ip q5, a3, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    movi    a7, 0\n"
"    movi    a7, 0\n"
"    movi    a7, 0\n"
"    movi    a7, 0\n"
"    ee.zero.qacc\n"
"    ee.vld.128.ip q5, a2, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.vld.128.ip q5, a3, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    retw\n"
/* st13: st11 but G pass opens with a DOUBLE zero.qacc — tests whether two
 * clears force the writeback commit. Same data/wants as st11. */
".align 4\n"
".globl pieProbeSt13\n"
".type pieProbeSt13, @function\n"
"pieProbeSt13:\n"
"    entry   sp, 16\n"
"    movi    a8, 10\n"
"    wsr.sar a8\n"
"    ee.zero.q q6\n"
"    addi    a6, a6, 16\n"
"    ee.vld.128.ip q4, a6, 16\n"
"    ee.vld.128.ip q5, a2, 16\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.zero.qacc\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.vld.128.ip q5, a3, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    ee.zero.qacc\n"
"    ee.zero.qacc\n"
"    ee.vld.128.ip q5, a2, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.vld.128.ip q5, a3, 16\n"
"    addi    a4, a4, 2\n"
"    ee.vldbc.16 q7, a4\n"
"    ee.vmulas.s16.qacc q5, q7\n"
"    ee.srcmb.s16.qacc q3, a8, 0\n"
"    ee.vmax.s16 q3, q3, q6\n"
"    ee.vmin.s16 q3, q3, q4\n"
"    ee.vst.128.ip q3, a5, 16\n"
"    retw\n"
);
#endif

static int16_t pieNv[24] __attribute__((aligned(16)));
static PieProbeLight16 pieL[8] __attribute__((aligned(16)));
static int16_t pieOutA[24] __attribute__((aligned(16)));
static int16_t pieOutB[40] __attribute__((aligned(16)));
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

static PieProbeResult pieProbeFull(int nl) {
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
#endif
  return r;
}

PieProbeResult pieProbeRun(int nl) {
  return pieProbeFull(nl);
}

#if defined(ESP32)
static int16_t pieStA[8] __attribute__((aligned(16))) = {10, 20, 30, 40, 50, 60, 70, 30000};
static int16_t pieStB[8] __attribute__((aligned(16))) = {1, 2, 3, 4, 5, 6, 7, 30000};
static int16_t pieStC[8] __attribute__((aligned(16))) = {100, 200, 300, 400, 500, 600, 700, 1000};
static int16_t pieStE[8] __attribute__((aligned(16))) = {-300, 200, -1024, 1024, 5000, -5000, 1025, -1025};
static int16_t pieStM[8] __attribute__((aligned(16))) = {1024, 512, 256, 100, -1024, 1023, 700, 1024};
static int16_t pieStN[8] __attribute__((aligned(16))) = {1024, 1024, 1024, 1024, 1024, 1024, 1024, 512};
static int16_t pieStF[8] __attribute__((aligned(16))) = {1111, 2222, 3333, 4444, 5555, 6666, 7777, 8888};
static int32_t pieStEcho[4];
static int16_t pieStW100[8] __attribute__((aligned(16))) = {100, 100, 100, 100, 100, 100, 100, 100};
static int16_t pieStWn100[8] __attribute__((aligned(16))) = {-100, -100, -100, -100, -100, -100, -100, -100};
static int16_t pieStC500[2] __attribute__((aligned(16))) = {500, 0};
static int16_t pieStWG0[8] __attribute__((aligned(16))) = {646, 0, 646, 0, 6, 0, 0, 0};
static int16_t pieStWG1[8] __attribute__((aligned(16))) = {193, 0, 193, 88, 0, 0, 41, 0};
static int16_t pieStCG[4] __attribute__((aligned(16))) = {805, 262, 93, 92};
static int16_t pieStXY[16] __attribute__((aligned(16)));
static int16_t pieStX[8] __attribute__((aligned(16)));
static int16_t pieStOut[4][8] __attribute__((aligned(16)));
static int pieStSar = -1;
/* v3: guard regions. Kernel writes scratch[0..nl*8-1] (nl=2 -> [0..15]) and
 * all of outB[0..23]; guards [16..63] / [24..39] must stay 0x5AA5. A smashed
 * guard = the kernel (or a runaway ZOL iteration) wrote out of bounds. */
static int16_t pieGuardFillVal = 0x5AA5;
#endif

#if defined(ESP32)
static void pieGuardFill() {
  for (int i = 16; i < 64; i++) pieScratch[i] = (int16_t)pieGuardFillVal;
  for (int i = 24; i < 40; i++) pieOutB[i] = (int16_t)pieGuardFillVal;
}
/* Returns -1 clean, else 1000+i (scratch) / 2000+i (outB) for the first bad. */
static int pieGuardCheck() {
  for (int i = 16; i < 64; i++)
    if (pieScratch[i] != (int16_t)pieGuardFillVal) return 1000 + i;
  for (int i = 24; i < 40; i++)
    if (pieOutB[i] != (int16_t)pieGuardFillVal) return 2000 + i;
  return -1;
}
#endif

/* Staged diagnostic: each stage prints a marker, runs one tiny kernel, and
 * prints its result — the last marker on serial localizes an EE.* trap.
 * Expected (hand-computed): st1 = {11,22,33,44,55,66,77,32767} sar=10
 * (lane 7 saturates: 30000+30000); st2 = (stC*stC)>>10 = {9,39,87,156,244,
 * 351,478,976}; st3 = stA + stB[0] = {11,...,77,30001}; st4 = st1. */
void pieProbeRunStaged(void (*emit)(const char*)) {
#if defined(ESP32)
  char buf[192];
  emit("pie2: st1 begin (ee.vadds + sar roundtrip)");
  pieProbeSt1(pieStA, pieStB, pieStOut[0], &pieStSar);
  snprintf(buf, sizeof(buf), "pie2: st1 sar=%d out=%d,%d,%d,%d,%d,%d,%d,%d", pieStSar,
           pieStOut[0][0], pieStOut[0][1], pieStOut[0][2], pieStOut[0][3], pieStOut[0][4],
           pieStOut[0][5], pieStOut[0][6], pieStOut[0][7]);
  emit(buf);
  emit("pie2: st2 begin (qacc mac + srcmb extract)");
  pieProbeSt2(pieStC, pieStC, pieStOut[1]);
  snprintf(buf, sizeof(buf), "pie2: st2 out=%d,%d,%d,%d,%d,%d,%d,%d",
           pieStOut[1][0], pieStOut[1][1], pieStOut[1][2], pieStOut[1][3], pieStOut[1][4],
           pieStOut[1][5], pieStOut[1][6], pieStOut[1][7]);
  emit(buf);
  emit("pie2: st3 begin (vldbc broadcast)");
  pieProbeSt3(pieStA, pieStB, pieStOut[2]);
  snprintf(buf, sizeof(buf), "pie2: st3 out=%d,%d,%d,%d,%d,%d,%d,%d",
           pieStOut[2][0], pieStOut[2][1], pieStOut[2][2], pieStOut[2][3], pieStOut[2][4],
           pieStOut[2][5], pieStOut[2][6], pieStOut[2][7]);
  emit(buf);
  emit("pie2: st4 begin (zero-overhead loop)");
  pieProbeSt4(pieStA, pieStB, pieStOut[3]);
  snprintf(buf, sizeof(buf), "pie2: st4 out=%d,%d,%d,%d,%d,%d,%d,%d",
           pieStOut[3][0], pieStOut[3][1], pieStOut[3][2], pieStOut[3][3], pieStOut[3][4],
           pieStOut[3][5], pieStOut[3][6], pieStOut[3][7]);
  emit(buf);
  emit("pie2: stages passed");
  emit("pie4: st5 begin — zero.q + vmax/vmin clamp");
  pieProbeSt5(pieStE, pieConsts + 8, pieStX);
  snprintf(buf, sizeof(buf), "pie4: st5 out=%d,%d,%d,%d,%d,%d,%d,%d (want 0,200,0,255,255,0,255,0)",
           pieStX[0], pieStX[1], pieStX[2], pieStX[3], pieStX[4], pieStX[5], pieStX[6], pieStX[7]);
  emit(buf);
  emit("pie4: st6 begin — vmul.s16 SAR=10");
  pieProbeSt6(pieStM, pieStN, pieStX);
  snprintf(buf, sizeof(buf), "pie4: st6 out=%d,%d,%d,%d,%d,%d,%d,%d (want 1024,512,256,100,-1024,1023,700,512)",
           pieStX[0], pieStX[1], pieStX[2], pieStX[3], pieStX[4], pieStX[5], pieStX[6], pieStX[7]);
  emit(buf);
  emit("pie4: F1' begin — 200x NoZol kernel, interrupts ON, guards per call");
  pieProbeFillData(2);
  pieProbeScalar8(pieNv, pieL, 2, pieOutA);
  int firstBad = -1, badCount = 0;
  for (int it = 0; it < 200; it++) {
    pieGuardFill();
    pieProbeAsm8NoZol(pieNv, pieL, 2, pieOutB, pieScratch, pieConsts);
    int g = pieGuardCheck();
    if (g >= 0) {
      if (firstBad < 0) firstBad = g;
      badCount++;
    }
  }
  snprintf(buf, sizeof(buf), "pie4: F1' done firstBad=%d badCount=%d/200", firstBad, badCount);
  emit(buf);
  emit("pie5: dumps — scr(wgt L0|L1) / outB(asm) / outA(scalar)");
  snprintf(buf, sizeof(buf), "pie5: scr=%d,%d,%d,%d,%d,%d,%d,%d | %d,%d,%d,%d,%d,%d,%d,%d",
           pieScratch[0], pieScratch[1], pieScratch[2], pieScratch[3], pieScratch[4], pieScratch[5],
           pieScratch[6], pieScratch[7], pieScratch[8], pieScratch[9], pieScratch[10], pieScratch[11],
           pieScratch[12], pieScratch[13], pieScratch[14], pieScratch[15]);
  emit(buf);
  emit("pie5: echo6 — 6-arg delivery (want pieNv, pieL, 2, pieOutB, pieScratch, pieConsts)");
  pieProbeEcho6(pieNv, pieL, 2, pieOutB, pieScratch, pieConsts);
  {
    const int32_t* eb = (const int32_t*)pieScratch;
    snprintf(buf, sizeof(buf), "pie5: echo6 a2=%08x a3=%08x a4=%d a5=%08x a6=%08x a7=%08x",
             (unsigned)eb[0], (unsigned)eb[1], eb[2], (unsigned)eb[3], (unsigned)eb[4], (unsigned)eb[5]);
    emit(buf);
  }
  emit("pie5: st8 — VLDBC.16 chaining");
  pieProbeSt8(pieStF, pieStEcho);
  snprintf(buf, sizeof(buf), "pie5: st8 out=%d,%d,%d,%d (want 1111,2222,3333,4444)",
           pieStEcho[0] & 0xffff, pieStEcho[1] & 0xffff, pieStEcho[2] & 0xffff, pieStEcho[3] & 0xffff);
  emit(buf);
  emit("pie6: st9 — color-pass sequence standalone");
  pieProbeSt9(pieStW100, pieStC500, pieStX, pieConsts);
  snprintf(buf, sizeof(buf), "pie6: st9a out=%d,%d,%d,%d,%d,%d,%d,%d (want 48 x8)",
           pieStX[0], pieStX[1], pieStX[2], pieStX[3], pieStX[4], pieStX[5], pieStX[6], pieStX[7]);
  emit(buf);
  pieProbeSt9(pieStWn100, pieStC500, pieStX, pieConsts);
  snprintf(buf, sizeof(buf), "pie6: st9b out=%d,%d,%d,%d,%d,%d,%d,%d (want 0 x8)",
           pieStX[0], pieStX[1], pieStX[2], pieStX[3], pieStX[4], pieStX[5], pieStX[6], pieStX[7]);
  emit(buf);
  emit("pie7: st10 — 2-light accumulation standalone (real scr wgt + real colors)");
  pieProbeSt10(pieStWG0, pieStWG1, pieStCG, pieStX, pieConsts);
  snprintf(buf, sizeof(buf), "pie7: st10 out=%d,%d,%d,%d,%d,%d,%d,%d (want 255,0,255,22,4,0,10,0)",
           pieStX[0], pieStX[1], pieStX[2], pieStX[3], pieStX[4], pieStX[5], pieStX[6], pieStX[7]);
  emit(buf);
  emit("pie7: st11 — 2-pass R+G with zero.qacc between (writeback carry-over test)");
  pieProbeSt11(pieStWG0, pieStWG1, pieStCG, pieStXY, pieConsts);
  snprintf(buf, sizeof(buf), "pie7: st11 R=%d,%d,%d,%d,%d,%d,%d,%d (want 255,0,255,22,4,0,10,0)",
           pieStXY[0], pieStXY[1], pieStXY[2], pieStXY[3], pieStXY[4], pieStXY[5],
           pieStXY[6], pieStXY[7]);
  emit(buf);
  snprintf(buf, sizeof(buf), "pie7: st11 G=%d,%d,%d,%d,%d,%d,%d,%d (want 76,0,76,7,0,0,3,0)",
           pieStXY[8], pieStXY[9], pieStXY[10], pieStXY[11], pieStXY[12], pieStXY[13],
           pieStXY[14], pieStXY[15]);
  emit(buf);
  emit("pie8: st12 — st11 + 4-insn gap between passes (commit-gap hazard test)");
  pieProbeSt12(pieStWG0, pieStWG1, pieStCG, pieStXY, pieConsts);
  snprintf(buf, sizeof(buf), "pie8: st12 R=%d,%d,%d,%d,%d,%d,%d,%d G=%d,%d,%d,%d,%d,%d,%d,%d (want R 255,0,255,22,4,0,10,0 + G 76,0,76,7,0,0,3,0)",
           pieStXY[0], pieStXY[1], pieStXY[2], pieStXY[3], pieStXY[4], pieStXY[5], pieStXY[6], pieStXY[7],
           pieStXY[8], pieStXY[9], pieStXY[10], pieStXY[11], pieStXY[12], pieStXY[13], pieStXY[14], pieStXY[15]);
  emit(buf);
  emit("pie8: st13 — st11 + double zero.qacc before G pass");
  pieProbeSt13(pieStWG0, pieStWG1, pieStCG, pieStXY, pieConsts);
  snprintf(buf, sizeof(buf), "pie8: st13 R=%d,%d,%d,%d,%d,%d,%d,%d G=%d,%d,%d,%d,%d,%d,%d,%d (want same)",
           pieStXY[0], pieStXY[1], pieStXY[2], pieStXY[3], pieStXY[4], pieStXY[5], pieStXY[6], pieStXY[7],
           pieStXY[8], pieStXY[9], pieStXY[10], pieStXY[11], pieStXY[12], pieStXY[13], pieStXY[14], pieStXY[15]);
  emit(buf);
  snprintf(buf, sizeof(buf), "pie5: outB=%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
           pieOutB[0], pieOutB[1], pieOutB[2], pieOutB[3], pieOutB[4], pieOutB[5], pieOutB[6],
           pieOutB[7], pieOutB[8], pieOutB[9], pieOutB[10], pieOutB[11]);
  emit(buf);
  snprintf(buf, sizeof(buf), "pie5: outB2=%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
           pieOutB[12], pieOutB[13], pieOutB[14], pieOutB[15], pieOutB[16], pieOutB[17], pieOutB[18],
           pieOutB[19], pieOutB[20], pieOutB[21], pieOutB[22], pieOutB[23]);
  emit(buf);
  snprintf(buf, sizeof(buf), "pie5: outA=%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
           pieOutA[0], pieOutA[1], pieOutA[2], pieOutA[3], pieOutA[4], pieOutA[5], pieOutA[6],
           pieOutA[7], pieOutA[8], pieOutA[9], pieOutA[10], pieOutA[11]);
  emit(buf);
  snprintf(buf, sizeof(buf), "pie5: outA2=%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
           pieOutA[12], pieOutA[13], pieOutA[14], pieOutA[15], pieOutA[16], pieOutA[17], pieOutA[18],
           pieOutA[19], pieOutA[20], pieOutA[21], pieOutA[22], pieOutA[23]);
  emit(buf);
  int32_t maxd = 0;
  for (int i = 0; i < 24; i++) {
    int32_t d = (int32_t)pieOutA[i] - (int32_t)pieOutB[i];
    if (d < 0) d = -d;
    if (d > maxd) maxd = d;
  }
  snprintf(buf, sizeof(buf), "pie4: F1' maxdiff=%d outB0-11=%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
           maxd, pieOutB[0], pieOutB[1], pieOutB[2], pieOutB[3], pieOutB[4], pieOutB[5],
           pieOutB[6], pieOutB[7], pieOutB[8], pieOutB[9], pieOutB[10], pieOutB[11]);
  emit(buf);
  if (maxd == 0) {
    const int K = 4000;
    volatile int32_t sink = 0;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < K; i++) pieProbeScalar8(pieNv, pieL, 2, pieOutA);
    sink += pieOutA[0];
    int64_t t1 = esp_timer_get_time();
    for (int i = 0; i < K; i++) pieProbeAsm8NoZol(pieNv, pieL, 2, pieOutB, pieScratch, pieConsts);
    sink += pieOutB[0];
    int64_t t2 = esp_timer_get_time();
    (void)sink;
    snprintf(buf, sizeof(buf), "pie6: bench scalar=%lldus asm=%lldus cyc/iter=%lld/%lld speedup=%.2fx",
             (long long)(t1 - t0), (long long)(t2 - t1),
             (long long)((t1 - t0) * 240 / K), (long long)((t2 - t1) * 240 / K),
             (t2 - t1) > 0 ? (float)(t1 - t0) / (float)(t2 - t1) : 0.0f);
    emit(buf);
  } else {
    emit("pie6: bench skipped (maxdiff != 0)");
  }
  emit("pie4: F2 begin — st4/st1 rerun after 200 NoZol calls");
  pieProbeSt4(pieStA, pieStB, pieStOut[3]);
  pieProbeSt1(pieStA, pieStB, pieStOut[0], &pieStSar);
  snprintf(buf, sizeof(buf), "pie4: F2 st4=%d,%d,%d,%d,%d,%d,%d,%d st1=%d,%d,%d,%d,%d,%d,%d,%d sar=%d",
           pieStOut[3][0], pieStOut[3][1], pieStOut[3][2], pieStOut[3][3], pieStOut[3][4],
           pieStOut[3][5], pieStOut[3][6], pieStOut[3][7],
           pieStOut[0][0], pieStOut[0][1], pieStOut[0][2], pieStOut[0][3], pieStOut[0][4],
           pieStOut[0][5], pieStOut[0][6], pieStOut[0][7], pieStSar);
  emit(buf);
  UBaseType_t hw = uxTaskGetStackHighWaterMark(NULL);
  snprintf(buf, sizeof(buf), "pie4: stack high-water=%u (x4=%u bytes free at peak)",
           (unsigned)hw, (unsigned)(hw * 4));
  emit(buf);
  emit("pie4: v4 done");
#else
  (void)emit;
#endif
}