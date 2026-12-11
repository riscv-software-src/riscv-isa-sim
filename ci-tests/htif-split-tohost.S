# See LICENSE for license details.

# On RV32, a 64-bit tohost write takes two 32-bit stores. HTIF polls tohost
# after every INTERLEAVE (5000) instructions, so this test places the store of
# the low half at the end of one batch and the store of the high half at the
# start of the next, then checks that the console command still works.

#define INTERLEAVE 5000

.option norvc
.section .text.init
.globl _start
_start:
  la a0, tohost
  li a1, 0x46                 # low half: the character 'F'
  li a2, 0x01010000           # high half: device 1 (console), command 1 (putchar)
  li a3, INTERLEAVE
  la t1, sled_end

  # minstret counts every instruction retired so far, boot ROM included.
  # Run 1 to INTERLEAVE nops so that the low-half store below retires as
  # instruction number INTERLEAVE * k. The 8 is the number of instructions
  # from the csrr to that store, not counting the nops.
  csrr t0, minstret
  addi t0, t0, 8
  remu t0, t0, a3
  sub t0, a3, t0
  slli t0, t0, 2
  sub t1, t1, t0
  jr t1
  .rept INTERLEAVE
  nop
  .endr
sled_end:
  sw a1, 0(a0)
  sw a2, 4(a0)

  # Wait for the host to take the command, then report success.
1:
  lw t0, 0(a0)
  bnez t0, 1b
  li t0, 1
  sw t0, 0(a0)
1:
  j 1b

.section .tohost, "aw", @progbits
.balign 64
.globl tohost
tohost:
  .dword 0
.globl fromhost
fromhost:
  .dword 0
