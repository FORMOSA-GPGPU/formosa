/*
 * SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Thread 0 stores group_id + 1 to the two line addresses in kargs, which
 * map to different D-cache banks. Odd work-groups store them in reverse
 * order, so each bank in turn holds the last write to reach L2. */
.option norvc
.section .text
.global _start
_start:
    csrr t0, mhartid
    bnez t0, exit

    csrr t1, mscratch  /* work-group info */
    ld t2, 24(t1)      /* kargs */
    ld t3, 0(t2)       /* first line */
    ld t4, 8(t2)       /* second line */
    ld t5, 0(t1)       /* group id */
    andi t6, t5, 1
    beqz t6, store
    mv t6, t3
    mv t3, t4
    mv t4, t6
store:
    addi t5, t5, 1
    sd t5, 0(t3)
    sd t5, 0(t4)
exit:
    ecall
    j exit
