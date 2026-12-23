# Edge cases of P instructions, written as .word so that the test builds with a
# toolchain that has no P support.

# instruction a0, a1, a2
#define PSSHLR_HS .word 0xb8c5a51b
#define PSSHLR_WS .word 0xbac5a51b  /* RV64 */
#define SHLR      .word 0xbec5a51b  /* RV64 */
#define SSHLR     .word 0xbac5a51b  /* RV32 */
#define SSH1SADD  .word 0xb2c5a53b  /* RV32 */

#define TEST(insn, rs1, rs2, expected) \
  li a1, rs1; \
  li a2, rs2; \
  insn; \
  li a3, expected; \
  bne a0, a3, fail

  .section .text.init
  .globl _start
_start:
  lla t0, fail
  csrw mtvec, t0

  # A rounding right shift by the element width leaves only the rounding bit.
  # Anything larger gives 0.
#if __riscv_xlen == 64
  TEST(PSSHLR_HS, 0x8000800080008000, -16, 0x0001000100010001)
  TEST(PSSHLR_HS, 0x8000800080008000, -17, 0)
  TEST(PSSHLR_HS, 0xffffffffffffffff, -128, 0)
  TEST(PSSHLR_WS, 0x8000000080000000, -32, 0x0000000100000001)
  TEST(PSSHLR_WS, 0x8000000080000000, -33, 0)
  TEST(PSSHLR_WS, 0xffffffffffffffff, -128, 0)
  TEST(SHLR, 0x8000000000000000, -64, 1)
  TEST(SHLR, 0x8000000000000000, -65, 0)
  TEST(SHLR, 0xffffffffffffffff, -128, 0)
#else
  TEST(PSSHLR_HS, 0x80008000, -16, 0x00010001)
  TEST(PSSHLR_HS, 0x80008000, -17, 0)
  TEST(PSSHLR_HS, 0xffffffff, -128, 0)
  TEST(SSHLR, 0x80000000, -32, 1)
  TEST(SSHLR, 0x80000000, -33, 0)
  TEST(SSHLR, 0xffffffff, -128, 0)

  # ssh1sadd saturates the doubled rs1 before adding rs2.
  TEST(SSH1SADD, 0x3fffffff, -1, 0x7ffffffd)
  TEST(SSH1SADD, 0x40000000, -1, 0x7ffffffe)
  TEST(SSH1SADD, 0xbfffffff, 1, 0x80000001)
#endif

  li t1, 1
  j exit

  .balign 4
fail:
  li t1, 3
exit:
  lla t0, tohost
  sw t1, 0(t0)
1:
  j 1b

.section .tohost,"aw",@progbits
.globl tohost
tohost:
  .dword 0
.globl fromhost
fromhost:
  .dword 0
