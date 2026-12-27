// See LICENSE for license details.
// Test reserved source EEW overlaps and legal destination/source overlaps.
// Raw encodings keep the assembler from rejecting reserved operands.
#include "../riscv/encoding.h"

.option norvc
.option norelax
.section .text.init
.globl _start
_start:
  li s0, 0
  li s1, 0
  la t0, trap
  csrw mtvec, t0
  li t0, MSTATUS_VS | MSTATUS_FS
  csrs mstatus, t0
  fcvt.d.w f0, zero
  la a0, scratch
  li t0, -1
  vsetvli t0, t0, e8, m8, tu, mu
  .irp reg, v0, v8, v16, v24
    vmv.v.i \reg, 0
  .endr

  // Report the failing test number via tohost. The handler checks cause,
  // instruction address, and preserved vstart; s2 records the observed trap.
  .macro check op, vd, vs2, vs1=0, vm=1, illegal=0, nf=1
    addi s0, s0, 1
    li s1, \illegal
    li s2, 0
    la s3, 1f
    csrr s4, vstart
  1:
    .word (\op & ~(1 << 25)) | (\vd << 7) | (\vs1 << 15) | (\vs2 << 20) | (\vm << 25) | ((\nf - 1) << 29)
    bne s1, s2, fail
  .endm

  .macro check_ops vd, vs2, vs1, vm, illegal, ops:vararg
    .irp op, \ops
      check \op, \vd, \vs2, \vs1, \vm, \illegal
    .endr
  .endm

  // Data/mask conflicts, including carry and merge. Initially v0=0:
  // reserved encodings must trap even with all elements masked off.
  vsetivli zero, 1, e16, m1, tu, mu
  check_ops 8, 0, 2, 0, 1, MATCH_VADD_VV, MATCH_VMSEQ_VV, MATCH_VMADC_VVM, MATCH_VADC_VVM, MATCH_VMERGE_VVM, MATCH_VFADD_VV
  check_ops 8, 4, 0, 0, 1, MATCH_VADD_VV, MATCH_VADC_VVM, MATCH_VMERGE_VVM
  check_ops 8, 0, 0, 0, 1, MATCH_VADD_VX, MATCH_VADD_VI, MATCH_VMERGE_VXM, MATCH_VMERGE_VIM, MATCH_VFMERGE_VFM, MATCH_VFADD_VF, MATCH_VMFEQ_VF
  check MATCH_VADD_VV, 8, 4, 4, 0
  check MATCH_VADD_VV, 8, 0, 0
  check MATCH_VADD_VX, 8, 4, 0, 0
  check_ops 0, 4, 2, 0, 0, MATCH_VMSEQ_VV, MATCH_VMADC_VVM, MATCH_VMFEQ_VV
  check MATCH_VMADC_VV, 8, 0, 2
  check MATCH_VMERGE_VVM, 8, 4, 2, 0
  // Move aliases have no mask or vs2 source; their fixed vs2=v0 is legal.
  check MATCH_VMV_V_V, 8, 0, 0
  check_ops 0, 0, 0, 1, 0, MATCH_VMV_V_X, MATCH_VMV_V_I, MATCH_VFMV_V_F
  check_ops 8, 0, 0, 0, 1, MATCH_VFWCVT_F_F_V, MATCH_VFNCVT_F_F_W
  check MATCH_VFWCVT_F_F_V, 8, 9
  check MATCH_VFNCVT_F_F_W, 8, 8

  // Every widening accumulator reads vd at 2*SEW: either narrow source
  // overlapping its upper half must trap. Include disjoint controls.
  .irp op, MATCH_VWMACC_VV, MATCH_VWMACCU_VV, MATCH_VWMACCSU_VV, MATCH_VFWMACC_VV, MATCH_VFWNMACC_VV, MATCH_VFWMSAC_VV, MATCH_VFWNMSAC_VV, MATCH_VFWMACCBF16_VV, MATCH_VWABDA_VV, MATCH_VWABDAU_VV
    check \op, 8, 9, 2, 1, 1
    check \op, 8, 4, 9, 1, 1
    check \op, 8, 4, 2
  .endr
  .irp op, MATCH_VWMACC_VX, MATCH_VWMACCU_VX, MATCH_VWMACCSU_VX, MATCH_VWMACCUS_VX, MATCH_VFWMACC_VF, MATCH_VFWNMACC_VF, MATCH_VFWMSAC_VF, MATCH_VFWNMSAC_VF, MATCH_VFWMACCBF16_VF, MATCH_VWABDA_VX, MATCH_VWABDAU_VX
    check \op, 8, 9, 0, 1, 1
    check \op, 8, 4, 0
  .endr
  check_ops 8, 9, 4, 1, 0, MATCH_VWMUL_VV, MATCH_VFWADD_VV
  check MATCH_VWMUL_VV, 8, 8, 4, 1, 1
  check MATCH_VWMACC_VV, 8, 0, 2, 0, 1
  check MATCH_VWMACC_VV, 8, 4, 2, 0
  vsetivli zero, 1, e16, m2, tu, mu
  check MATCH_VWMACC_VV, 8, 10, 4, 1, 1
  check MATCH_VWMUL_VV, 8, 10, 4
  vsetivli zero, 1, e16, mf2, tu, mu
  check_ops 8, 8, 4, 1, 1, MATCH_VWMACC_VV, MATCH_VWMUL_VV
  check MATCH_VWMACC_VV, 8, 4, 2

  // Mixed-width arithmetic sources: wide .wv and narrowing .wv forms.
  vsetivli zero, 1, e16, m2, tu, mu
  check_ops 16, 8, 10, 1, 1, MATCH_VWADD_WV, MATCH_VNSRL_WV
  check MATCH_VWADD_WV, 16, 8, 4
  check_ops 8, 8, 4, 1, 0, MATCH_VWADD_WV, MATCH_VNSRL_WV
  check_ops 8, 8, 0, 1, 0, MATCH_VWADD_WX, MATCH_VNSRL_WX, MATCH_VNSRL_WI
  check_ops 16, 0, 4, 0, 1, MATCH_VWADD_WV, MATCH_VNSRL_WV
  check MATCH_VNSRL_WV, 10, 8, 4, 1, 1
  vsetivli zero, 1, e16, mf2, tu, mu
  check_ops 16, 8, 8, 1, 1, MATCH_VNSRL_WV, MATCH_VWADD_WV
  check MATCH_VNSRL_WV, 8, 8, 4

  // Reduction scalar inputs ignore LMUL; only vd may overlap the mask.
  vsetivli zero, 1, e16, m2, tu, mu
  check_ops 0, 4, 3, 0, 0, MATCH_VREDSUM_VS, MATCH_VWREDSUM_VS, MATCH_VFREDOSUM_VS
  check MATCH_VREDSUM_VS, 4, 4, 5
  check MATCH_VREDSUM_VS, 8, 0, 3, 0, 1
  check_ops 8, 4, 0, 0, 1, MATCH_VREDSUM_VS, MATCH_VFREDUSUM_VS
  check_ops 8, 4, 5, 1, 1, MATCH_VWREDSUM_VS, MATCH_VFWREDOSUM_VS
  check_ops 4, 4, 3, 1, 0, MATCH_VWREDSUM_VS, MATCH_VFWREDUSUM_VS
  vsetivli zero, 1, e16, mf2, tu, mu
  check MATCH_VWREDSUM_VS, 8, 4, 4, 1, 1
  check MATCH_VWREDSUM_VS, 8, 4, 5
  vsetivli zero, 1, e8, m8, tu, mu
  check MATCH_VWREDSUM_VS, 31, 8, 31
  check MATCH_VWREDSUM_VS, 31, 8, 15, 1, 1

  // Explicit masks and gather indices: interior and fractional aliases.
  vsetivli zero, 1, e16, m2, tu, mu
  check MATCH_VCOMPRESS_VM, 8, 4, 5, 1, 1
  check MATCH_VCOMPRESS_VM, 8, 4, 3
  check MATCH_VCOMPRESS_VM, 8, 0, 3
  check MATCH_VCOMPRESS_VM, 8, 4, 8, 1, 1
  check_ops 8, 4, 4, 1, 0, MATCH_VRGATHEREI16_VV, MATCH_VRGATHER_VV
  check_ops 8, 0, 4, 0, 1, MATCH_VRGATHEREI16_VV, MATCH_VRGATHER_VV
  check MATCH_VRGATHEREI16_VV, 8, 4, 0, 0, 1
  check_ops 8, 0, 0, 0, 1, MATCH_VRGATHER_VX, MATCH_VRGATHER_VI
  check MATCH_VRGATHER_VV, 8, 8, 4, 1, 1
  check MATCH_VRGATHER_VV, 8, 4, 8, 1, 1
  check MATCH_VRGATHER_VV, 8, 4, 3, 1, 1
  // Scalar/immediate index fields are not vector register operands.
  check_ops 8, 4, 8, 1, 0, MATCH_VRGATHER_VX, MATCH_VRGATHER_VI
  check_ops 8, 8, 0, 1, 1, MATCH_VRGATHER_VX, MATCH_VRGATHER_VI
  vsetivli zero, 1, e8, m1, tu, mu
  check MATCH_VRGATHEREI16_VV, 8, 5, 4, 1, 1
  check MATCH_VRGATHEREI16_VV, 8, 4, 2
  check MATCH_VRGATHEREI16_VV, 9, 4, 8, 1, 1
  check MATCH_VRGATHEREI16_VV, 8, 4, 3, 1, 1
  // Index EMUL must not exceed 8, even when data LMUL is legal.
  vsetivli zero, 1, e8, m8, tu, mu
  check MATCH_VRGATHEREI16_VV, 8, 16, 0, 1, 1
  vsetivli zero, 1, e32, m2, tu, mu
  check MATCH_VRGATHEREI16_VV, 8, 4, 5, 1, 1
  check MATCH_VRGATHEREI16_VV, 8, 4, 3
  vsetivli zero, 1, e8, mf8, tu, mu
  check_ops 8, 4, 4, 1, 1, MATCH_VRGATHEREI16_VV, MATCH_VCOMPRESS_VM
  check MATCH_VRGATHEREI16_VV, 8, 4, 5

  // Mask-only sources may alias v0; they have EEW=1 too.
  vsetivli zero, 1, e16, m1, tu, mu
  check MATCH_VMAND_MM, 0, 0, 0
  check_ops 5, 0, 0, 0, 0, MATCH_VCPOP_M, MATCH_VFIRST_M
  check_ops 8, 0, 0, 0, 0, MATCH_VIOTA_M, MATCH_VMSBF_M, MATCH_VMSIF_M, MATCH_VMSOF_M
  check_ops 8, 0, 0, 0, 1, MATCH_VSLIDEUP_VI, MATCH_VSLIDEDOWN_VI, MATCH_VFSLIDE1DOWN_VF, MATCH_VZEXT_VF2
  check MATCH_VSLIDEDOWN_VI, 4, 4
  check MATCH_VZEXT_VF2, 8, 4
  vsetivli zero, 1, e16, m2, tu, mu
  check MATCH_VZEXT_VF2, 8, 9
  check MATCH_VZEXT_VF2, 8, 8, 0, 1, 1
  vsetivli zero, 1, e8, m1, tu, mu
  check MATCH_VFNCVT_F_F_Q, 8, 0, 0, 0, 1
  check MATCH_VFNCVT_F_F_Q, 8, 8
  check MATCH_VFNCVT_F_F_Q, 9, 8, 0, 1, 1

  // Indexed data uses SEW; indices use encoded EEW. Include segment fields.
  vsetivli zero, 1, e32, m1, tu, mu
  check_ops 0, 0, 10, 0, 1, MATCH_VSE8_V, MATCH_VSE32_V, MATCH_VSSE16_V
  check MATCH_VSE8_V, 0, 0, 10
  check MATCH_VSE32_V, 4, 0, 10, 0
  check MATCH_VSM_V, 0, 0, 10
  check_ops 8, 0, 10, 0, 1, MATCH_VLUXEI16_V, MATCH_VLOXEI16_V
  check MATCH_VLUXEI16_V, 8, 0, 10
  check MATCH_VSUXEI16_V, 0, 4, 10, 0, 1
  check MATCH_VSUXEI16_V, 4, 0, 10, 0, 1
  check MATCH_VSUXEI16_V, 4, 4, 10, 1, 1
  check MATCH_VSUXEI32_V, 4, 4, 10
  check MATCH_VSUXEI16_V, 4, 5, 10, 1, 1, 2
  check MATCH_VSOXEI16_V, 4, 5, 10, 1, 1, 2
  check MATCH_VSUXEI32_V, 4, 5, 10, 1, 0, 2
  check MATCH_VSUXEI16_V, 4, 7, 10, 1, 0, 2
  // Three fields occupy v4-v6: v6 conflicts, v7 is just outside the span.
  check MATCH_VSUXEI16_V, 4, 6, 10, 1, 1, 3
  check MATCH_VSUXEI16_V, 4, 7, 10, 1, 0, 3
  // Reserved operands must trap with vstart >= vl and preserve vstart.
  li t0, 1
  csrw vstart, t0
  check MATCH_VSUXEI16_V, 4, 5, 10, 1, 1, 2
  csrw vstart, zero
  vsetivli zero, 1, e16, m1, tu, mu
  check MATCH_VSUXEI32_V, 5, 4, 10, 1, 1
  check MATCH_VLUXEI32_V, 4, 4, 10
  check MATCH_VLUXEI32_V, 5, 4, 10, 1, 1
  check MATCH_VLUXEI16_V, 4, 4, 10
  check MATCH_VLUXEI16_V, 4, 5, 10, 1, 1, 2
  vsetivli zero, 1, e16, mf2, tu, mu
  check MATCH_VSUXEI8_V, 4, 5, 10, 1, 1, 2
  check MATCH_VSUXEI16_V, 4, 5, 10, 1, 0, 2

  // Maximum SEW, larger groups, and vl=0.
  vsetivli zero, 1, e64, m4, tu, mu
  check MATCH_VADD_VV, 8, 0, 4, 0, 1
  check MATCH_VADD_VV, 8, 4, 4, 0
  check MATCH_VRGATHEREI16_VV, 8, 4, 7, 1, 1
  check MATCH_VRGATHEREI16_VV, 8, 4, 3
  vsetivli zero, 0, e16, m1, tu, mu
  check MATCH_VADD_VV, 8, 0, 2, 0, 1
  check MATCH_VWMACC_VV, 8, 9, 2, 1, 1
  check MATCH_VRGATHEREI16_VV, 8, 4, 4
  check MATCH_VSUXEI8_V, 4, 4, 10, 1, 1

  // Extension-specific groups: zip/pair, scalar and broadcast dot products.
  vsetivli zero, 1, e8, m1, tu, mu
  check_ops 8, 0, 4, 0, 1, MATCH_VZIP_VV, MATCH_VQWDOTAU_VV
  check_ops 8, 4, 2, 0, 0, MATCH_VZIP_VV, MATCH_VQWDOTAU_VV
  check MATCH_VUNZIPE_V, 8, 0, 0, 0, 1
  check MATCH_VPAIRE_VV, 8, 4, 0, 0, 1
  check MATCH_VQWBDOTAU_VV, 16, 0, 8, 0, 1
  check MATCH_VQWBDOTAU_VV, 16, 8, 0, 0, 1
  check MATCH_VQWBDOTAU_VV, 16, 0, 8
  check MATCH_VQWBDOTAU_VV, 16, 8, 4, 0

  li t1, 1
  j exit

.balign 4
trap:
  csrr t0, mcause
  li t1, CAUSE_ILLEGAL_INSTRUCTION
  bne t0, t1, fail
  beqz s1, fail
  csrr t0, mepc
  bne t0, s3, fail
  csrr t1, vstart
  bne t1, s4, fail
  li s2, 1
  addi t0, t0, 4
  csrw mepc, t0
  mret

fail:
  li t1, 3
  beqz s0, exit
  slli t1, s0, 1
  ori t1, t1, 1
exit:
  la t0, tohost
  sw t1, 0(t0)
1:
  j 1b

.section .data
.balign 64
scratch:
  .zero 4096

.section .tohost, "aw", @progbits
.balign 64
.globl tohost
tohost:
  .dword 0
.globl fromhost
fromhost:
  .dword 0
