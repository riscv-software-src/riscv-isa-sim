# With AIA, reading sireg* from VS-mode raises a virtual-instruction exception
# when vsiselect holds the number of an inaccessible register, and an
# illegal-instruction exception when it holds a reserved value.

#define ILLEGAL_INSTRUCTION 2
#define VIRTUAL_INSTRUCTION 22

# binutils 2.42 doesn't know the name sireg2
#define CSR_SIREG2 0x152
#define MSTATUS_MPP_S (1 << 11)
#define MSTATUS_MPV (1 << 39)

.macro check value, cause
  li t0, \value
  csrw vsiselect, t0
  li s0, \cause
  la t0, read_sireg
  jal enter_vs_mode
  la t0, read_sireg2
  jal enter_vs_mode
.endm

.section .text.init
.globl _start
_start:
  la t0, trap
  csrw mtvec, t0

  check 0x02f, ILLEGAL_INSTRUCTION
  check 0x030, VIRTUAL_INSTRUCTION
  check 0x03f, VIRTUAL_INSTRUCTION
  check 0x040, ILLEGAL_INSTRUCTION
  check 0x06f, ILLEGAL_INSTRUCTION
  check 0x070, VIRTUAL_INSTRUCTION
  check 0x0ff, VIRTUAL_INSTRUCTION
  check 0x100, ILLEGAL_INSTRUCTION

  li t1, 1
  j exit

enter_vs_mode:
  csrw mepc, t0
  li t0, MSTATUS_MPV | MSTATUS_MPP_S
  csrw mstatus, t0
  mret

read_sireg:
  csrr t0, sireg
  ecall

read_sireg2:
  csrr t0, CSR_SIREG2
  ecall

.balign 4
trap:
  csrr t0, mcause
  bne t0, s0, fail
  ret

fail:
  li t1, 3

exit:
  la t0, tohost
  sd t1, 0(t0)
1:
  j 1b

.section .tohost,"aw",@progbits
.balign 64
.globl tohost
tohost:
  .dword 0
.balign 64
.globl fromhost
fromhost:
  .dword 0
