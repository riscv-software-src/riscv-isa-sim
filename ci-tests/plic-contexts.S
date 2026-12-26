# The PLIC must notify every context that has an interrupt enabled, and only
# one of them can claim it. Uses the UART transmit interrupt (source 1) and
# both contexts of the hart: 0 for M-mode and 1 for S-mode.

#define PLIC        0x0c000000
#define PRIORITY1   (PLIC + 4)
#define ENABLE_M    (PLIC + 0x2000)
#define ENABLE_S    (PLIC + 0x2080)
#define CLAIM_M     (PLIC + 0x200004)
#define CLAIM_S     (PLIC + 0x201004)
#define UART_IER    0x10000001

#define MIP_BOTH    0xa00  /* MEIP and SEIP */

#define WRITE(insn, addr, val) \
  li t0, addr; \
  li t1, val; \
  insn t1, 0(t0)

#define EXPECT_CLAIM(addr, id) \
  li t0, addr; \
  lw t1, 0(t0); \
  li t2, id; \
  bne t1, t2, fail

#define EXPECT_MIP(val) \
  csrr t1, mip; \
  li t2, MIP_BOTH; \
  and t1, t1, t2; \
  li t2, val; \
  bne t1, t2, fail

  .section .text.init
  .globl _start
_start:
  lla t0, fail
  csrw mtvec, t0

  WRITE(sw, PRIORITY1, 1)
  WRITE(sw, ENABLE_M, 2)
  WRITE(sw, ENABLE_S, 2)
  EXPECT_MIP(0)

  # Raise the interrupt. Both contexts see it, but only the first claim wins.
  WRITE(sb, UART_IER, 2)
  EXPECT_MIP(MIP_BOTH)
  EXPECT_CLAIM(CLAIM_S, 1)
  EXPECT_MIP(0)
  EXPECT_CLAIM(CLAIM_M, 0)

  # The line is still high, so completing it makes it pending for both again.
  WRITE(sw, CLAIM_S, 1)
  EXPECT_MIP(MIP_BOTH)
  EXPECT_CLAIM(CLAIM_M, 1)
  EXPECT_CLAIM(CLAIM_S, 0)

  # Lower the line before completing it, so nothing is pending afterwards.
  WRITE(sb, UART_IER, 0)
  WRITE(sw, CLAIM_M, 1)
  EXPECT_MIP(0)
  EXPECT_CLAIM(CLAIM_M, 0)
  EXPECT_CLAIM(CLAIM_S, 0)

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
