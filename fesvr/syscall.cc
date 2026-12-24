// See LICENSE for license details.

#include "config.h"
#include "syscall.h"
#include "htif.h"
#include "byteorder.h"
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <climits>
#include <cerrno>
#include <cstdlib>
#include <cassert>
#include <termios.h>
#include <sstream>
#include <iostream>
#include <algorithm>
#define RISCV_AT_FDCWD -100
#define RISCV_AT_SYMLINK_NOFOLLOW 0x100
#define RISCV_AT_REMOVEDIR        0x200
#define RISCV_AT_SYMLINK_FOLLOW   0x400
#define RISCV_AT_NO_AUTOMOUNT     0x800
#define RISCV_AT_EMPTY_PATH       0x1000

#define RISCV_O_ACCMODE    00000003
#define RISCV_O_RDONLY     00000000
#define RISCV_O_WRONLY     00000001
#define RISCV_O_RDWR       00000002
#define RISCV_O_CREAT      00000100
#define RISCV_O_EXCL       00000200
#define RISCV_O_NOCTTY     00000400
#define RISCV_O_TRUNC      00001000
#define RISCV_O_APPEND     00002000
#define RISCV_O_NONBLOCK   00004000
#define RISCV_O_DSYNC      00010000
#define RISCV_O_ASYNC      00020000
#define RISCV_O_DIRECT     00040000
#define RISCV_O_LARGEFILE  00100000
#define RISCV_O_DIRECTORY  00200000
#define RISCV_O_NOFOLLOW   00400000
#define RISCV_O_NOATIME    01000000
#define RISCV_O_CLOEXEC    02000000
#define RISCV_O_SYNC       04010000

#ifdef __GNUC__
# pragma GCC diagnostic ignored "-Wunused-parameter"
#endif

struct riscv_stat
{
  target_endian<uint64_t> dev;
  target_endian<uint64_t> ino;
  target_endian<uint32_t> mode;
  target_endian<uint32_t> nlink;
  target_endian<uint32_t> uid;
  target_endian<uint32_t> gid;
  target_endian<uint64_t> rdev;
  target_endian<uint64_t> __pad1;
  target_endian<uint64_t> size;
  target_endian<uint32_t> blksize;
  target_endian<uint32_t> __pad2;
  target_endian<uint64_t> blocks;
  target_endian<uint64_t> atime;
  target_endian<uint64_t> __pad3;
  target_endian<uint64_t> mtime;
  target_endian<uint64_t> __pad4;
  target_endian<uint64_t> ctime;
  target_endian<uint64_t> __pad5;
  target_endian<uint32_t> __unused4;
  target_endian<uint32_t> __unused5;

  riscv_stat(const struct stat& s, htif_t* htif)
    : dev(htif->to_target<uint64_t>(s.st_dev)),
      ino(htif->to_target<uint64_t>(s.st_ino)),
      mode(htif->to_target<uint32_t>(s.st_mode)),
      nlink(htif->to_target<uint32_t>(s.st_nlink)),
      uid(htif->to_target<uint32_t>(s.st_uid)),
      gid(htif->to_target<uint32_t>(s.st_gid)),
      rdev(htif->to_target<uint64_t>(s.st_rdev)), __pad1(),
      size(htif->to_target<uint64_t>(s.st_size)),
      blksize(htif->to_target<uint32_t>(s.st_blksize)), __pad2(),
      blocks(htif->to_target<uint64_t>(s.st_blocks)),
      atime(htif->to_target<uint64_t>(s.st_atime)), __pad3(),
      mtime(htif->to_target<uint64_t>(s.st_mtime)), __pad4(),
      ctime(htif->to_target<uint64_t>(s.st_ctime)), __pad5(),
      __unused4(), __unused5() {}
};


struct riscv_statx_timestamp {
    target_endian<int64_t>  tv_sec;
    target_endian<uint32_t> tv_nsec;
    target_endian<int32_t>  __reserved;
};

#ifdef HAVE_STATX
struct riscv_statx
{
    target_endian<uint32_t> mask;
    target_endian<uint32_t> blksize;
    target_endian<uint64_t> attributes;
    target_endian<uint32_t> nlink;
    target_endian<uint32_t> uid;
    target_endian<uint32_t> gid;
    target_endian<uint16_t> mode;
    target_endian<uint16_t> __spare0[1];
    target_endian<uint64_t> ino;
    target_endian<uint64_t> size;
    target_endian<uint64_t> blocks;
    target_endian<uint64_t> attributes_mask;
    struct riscv_statx_timestamp atime;
    struct riscv_statx_timestamp btime;
    struct riscv_statx_timestamp ctime;
    struct riscv_statx_timestamp mtime;
    target_endian<uint32_t> rdev_major;
    target_endian<uint32_t> rdev_minor;
    target_endian<uint32_t> dev_major;
    target_endian<uint32_t> dev_minor;
#ifdef HAVE_STATX_MNT_ID
    target_endian<uint64_t> mnt_id;
    target_endian<uint64_t> __spare2;
    target_endian<uint64_t> __spare3[12];
#else
    target_endian<uint64_t> __spare2[14];
#endif

  riscv_statx(const struct statx& s, htif_t* htif)
    : mask(htif->to_target<uint32_t>(s.stx_mask)),
      blksize(htif->to_target<uint32_t>(s.stx_blksize)),
      attributes(htif->to_target<uint64_t>(s.stx_attributes)),
      nlink(htif->to_target<uint32_t>(s.stx_nlink)),
      uid(htif->to_target<uint32_t>(s.stx_uid)),
      gid(htif->to_target<uint32_t>(s.stx_gid)),
      mode(htif->to_target<uint16_t>(s.stx_mode)), __spare0(),
      ino(htif->to_target<uint64_t>(s.stx_ino)),
      size(htif->to_target<uint64_t>(s.stx_size)),
      blocks(htif->to_target<uint64_t>(s.stx_blocks)),
      attributes_mask(htif->to_target<uint64_t>(s.stx_attributes_mask)),
      atime {
        htif->to_target<int64_t>(s.stx_atime.tv_sec),
        htif->to_target<uint32_t>(s.stx_atime.tv_nsec),
        htif->to_target<int32_t>(0)
      },
      btime {
        htif->to_target<int64_t>(s.stx_btime.tv_sec),
        htif->to_target<uint32_t>(s.stx_btime.tv_nsec),
        htif->to_target<int32_t>(0)
      },
      ctime {
        htif->to_target<int64_t>(s.stx_ctime.tv_sec),
        htif->to_target<uint32_t>(s.stx_ctime.tv_nsec),
        htif->to_target<int32_t>(0)
      },
      mtime {
        htif->to_target<int64_t>(s.stx_mtime.tv_sec),
        htif->to_target<uint32_t>(s.stx_mtime.tv_nsec),
        htif->to_target<int32_t>(0)
      },
      rdev_major(htif->to_target<uint32_t>(s.stx_rdev_major)),
      rdev_minor(htif->to_target<uint32_t>(s.stx_rdev_minor)),
      dev_major(htif->to_target<uint32_t>(s.stx_dev_major)),
      dev_minor(htif->to_target<uint32_t>(s.stx_dev_minor)),
#ifdef HAVE_STATX_MNT_ID
      mnt_id(htif->to_target<uint64_t>(s.stx_mnt_id)),
      __spare2(), __spare3()
#else
      __spare2()
#endif
      {}
};
#endif

syscall_t::syscall_t(htif_t* htif)
  : htif(htif), memif(&htif->memif()), table(2048)
{
  table[17] = &syscall_t::sys_getcwd;
  table[25] = &syscall_t::sys_fcntl;
  table[34] = &syscall_t::sys_mkdirat;
  table[35] = &syscall_t::sys_unlinkat;
  table[37] = &syscall_t::sys_linkat;
  table[38] = &syscall_t::sys_renameat;
  table[46] = &syscall_t::sys_ftruncate;
  table[48] = &syscall_t::sys_faccessat;
  table[49] = &syscall_t::sys_chdir;
  table[52] = &syscall_t::sys_fchmod;
  table[53] = &syscall_t::sys_fchmodat;
  table[56] = &syscall_t::sys_openat;
  table[57] = &syscall_t::sys_close;
  table[62] = &syscall_t::sys_lseek;
  table[63] = &syscall_t::sys_read;
  table[64] = &syscall_t::sys_write;
  table[67] = &syscall_t::sys_pread;
  table[68] = &syscall_t::sys_pwrite;
  table[78] = &syscall_t::sys_readlinkat;
  table[79] = &syscall_t::sys_fstatat;
  table[80] = &syscall_t::sys_fstat;
  table[93] = &syscall_t::sys_exit;
  table[291] = &syscall_t::sys_statx;
  table[1039] = &syscall_t::sys_lstat;
  table[2011] = &syscall_t::sys_getmainvars;

  register_command(0, [this](command_t command) { handle_syscall(command); }, "syscall");

  int stdin_fd = dup(0), stdout_fd0 = dup(1), stdout_fd1 = dup(1);
  if (stdin_fd < 0 || stdout_fd0 < 0 || stdout_fd1 < 0)
    throw std::runtime_error("could not dup stdin/stdout");

  fds_index.push_back(fds.alloc(stdin_fd)); // stdin -> stdin
  fds_index.push_back(fds.alloc(stdout_fd0)); // stdout -> stdout
  fds_index.push_back(fds.alloc(stdout_fd1)); // stderr -> stdout
}

syscall_t::~syscall_t() {
  for (auto i: fds_index) {
    close(fds.lookup(i));
    fds.dealloc(i);
  }
}

std::string syscall_t::do_chroot(const char* fn)
{
  if (!chroot.empty() && *fn == '/')
    return chroot + fn;
  return fn;
}

std::string syscall_t::undo_chroot(const char* fn)
{
  if (chroot.empty())
    return fn;
  if (strncmp(fn, chroot.c_str(), chroot.size()) == 0
      && (chroot.back() == '/' || fn[chroot.size()] == '/'))
    return fn + chroot.size() - (chroot.back() == '/');
  return "/";
}

void syscall_t::handle_syscall(command_t cmd)
{
  if (cmd.payload() & 1) // test pass/fail
  {
    htif->exitcode = cmd.payload();
    if (htif->exit_code())
      std::cerr << "*** FAILED *** (tohost = " << htif->exit_code() << ")" << std::endl;
    return;
  }
  else // proxied system call
    dispatch(cmd.payload());

  cmd.respond(1);
}

reg_t syscall_t::sys_exit(reg_t code, reg_t a1, reg_t a2, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  htif->htif_exit(code << 1 | 1);
  return 0;
}

static reg_t sysret_errno(sreg_t ret)
{
  return ret == -1 ? -errno : ret;
}

static const reg_t max_rw_chunk = 1 << 20;

template <typename F>
static reg_t chunked_rw(reg_t len, F xfer)
{
  reg_t done = 0;
  do {
    reg_t n = std::min(len - done, max_rw_chunk);
    ssize_t ret = xfer(done, n);
    if (ret < 0)
      return done ? done : sysret_errno(ret);
    done += ret;
    if ((reg_t)ret < n)
      break;
  } while (done < len);
  return done;
}

static reg_t read_path(memif_t* memif, reg_t addr, reg_t len, std::vector<char>& path)
{
  if (len > PATH_MAX)
    return -ENAMETOOLONG;
  path.resize(len);
  memif->read(addr, len, path.data());
  if (len == 0 || !memchr(path.data(), 0, len))
    return -EINVAL;
  return 0;
}

reg_t syscall_t::sys_read(reg_t fd, reg_t pbuf, reg_t len, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<char> buf(std::min(len, max_rw_chunk));
  int hostfd = fds.lookup(fd);
  return chunked_rw(len, [&](reg_t offset, reg_t n) {
    ssize_t ret = read(hostfd, buf.data(), n);
    if (ret > 0)
      memif->write(pbuf + offset, ret, buf.data());
    return ret;
  });
}

reg_t syscall_t::sys_pread(reg_t fd, reg_t pbuf, reg_t len, reg_t off, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<char> buf(std::min(len, max_rw_chunk));
  int hostfd = fds.lookup(fd);
  return chunked_rw(len, [&](reg_t offset, reg_t n) {
    ssize_t ret = pread(hostfd, buf.data(), n, off + offset);
    if (ret > 0)
      memif->write(pbuf + offset, ret, buf.data());
    return ret;
  });
}

reg_t syscall_t::sys_write(reg_t fd, reg_t pbuf, reg_t len, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<char> buf(std::min(len, max_rw_chunk));
  int hostfd = fds.lookup(fd);
  return chunked_rw(len, [&](reg_t offset, reg_t n) {
    memif->read(pbuf + offset, n, buf.data());
    return write(hostfd, buf.data(), n);
  });
}

reg_t syscall_t::sys_pwrite(reg_t fd, reg_t pbuf, reg_t len, reg_t off, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<char> buf(std::min(len, max_rw_chunk));
  int hostfd = fds.lookup(fd);
  return chunked_rw(len, [&](reg_t offset, reg_t n) {
    memif->read(pbuf + offset, n, buf.data());
    return pwrite(hostfd, buf.data(), n, off + offset);
  });
}

reg_t syscall_t::sys_close(reg_t fd, reg_t a1, reg_t a2, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  if (close(fds.lookup(fd)) < 0)
    return sysret_errno(-1);
  fds.dealloc(fd);
  return 0;
}

reg_t syscall_t::sys_lseek(reg_t fd, reg_t ptr, reg_t dir, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  return sysret_errno(lseek(fds.lookup(fd), ptr, dir));
}

reg_t syscall_t::sys_fstat(reg_t fd, reg_t pbuf, reg_t a2, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  struct stat buf;
  reg_t ret = sysret_errno(fstat(fds.lookup(fd), &buf));
  if (ret == 0)
  {
    riscv_stat rbuf(buf, htif);
    memif->write(pbuf, sizeof(rbuf), &rbuf);
  }
  return ret;
}

static constexpr struct {
  reg_t riscv;
  int host;
} open_flag_map[] = {
  {RISCV_O_CREAT,     O_CREAT},
  {RISCV_O_EXCL,      O_EXCL},
  {RISCV_O_NOCTTY,    O_NOCTTY},
  {RISCV_O_TRUNC,     O_TRUNC},
  {RISCV_O_APPEND,    O_APPEND},
  {RISCV_O_NONBLOCK,  O_NONBLOCK},
  {RISCV_O_SYNC,      O_SYNC},
#ifdef O_DSYNC
  {RISCV_O_DSYNC,     O_DSYNC},
#endif
#ifdef O_ASYNC
  {RISCV_O_ASYNC,     O_ASYNC},
#endif
#ifdef O_DIRECT
  {RISCV_O_DIRECT,    O_DIRECT},
#endif
#ifdef O_LARGEFILE
  {RISCV_O_LARGEFILE, O_LARGEFILE},
#endif
#ifdef O_DIRECTORY
  {RISCV_O_DIRECTORY, O_DIRECTORY},
#endif
#ifdef O_NOFOLLOW
  {RISCV_O_NOFOLLOW,  O_NOFOLLOW},
#endif
#ifdef O_NOATIME
  {RISCV_O_NOATIME,   O_NOATIME},
#endif
#ifdef O_CLOEXEC
  {RISCV_O_CLOEXEC,   O_CLOEXEC},
#endif
};

static constexpr bool open_flags_need_translation()
{
  if (RISCV_O_ACCMODE != O_ACCMODE || RISCV_O_RDONLY != O_RDONLY ||
      RISCV_O_WRONLY != O_WRONLY || RISCV_O_RDWR != O_RDWR)
    return true;
  for (const auto& m : open_flag_map)
    if (m.riscv != static_cast<reg_t>(m.host))
      return true;
  return false;
}

static int to_host_open_flags(reg_t flags)
{
  if constexpr (!open_flags_need_translation())
    return flags;

  int host_flags = 0;
  switch (flags & RISCV_O_ACCMODE)
  {
    case RISCV_O_RDONLY: host_flags |= O_RDONLY; break;
    case RISCV_O_WRONLY: host_flags |= O_WRONLY; break;
    case RISCV_O_RDWR:   host_flags |= O_RDWR;   break;
  }
  for (const auto& m : open_flag_map)
  {
    if ((flags & m.riscv) == m.riscv)
    {
      host_flags |= m.host;
      flags &= ~m.riscv;
    }
  }
  return host_flags;
}

static reg_t from_host_open_flags(int flags)
{
  if constexpr (!open_flags_need_translation())
    return flags;

  reg_t riscv_flags = 0;
  switch (flags & O_ACCMODE)
  {
    case O_RDONLY: riscv_flags |= RISCV_O_RDONLY; break;
    case O_WRONLY: riscv_flags |= RISCV_O_WRONLY; break;
    case O_RDWR:   riscv_flags |= RISCV_O_RDWR;   break;
  }
  for (const auto& m : open_flag_map)
  {
    if ((flags & m.host) == m.host)
    {
      riscv_flags |= m.riscv;
      flags &= ~m.host;
    }
  }
  return riscv_flags;
}

reg_t syscall_t::sys_fcntl(reg_t fd, reg_t cmd, reg_t arg, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  // Pass through only commands whose argument is a plain integer; others,
  // such as F_GETLK, take a pointer that the host would dereference
  if (cmd != F_GETFD && cmd != F_SETFD && cmd != F_GETFL && cmd != F_SETFL)
    return -EINVAL;
  if (cmd == F_SETFL)
    arg = to_host_open_flags(arg);
  int ret = fcntl(fds.lookup(fd), cmd, arg);
  if (ret < 0)
    return sysret_errno(ret);
  if (cmd == F_GETFL)
    return from_host_open_flags(ret);
  return ret;
}

reg_t syscall_t::sys_ftruncate(reg_t fd, reg_t len, reg_t a2, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  return sysret_errno(ftruncate(fds.lookup(fd), len));
}

reg_t syscall_t::sys_lstat(reg_t pname, reg_t len, reg_t pbuf, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<char> name;
  if (reg_t err = read_path(memif, pname, len, name))
    return err;

  struct stat buf;
  reg_t ret = sysret_errno(lstat(do_chroot(name.data()).c_str(), &buf));
  if (ret == 0)
  {
    riscv_stat rbuf(buf, htif);
    memif->write(pbuf, sizeof(rbuf), &rbuf);
  }
  return ret;
}

reg_t syscall_t::sys_statx(reg_t fd, reg_t pname, reg_t len, reg_t flags, reg_t mask, reg_t pbuf, reg_t a6)
{
#ifndef HAVE_STATX
  return -ENOSYS;
#else
  std::vector<char> name;
  if (reg_t err = read_path(memif, pname, len, name))
    return err;

  struct statx buf;
  reg_t ret = sysret_errno(statx(fds.lookup(fd), do_chroot(name.data()).c_str(), flags, mask, &buf));
  if (ret == 0)
  {
    riscv_statx rbuf(buf, htif);
    memif->write(pbuf, sizeof(rbuf), &rbuf);
  }
  return ret;
#endif
}

#define AT_SYSCALL(syscall, fd, name, ...) \
  (syscall(fds.lookup(fd), do_chroot(name).c_str(), __VA_ARGS__))

reg_t syscall_t::sys_openat(reg_t dirfd, reg_t pname, reg_t len, reg_t flags, reg_t mode, reg_t a5, reg_t a6)
{
  std::vector<char> name;
  if (reg_t err = read_path(memif, pname, len, name))
    return err;
  int fd = sysret_errno(AT_SYSCALL(openat, dirfd, name.data(), to_host_open_flags(flags), mode));
  if (fd < 0)
    return sysret_errno(-1);
  return fds.alloc(fd);
}

reg_t syscall_t::sys_fstatat(reg_t dirfd, reg_t pname, reg_t len, reg_t pbuf, reg_t flags, reg_t a5, reg_t a6)
{
  std::vector<char> name;
  if (reg_t err = read_path(memif, pname, len, name))
    return err;

  int host_flags = 0;
  if (flags & RISCV_AT_SYMLINK_NOFOLLOW) {
    host_flags |= AT_SYMLINK_NOFOLLOW;
    flags &= ~reg_t(RISCV_AT_SYMLINK_NOFOLLOW);
  }
#ifdef AT_NO_AUTOMOUNT
  if (flags & RISCV_AT_NO_AUTOMOUNT) {
    host_flags |= AT_NO_AUTOMOUNT;
    flags &= ~reg_t(RISCV_AT_NO_AUTOMOUNT);
  }
#endif
#ifdef AT_EMPTY_PATH
  if (flags & RISCV_AT_EMPTY_PATH) {
    host_flags |= AT_EMPTY_PATH;
    flags &= ~reg_t(RISCV_AT_EMPTY_PATH);
  }
#endif
  if (flags != 0)
    return -EINVAL;

  struct stat buf;
  reg_t ret = sysret_errno(AT_SYSCALL(fstatat, dirfd, name.data(), &buf, host_flags));
  if (ret == 0)
  {
    riscv_stat rbuf(buf, htif);
    memif->write(pbuf, sizeof(rbuf), &rbuf);
  }
  return ret;
}

reg_t syscall_t::sys_faccessat(reg_t dirfd, reg_t pname, reg_t len, reg_t mode, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<char> name;
  if (reg_t err = read_path(memif, pname, len, name))
    return err;
  return sysret_errno(AT_SYSCALL(faccessat, dirfd, name.data(), mode, 0));
}

reg_t syscall_t::sys_fchmod(reg_t fd, reg_t mode, reg_t a2, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  return sysret_errno(fchmod(fds.lookup(fd), mode));
}

reg_t syscall_t::sys_fchmodat(reg_t dirfd, reg_t pname, reg_t len, reg_t mode, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<char> name;
  if (reg_t err = read_path(memif, pname, len, name))
    return err;
  return sysret_errno(AT_SYSCALL(fchmodat, dirfd, name.data(), mode, 0));
}

reg_t syscall_t::sys_renameat(reg_t odirfd, reg_t popath, reg_t olen, reg_t ndirfd, reg_t pnpath, reg_t nlen, reg_t a6)
{
  std::vector<char> opath, npath;
  if (reg_t err = read_path(memif, popath, olen, opath))
    return err;
  if (reg_t err = read_path(memif, pnpath, nlen, npath))
    return err;
  return sysret_errno(renameat(fds.lookup(odirfd), do_chroot(opath.data()).c_str(),
                               fds.lookup(ndirfd), do_chroot(npath.data()).c_str()));
}

reg_t syscall_t::sys_linkat(reg_t odirfd, reg_t poname, reg_t olen, reg_t ndirfd, reg_t pnname, reg_t nlen, reg_t flags)
{
  std::vector<char> oname, nname;
  if (reg_t err = read_path(memif, poname, olen, oname))
    return err;
  if (reg_t err = read_path(memif, pnname, nlen, nname))
    return err;

  int host_flags = 0;
  if (flags & RISCV_AT_SYMLINK_FOLLOW) {
    host_flags |= AT_SYMLINK_FOLLOW;
    flags &= ~reg_t(RISCV_AT_SYMLINK_FOLLOW);
  }
#ifdef AT_EMPTY_PATH
  if (flags & RISCV_AT_EMPTY_PATH) {
    host_flags |= AT_EMPTY_PATH;
    flags &= ~reg_t(RISCV_AT_EMPTY_PATH);
  }
#endif
  if (flags != 0)
    return -EINVAL;

  return sysret_errno(linkat(fds.lookup(odirfd), do_chroot(oname.data()).c_str(),
                             fds.lookup(ndirfd), do_chroot(nname.data()).c_str(),
                             host_flags));
}

reg_t syscall_t::sys_unlinkat(reg_t dirfd, reg_t pname, reg_t len, reg_t flags, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<char> name;
  if (reg_t err = read_path(memif, pname, len, name))
    return err;

  int host_flags = 0;
  if (flags & RISCV_AT_REMOVEDIR) {
    host_flags |= AT_REMOVEDIR;
    flags &= ~reg_t(RISCV_AT_REMOVEDIR);
  }
  if (flags != 0)
    return -EINVAL;

  return sysret_errno(AT_SYSCALL(unlinkat, dirfd, name.data(), host_flags));
}

reg_t syscall_t::sys_mkdirat(reg_t dirfd, reg_t pname, reg_t len, reg_t mode, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<char> name;
  if (reg_t err = read_path(memif, pname, len, name))
    return err;
  return sysret_errno(AT_SYSCALL(mkdirat, dirfd, name.data(), mode));
}

reg_t syscall_t::sys_getcwd(reg_t pbuf, reg_t size, reg_t a2, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  char buf[PATH_MAX];
  char* ret = getcwd(buf, sizeof(buf));
  if (ret == NULL)
    return sysret_errno(-1);
  std::string tmp = undo_chroot(buf);
  if (size <= tmp.size())
    return -ERANGE;
  memif->write(pbuf, tmp.size() + 1, tmp.data());
  return tmp.size() + 1;
}

reg_t syscall_t::sys_getmainvars(reg_t pbuf, reg_t limit, reg_t a2, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  std::vector<std::string> args = htif->target_args();
  std::vector<target_endian<uint64_t>> words(args.size() + 3);
  words[0] = htif->to_target<uint64_t>(args.size());
  words[args.size()+1] = target_endian<uint64_t>::zero; // argv[argc] = NULL
  words[args.size()+2] = target_endian<uint64_t>::zero; // envp[0] = NULL

  size_t sz = (args.size() + 3) * sizeof(words[0]);
  for (size_t i = 0; i < args.size(); i++)
  {
    words[i+1] = htif->to_target<uint64_t>(sz + pbuf);
    sz += args[i].length() + 1;
  }

  std::vector<char> bytes(sz);
  memcpy(bytes.data(), words.data(), sizeof(words[0]) * words.size());
  for (size_t i = 0; i < args.size(); i++)
    strcpy(&bytes[htif->from_target(words[i+1]) - pbuf], args[i].c_str());

  if (bytes.size() > limit)
    return -ENOMEM;

  memif->write(pbuf, bytes.size(), bytes.data());
  return 0;
}

reg_t syscall_t::sys_chdir(reg_t path, reg_t a1, reg_t a2, reg_t a3, reg_t a4, reg_t a5, reg_t a6)
{
  size_t size = 0;
  while (memif->read_uint8(path + size++)) {
    if (size >= PATH_MAX)
      return -ENAMETOOLONG;
  }
  std::vector<char> buf(size);
  for (size_t offset = 0;; offset++)
  {
    buf[offset] = memif->read_uint8(path + offset);
    if (!buf[offset])
      break;
  }
  return sysret_errno(chdir(do_chroot(buf.data()).c_str()));
}

void syscall_t::dispatch(reg_t mm)
{
  target_endian<reg_t> magicmem[8];
  memif->read(mm, sizeof(magicmem), magicmem);

  reg_t n = htif->from_target(magicmem[0]);
  if (n >= table.size() || !table[n])
    throw std::runtime_error("bad syscall #" + std::to_string(n));

  magicmem[0] = htif->to_target((this->*table[n])(htif->from_target(magicmem[1]), htif->from_target(magicmem[2]), htif->from_target(magicmem[3]), htif->from_target(magicmem[4]), htif->from_target(magicmem[5]), htif->from_target(magicmem[6]), htif->from_target(magicmem[7])));

  memif->write(mm, sizeof(magicmem), magicmem);
}

reg_t fds_t::alloc(int fd)
{
  reg_t i;
  for (i = 0; i < fds.size(); i++)
    if (fds[i] == -1)
      break;

  if (i == fds.size())
    fds.resize(i+1);

  fds[i] = fd;
  return i;
}

void fds_t::dealloc(reg_t fd)
{
  fds[fd] = -1;
}

int fds_t::lookup(reg_t fd)
{
  if (int(fd) == RISCV_AT_FDCWD)
    return AT_FDCWD;
  return fd >= fds.size() ? -1 : fds[fd];
}

void syscall_t::set_chroot(const char* where)
{
  char buf1[PATH_MAX], buf2[PATH_MAX];

  if (getcwd(buf1, sizeof(buf1)) == NULL
      || chdir(where) != 0
      || getcwd(buf2, sizeof(buf2)) == NULL
      || chdir(buf1) != 0)
  {
    fprintf(stderr, "could not chroot to %s\n", where);
    exit(-1);
  }

  chroot = buf2;
}

reg_t syscall_t::sys_readlinkat(reg_t dirfd, reg_t ppathname, reg_t ppathname_size,
                                reg_t pbuf, reg_t bufsiz, reg_t a5, reg_t a6)
{
  std::vector<char> pathname;
  if (reg_t err = read_path(memif, ppathname, ppathname_size, pathname))
    return err;

  bufsiz = std::min<reg_t>(bufsiz, PATH_MAX);
  std::vector<char> buf(bufsiz);
  ssize_t ret = sysret_errno(AT_SYSCALL(readlinkat, dirfd, pathname.data(), buf.data(), bufsiz));
  if (ret > 0)
    memif->write(pbuf, ret, buf.data());
  return ret;
}
