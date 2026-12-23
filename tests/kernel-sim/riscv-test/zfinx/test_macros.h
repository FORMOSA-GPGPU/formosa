/*
 * SPDX-FileCopyrightText: 2012-2015 The Regents of the University of California
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: BSD-3-Clause AND Apache-2.0
 */

// Adapted from the FP test macros (TEST_FP_*, TEST_FCVT_*, TEST_FCLASS_* and
// TEST_INT_FP_*) of riscv-tests isa/macros/scalar/test_macros.h at 1eb47d9
// (https://github.com/riscv-software-src/riscv-tests/tree/1eb47d946c55f55cab8653c224c2993acc0276bd).
// LICENSE in this directory holds the Regents' conditions and disclaimer;
// FORMOSA's changes are Apache-2.0.

// The FP macro cases of riscv-tests on Zfinx/Zdinx: operands, results and the
// value under test live in integer registers. Operands load into a5, a6 and a7
// in place of f10, f11 and f12; the result lands in a0 as before.

#ifndef _KERNEL_SIM_ZFINX_TEST_MACROS_H
#define _KERNEL_SIM_ZFINX_TEST_MACROS_H

#include_next "test_macros.h"

// clang-format off

// The cases written out in fcvt_w.S load the value under test into f1 from x1.
#define flw lw
#define fld ld
#define f1 x1

#undef TEST_FP_OP_S_INTERNAL
#define TEST_FP_OP_S_INTERNAL( testnum, flags, result, val1, val2, val3, code... ) \
test_ ## testnum: \
  li  TESTNUM, testnum; \
  la  a0, test_ ## testnum ## _data ;\
  lw  a5, 0(a0); \
  lw  a6, 4(a0); \
  lw  a7, 8(a0); \
  lw  a3, 12(a0); \
  code; \
  fsflags a1, x0; \
  li a2, flags; \
  bne a0, a3, fail; \
  bne a1, a2, fail; \
  .pushsection .data; \
  .align 2; \
  test_ ## testnum ## _data: \
  .val1; \
  .val2; \
  .val3; \
  .result; \
  .popsection

#undef TEST_FP_OP_D_INTERNAL
#define TEST_FP_OP_D_INTERNAL( testnum, flags, result, val1, val2, val3, code... ) \
test_ ## testnum: \
  li  TESTNUM, testnum; \
  la  a0, test_ ## testnum ## _data ;\
  ld  a5, 0(a0); \
  ld  a6, 8(a0); \
  ld  a7, 16(a0); \
  ld  a3, 24(a0); \
  code; \
  fsflags a1, x0; \
  li a2, flags; \
  bne a0, a3, fail; \
  bne a1, a2, fail; \
  .pushsection .data; \
  .align 3; \
  test_ ## testnum ## _data: \
  .val1; \
  .val2; \
  .val3; \
  .result; \
  .popsection

#undef TEST_FCVT_S_D
#define TEST_FCVT_S_D( testnum, result, val1 ) \
  TEST_FP_OP_D_INTERNAL( testnum, 0, double result, double val1, double 0, double 0, \
                    fcvt.s.d a0, a5; fcvt.d.s a0, a0)

#undef TEST_FCVT_D_S
#define TEST_FCVT_D_S( testnum, result, val1 ) \
  TEST_FP_OP_S_INTERNAL( testnum, 0, float result, float val1, float 0, float 0, \
                    fcvt.d.s a0, a5; fcvt.s.d a0, a0)

#undef TEST_FP_OP1_S
#define TEST_FP_OP1_S( testnum, inst, flags, result, val1 ) \
  TEST_FP_OP_S_INTERNAL( testnum, flags, float result, float val1, float 0, float 0, \
                    inst a0, a5)

#undef TEST_FP_OP1_D
#define TEST_FP_OP1_D( testnum, inst, flags, result, val1 ) \
  TEST_FP_OP_D_INTERNAL( testnum, flags, double result, double val1, double 0, double 0, \
                    inst a0, a5)

#undef TEST_FP_OP1_S_DWORD_RESULT
#define TEST_FP_OP1_S_DWORD_RESULT( testnum, inst, flags, result, val1 ) \
  TEST_FP_OP_S_INTERNAL( testnum, flags, dword result, float val1, float 0, float 0, \
                    inst a0, a5)

#undef TEST_FP_OP1_D_DWORD_RESULT
#define TEST_FP_OP1_D_DWORD_RESULT( testnum, inst, flags, result, val1 ) \
  TEST_FP_OP_D_INTERNAL( testnum, flags, dword result, double val1, double 0, double 0, \
                    inst a0, a5)

#undef TEST_FP_OP2_S
#define TEST_FP_OP2_S( testnum, inst, flags, result, val1, val2 ) \
  TEST_FP_OP_S_INTERNAL( testnum, flags, float result, float val1, float val2, float 0, \
                    inst a0, a5, a6)

#undef TEST_FP_OP2_S_HEX
#define TEST_FP_OP2_S_HEX( testnum, inst, flags, result, val1, val2 ) \
  TEST_FP_OP_S_INTERNAL( testnum, flags, word result, word val1, word val2, float 0, \
                    inst a0, a5, a6)

#undef TEST_FP_OP2_D
#define TEST_FP_OP2_D( testnum, inst, flags, result, val1, val2 ) \
  TEST_FP_OP_D_INTERNAL( testnum, flags, double result, double val1, double val2, double 0, \
                    inst a0, a5, a6)

#undef TEST_FP_OP2_D_HEX
#define TEST_FP_OP2_D_HEX( testnum, inst, flags, result, val1, val2 ) \
  TEST_FP_OP_D_INTERNAL( testnum, flags, dword result, dword val1, dword val2, double 0, \
                    inst a0, a5, a6)

#undef TEST_FP_OP3_S
#define TEST_FP_OP3_S( testnum, inst, flags, result, val1, val2, val3 ) \
  TEST_FP_OP_S_INTERNAL( testnum, flags, float result, float val1, float val2, float val3, \
                    inst a0, a5, a6, a7)

#undef TEST_FP_OP3_D
#define TEST_FP_OP3_D( testnum, inst, flags, result, val1, val2, val3 ) \
  TEST_FP_OP_D_INTERNAL( testnum, flags, double result, double val1, double val2, double val3, \
                    inst a0, a5, a6, a7)

#undef TEST_FP_INT_OP_S
#define TEST_FP_INT_OP_S( testnum, inst, flags, result, val1, rm ) \
  TEST_FP_OP_S_INTERNAL( testnum, flags, word result, float val1, float 0, float 0, \
                    inst a0, a5, rm)

#undef TEST_FP_INT_OP_D
#define TEST_FP_INT_OP_D( testnum, inst, flags, result, val1, rm ) \
  TEST_FP_OP_D_INTERNAL( testnum, flags, dword result, double val1, double 0, double 0, \
                    inst a0, a5, rm)

#undef TEST_FP_CMP_OP_S
#define TEST_FP_CMP_OP_S( testnum, inst, flags, result, val1, val2 ) \
  TEST_FP_OP_S_INTERNAL( testnum, flags, word result, float val1, float val2, float 0, \
                    inst a0, a5, a6)

#undef TEST_FP_CMP_OP_S_HEX
#define TEST_FP_CMP_OP_S_HEX( testnum, inst, flags, result, val1, val2 ) \
  TEST_FP_OP_S_INTERNAL( testnum, flags, word result, word val1, word val2, float 0, \
                    inst a0, a5, a6)

#undef TEST_FP_CMP_OP_D
#define TEST_FP_CMP_OP_D( testnum, inst, flags, result, val1, val2 ) \
  TEST_FP_OP_D_INTERNAL( testnum, flags, dword result, double val1, double val2, double 0, \
                    inst a0, a5, a6)

#undef TEST_FP_CMP_OP_D_HEX
#define TEST_FP_CMP_OP_D_HEX( testnum, inst, flags, result, val1, val2 ) \
  TEST_FP_OP_D_INTERNAL( testnum, flags, dword result, dword val1, dword val2, double 0, \
                    inst a0, a5, a6)

#undef TEST_FCLASS_S
#define TEST_FCLASS_S(testnum, correct, input) \
  TEST_CASE(testnum, a0, correct, li a0, input; fclass.s a0, a0)

#undef TEST_FCLASS_D
#define TEST_FCLASS_D(testnum, correct, input) \
  TEST_CASE(testnum, a0, correct, li a0, input; fclass.d a0, a0)

#undef TEST_INT_FP_OP_S
#define TEST_INT_FP_OP_S( testnum, inst, result, val1 ) \
test_ ## testnum: \
  li  TESTNUM, testnum; \
  la  a0, test_ ## testnum ## _data ;\
  lw  a3, 0(a0); \
  li  a0, val1; \
  inst a0, a0; \
  fsflags x0; \
  bne a0, a3, fail; \
  .pushsection .data; \
  .align 2; \
  test_ ## testnum ## _data: \
  .float result; \
  .popsection

#undef TEST_INT_FP_OP_D
#define TEST_INT_FP_OP_D( testnum, inst, result, val1 ) \
test_ ## testnum: \
  li  TESTNUM, testnum; \
  la  a0, test_ ## testnum ## _data ;\
  ld  a3, 0(a0); \
  li  a0, val1; \
  inst a0, a0; \
  fsflags x0; \
  bne a0, a3, fail; \
  .pushsection .data; \
  .align 3; \
  test_ ## testnum ## _data: \
  .double result; \
  .popsection

// clang-format on

#endif
