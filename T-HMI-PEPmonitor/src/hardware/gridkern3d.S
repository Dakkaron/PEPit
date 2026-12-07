/* Fused PIE kernels for the mode 4 (screen-grid) chunk rasterizer.
 * Lane model: 8 int16 pixels per call. Semantics match the host scalar
 * emulation in engine3d.cpp exactly: vmul.s16 = product >> SAR (arithmetic,
 * low 16 bits kept), vadds.s16 saturating, vmax/vmin signed.
 *
 * void gridLitKernel3D(const int16_t* qa, const int16_t* qb,
 *                      const int16_t* w0, const int16_t* w1,
 *                      const int16_t* nrm, const int16_t* amb,
 *                      const int16_t* tex, int16_t* out)
 *   qa/qb   9 vertically pre-blended cell values (Q6), component-major
 *   w0/w1   8-lane horizontal blend weights (sum 256)
 *   nrm     3 axes x 8 lanes Q10 view normals
 *   amb     3 per-face ambient values
 *   tex     3 channels x 8 lanes decoded rgb565 components
 *   out     3 channels x 8 lanes modulated result
 * Stage shifts: blend 10 (Q6*256 -> Q4), dot 14 (Q4*Q10 -> units),
 * modulation 8. All buffers must be 16-byte aligned; 8 lanes exactly.
 * Register discipline: only a2..a9 scratch (windowed ABI safe). The 7th/8th
 * arguments (tex/out) arrive in the Xtensa incoming-argument stack area and
 * must be loaded from a1+32/a1+36 like a GCC-compiled callee does; a windowed
 * call carries at most 6 register args. PIE scratch lives in aligned .bss.
 */
    .comm gkVScr3D, 144, 16
    .comm gkLitScr3D, 48, 16
    .text
    .global gridLitKernel3D
    .type   gridLitKernel3D, @function
    .align 4
gridLitKernel3D:
    entry   a1, 32
    l32i.n  a8, a1, 32
    l32i.n  a9, a1, 36
    ee.vld.128.ip   q0, a4, 16
    ee.vld.128.ip   q1, a5, 16
    movi    a4, gkVScr3D
    movi    a5, 9
    movi    a11, 10
    wsr     a11, sar
.Lblend:
    ee.vldbc.16     q2, a2
    ee.vmul.s16     q2, q2, q0
    ee.vldbc.16     q3, a3
    ee.vmul.s16     q3, q3, q1
    ee.vadds.s16    q2, q2, q3
    ee.vst.128.ip   q2, a4, 16
    addi    a2, a2, 2
    addi    a3, a3, 2
    addi    a5, a5, -1
    bnez    a5, .Lblend
    movi    a11, 14
    wsr     a11, sar
    movi    a4, gkVScr3D
    movi    a3, gkLitScr3D
    movi    a5, 3
.Ldotc:
    ee.vld.128.ip   q2, a4, 16
    ee.vld.128.ip   q3, a6, 16
    ee.vmul.s16     q6, q2, q3
    ee.vld.128.ip   q2, a4, 16
    ee.vld.128.ip   q3, a6, 16
    ee.vmul.s16     q2, q2, q3
    ee.vadds.s16    q6, q6, q2
    ee.vld.128.ip   q2, a4, 16
    ee.vld.128.ip   q3, a6, 16
    ee.vmul.s16     q2, q2, q3
    ee.vadds.s16    q6, q6, q2
    ee.vldbc.16     q2, a7
    ee.vadds.s16    q6, q6, q2
    ee.zero.q       q2
    ee.vmax.s16     q6, q6, q2
    movi    a11, 0x00FF00FF
    ee.movi.32.a    q2, a11, 0
    ee.vmin.s16     q6, q6, q2
    ee.vst.128.ip   q6, a3, 16
    addi    a7, a7, 2
    addi    a5, a5, -1
    bnez    a5, .Ldotc
    movi    a11, 8
    wsr     a11, sar
    movi    a3, gkLitScr3D
    movi    a5, 3
.Lmodc:
    ee.vld.128.ip   q6, a3, 16
    ee.vld.128.ip   q2, a8, 16
    ee.vmul.s16     q6, q6, q2
    ee.vst.128.ip   q6, a9, 16
    addi    a5, a5, -1
    bnez    a5, .Lmodc
    retw.n

/* void rotNrm3D(const int16_t* tbAx, const int16_t* tan, int16_t* out)
 * tbAx: ax-major transposed tangent basis, 3 axes x 3 coeffs Q10
 * tan/out: 3 axes x 8 lanes. Single SAR=10 for the whole stage.
 */
    .global rotNrm3D
    .type   rotNrm3D, @function
    .align 4
rotNrm3D:
    entry   a1, 16
    ee.vld.128.ip   q0, a3, 16
    ee.vld.128.ip   q1, a3, 16
    ee.vld.128.ip   q2, a3, 16
    movi    a11, 10
    wsr     a11, sar
    movi    a6, 3
.Lax:
    ee.vldbc.16     q3, a2
    ee.vmul.s16     q3, q3, q0
    addi    a5, a2, 6
    ee.vldbc.16     q4, a5
    ee.vmul.s16     q4, q4, q1
    ee.vadds.s16    q3, q3, q4
    addi    a5, a2, 12
    ee.vldbc.16     q4, a5
    ee.vmul.s16     q4, q4, q2
    ee.vadds.s16    q3, q3, q4
    ee.vst.128.ip   q3, a4, 16
    addi    a2, a2, 2
    addi    a6, a6, -1
    bnez    a6, .Lax
    retw.n
