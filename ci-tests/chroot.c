// Run with +chroot=DIR, where DIR contains sub/file. The guest must find it at
// /sub/file, whichever system call the path is passed to.
//
// This is a bare-metal M-mode program. It exits with the number of the first
// check that fails.

#include <stdint.h>

#define AT_FDCWD (-100)

#define SYS_linkat 37
#define SYS_renameat 38
#define SYS_chdir 49
#define SYS_openat 56

extern volatile uint64_t tohost, fromhost;

static int64_t proxy_syscall(uint64_t n, uint64_t a0, uint64_t a1, uint64_t a2,
                             uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
  static volatile uint64_t magicmem[8] __attribute__((aligned(64)));
  const uint64_t args[8] = {n, a0, a1, a2, a3, a4, a5, a6};

  for (int i = 0; i < 8; i++)
    magicmem[i] = args[i];

  tohost = (uintptr_t)magicmem;
  while (fromhost == 0)
    ;
  fromhost = 0;

  return magicmem[0];
}

// A path is passed as its address and its size
#define PATH(s) (uintptr_t)(s), sizeof(s)

#define openat(dir, path) proxy_syscall(SYS_openat, dir, PATH(path), 0, 0, 0, 0)
#define linkat(dir, from, to) proxy_syscall(SYS_linkat, dir, PATH(from), dir, PATH(to), 0)
#define renameat(dir, from, to) proxy_syscall(SYS_renameat, dir, PATH(from), dir, PATH(to), 0)
#define chdir(path) proxy_syscall(SYS_chdir, (uintptr_t)(path), 0, 0, 0, 0, 0, 0)

int main(void)
{
  int64_t dir = openat(AT_FDCWD, "/sub");
  if (dir < 0)
    return 1;

  // The host ignores dir when the path is absolute
  if (openat(dir, "file") < 0)
    return 2;
  if (openat(dir, "/sub/file") < 0)
    return 3;
  if (linkat(dir, "/sub/file", "/sub/link") != 0)
    return 4;
  if (renameat(dir, "/sub/link", "/sub/moved") != 0)
    return 5;
  if (openat(dir, "moved") < 0)
    return 6;

  if (chdir("/sub") != 0)
    return 7;
  if (openat(AT_FDCWD, "file") < 0)
    return 8;
  if (chdir("/") != 0)
    return 9;
  if (openat(AT_FDCWD, "sub/file") < 0)
    return 10;

  return 0;
}

__asm__(".pushsection .text.init, \"ax\"\n"
        ".globl _start\n"
        "_start:\n"
        ".option push\n"
        ".option norelax\n"
        "  la gp, __global_pointer$\n"
        ".option pop\n"
        "  la sp, stack_top\n"
        "  call main\n"
        "  slli a0, a0, 1\n"
        "  ori a0, a0, 1\n"
        "  la t0, tohost\n"
        "  sd a0, 0(t0)\n"
        "1:\n"
        "  j 1b\n"
        ".popsection\n"
        ".pushsection .tohost, \"aw\", @progbits\n"
        ".globl tohost\n"
        ".globl fromhost\n"
        ".p2align 3\n"
        "tohost: .dword 0\n"
        "fromhost: .dword 0\n"
        ".popsection\n"
        ".pushsection .bss\n"
        ".p2align 4\n"
        "  .skip 4096\n"
        "stack_top:\n"
        ".popsection\n");
