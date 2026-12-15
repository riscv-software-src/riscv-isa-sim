# A load address trigger on an AMO must fire before the Store/AMO
# address-misaligned exception that the same AMO would raise (#1841).

# mcontrol6: m = 1, load = 1, action = 0 (breakpoint exception).
#define MCONTROL6_LOAD_M ((6 << (__riscv_xlen - 4)) | (1 << 6) | (1 << 0))
#define CAUSE_BREAKPOINT 3

  .section .text.init
  .globl _start
_start:
  lla t0, handler
  csrw mtvec, t0
  li t0, MCONTROL6_LOAD_M
  csrw tdata1, t0
  lla a0, data + 1          # misaligned for amoadd.w
  csrw tdata2, a0
  csrsi mstatus, 8          # MIE = 1, so the trigger can fire in M-mode
  amoadd.w zero, zero, (a0)
  j fail                    # the AMO must trap

  .balign 4
handler:
  csrr t0, mcause
  li t1, CAUSE_BREAKPOINT
  bne t0, t1, fail
  li t1, 1
  j exit
fail:
  li t1, 3
exit:
  lla t0, tohost
  sw t1, 0(t0)
1:
  j 1b

  .data
  .balign 8
data:
  .dword 0

.section .tohost,"aw",@progbits
.globl tohost
tohost:
  .dword 0
.globl fromhost
fromhost:
  .dword 0
