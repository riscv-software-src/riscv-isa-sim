// See LICENSE for license details.

#include "config.h"
#include "elf.h"
#include "memif.h"
#include "byteorder.h"
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <cassert>
#include <unistd.h>
#include <stdexcept>
#include <cstdlib>
#include <cstdio>
#include <vector>
#include <map>
#include <algorithm>
#include <cerrno>

static void validate_offset(size_t size, reg_t offset, reg_t len, const char* what)
{
  if (offset > size || len > size - offset)
    throw std::invalid_argument(std::string("Specified ELF has an invalid ") + what);
}

std::map<std::string, uint64_t> load_elf(const char* fn, memif_t* memif, reg_t* entry,
                                         reg_t load_offset, unsigned required_xlen = 0)
{
  int fd = open(fn, O_RDONLY);
  struct stat s;
  if (fd == -1)
      throw std::invalid_argument(std::string("Specified ELF can't be opened: ") + strerror(errno));
  if (fstat(fd, &s) < 0) {
    int err = errno;
    close(fd);
    throw std::invalid_argument(std::string(fn) + ": can't stat: " + strerror(err));
  }
  size_t size = s.st_size;

  char* buf = (char*)mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (buf == MAP_FAILED) {
    int err = errno;
    close(fd);
    throw std::invalid_argument(std::string("Specified ELF can't be mapped: ") + strerror(err));
  }
  close(fd);

  if (size < sizeof(Elf64_Ehdr))
    throw std::invalid_argument(std::string(fn) + ": too short to be an ELF file");
  const Elf64_Ehdr* eh64 = (const Elf64_Ehdr*)buf;
  if (!IS_ELF32(*eh64) && !IS_ELF64(*eh64))
    throw std::invalid_argument(std::string(fn) + ": not a 32- or 64-bit ELF file");
  unsigned xlen = IS_ELF32(*eh64) ? 32 : 64;
  if (required_xlen != 0 && required_xlen != xlen) {
    throw incompat_xlen(required_xlen, xlen);
  }
  if (!IS_ELFLE(*eh64) && !IS_ELFBE(*eh64))
    throw std::invalid_argument(std::string(fn) + ": ELF data encoding is neither little nor big endian");
  if (!IS_ELF_EXEC(*eh64) && !IS_ELF_DYN(*eh64))
    throw std::invalid_argument(std::string(fn) + ": ELF file is not an executable (ET_EXEC or ET_DYN)");
  if (!IS_ELF_RISCV(*eh64) && !IS_ELF_EM_NONE(*eh64))
    throw std::invalid_argument(std::string(fn) + ": ELF file is not for RISC-V");
  if (!IS_ELF_VCURRENT(*eh64))
    throw std::invalid_argument(std::string(fn) + ": unsupported ELF version");

  if (IS_ELF_EXEC(*eh64)) {
    load_offset = 0;
  }

  std::vector<uint8_t> zeros;
  const size_t zero_chunk = 1 << 20;
  std::map<std::string, uint64_t> symbols;

#define LOAD_ELF(ehdr_t, phdr_t, shdr_t, sym_t, bswap)                         \
  do {                                                                         \
    ehdr_t* eh = (ehdr_t*)buf;                                                 \
    validate_offset(size, bswap(eh->e_phoff),                                  \
                    bswap(eh->e_phnum) * sizeof(phdr_t),                       \
                    "program header table");                                   \
    phdr_t* ph = (phdr_t*)(buf + bswap(eh->e_phoff));                          \
    if (bswap(eh->e_shnum) && bswap(eh->e_shstrndx) >= bswap(eh->e_shnum))     \
      throw std::invalid_argument(std::string(fn) +                            \
                                  ": ELF e_shstrndx is out of range");         \
    *entry = bswap(eh->e_entry) + load_offset;                                 \
    for (unsigned i = 0; i < bswap(eh->e_phnum); i++) {                        \
      if (bswap(ph[i].p_type) == PT_LOAD && bswap(ph[i].p_memsz)) {            \
        reg_t load_addr = bswap(ph[i].p_paddr) + load_offset;                  \
        if (bswap(ph[i].p_memsz) < bswap(ph[i].p_filesz))                      \
          throw std::invalid_argument("Specified ELF has a segment whose "     \
                                      "p_memsz is less than its p_filesz");    \
        if (bswap(ph[i].p_filesz)) {                                           \
          validate_offset(size, bswap(ph[i].p_offset), bswap(ph[i].p_filesz),  \
                          "segment offset or size");                           \
          memif->write(load_addr, bswap(ph[i].p_filesz),                       \
                       (uint8_t*)buf + bswap(ph[i].p_offset));                 \
        }                                                                      \
        if (size_t pad = bswap(ph[i].p_memsz) - bswap(ph[i].p_filesz)) {       \
          zeros.resize(std::min(pad, zero_chunk));                             \
          reg_t pad_addr = load_addr + bswap(ph[i].p_filesz);                  \
          for (size_t done = 0; done < pad; done += zeros.size())              \
            memif->write(pad_addr + done, std::min(pad - done, zeros.size()),  \
                         zeros.data());                                        \
        }                                                                      \
      }                                                                        \
    }                                                                          \
    if (bswap(eh->e_shnum) == 0)                                               \
      break;                                                                   \
    validate_offset(size, bswap(eh->e_shoff),                                  \
                    bswap(eh->e_shnum) * sizeof(shdr_t),                       \
                    "section header table");                                   \
    shdr_t* sh = (shdr_t*)(buf + bswap(eh->e_shoff));                          \
    assert(bswap(eh->e_shstrndx) < bswap(eh->e_shnum));                        \
    validate_offset(size, bswap(sh[bswap(eh->e_shstrndx)].sh_offset),          \
                    bswap(sh[bswap(eh->e_shstrndx)].sh_size),                  \
                    "section name string table");                              \
    char* shstrtab = buf + bswap(sh[bswap(eh->e_shstrndx)].sh_offset);         \
    unsigned strtabidx = 0, symtabidx = 0;                                     \
    for (unsigned i = 0; i < bswap(eh->e_shnum); i++) {                        \
      if (bswap(sh[i].sh_type) == SHT_NULL) continue;                          \
      unsigned max_len =                                                       \
          bswap(sh[bswap(eh->e_shstrndx)].sh_size) - bswap(sh[i].sh_name);     \
      if (bswap(sh[i].sh_name) >= bswap(sh[bswap(eh->e_shstrndx)].sh_size) ||  \
          strnlen(shstrtab + bswap(sh[i].sh_name), max_len) >= max_len)        \
        throw std::invalid_argument(std::string(fn) +                          \
                                    ": ELF section name is out of range");     \
      if (bswap(sh[i].sh_type) & SHT_NOBITS) continue;                         \
      validate_offset(size, bswap(sh[i].sh_offset), bswap(sh[i].sh_size),      \
                      "section offset or size");                               \
      if (strcmp(shstrtab + bswap(sh[i].sh_name), ".strtab") == 0)             \
        strtabidx = i;                                                         \
      if (strcmp(shstrtab + bswap(sh[i].sh_name), ".symtab") == 0)             \
        symtabidx = i;                                                         \
    }                                                                          \
    if (strtabidx && symtabidx) {                                              \
      char* strtab = buf + bswap(sh[strtabidx].sh_offset);                     \
      sym_t* sym = (sym_t*)(buf + bswap(sh[symtabidx].sh_offset));             \
      for (unsigned i = 0; i < bswap(sh[symtabidx].sh_size) / sizeof(sym_t);   \
           i++) {                                                              \
        unsigned max_len =                                                     \
            bswap(sh[strtabidx].sh_size) - bswap(sym[i].st_name);              \
        if (bswap(sym[i].st_name) >= bswap(sh[strtabidx].sh_size) ||           \
            strnlen(strtab + bswap(sym[i].st_name), max_len) >= max_len)       \
          throw std::invalid_argument(std::string(fn) +                        \
                                      ": ELF symbol name is out of range");    \
        symbols[strtab + bswap(sym[i].st_name)] = bswap(sym[i].st_value) + load_offset;      \
      }                                                                        \
    }                                                                          \
  } while (0)

  if (IS_ELFLE(*eh64)) {
    if (memif->get_target_endianness() != endianness_little) {
      throw std::invalid_argument("Specified ELF is little endian, but system uses a big-endian memory system. Rerun without --big-endian");
    }
    if (IS_ELF32(*eh64))
      LOAD_ELF(Elf32_Ehdr, Elf32_Phdr, Elf32_Shdr, Elf32_Sym, from_le);
    else
      LOAD_ELF(Elf64_Ehdr, Elf64_Phdr, Elf64_Shdr, Elf64_Sym, from_le);
  } else {
#ifndef RISCV_ENABLE_DUAL_ENDIAN
    throw std::invalid_argument("Specified ELF is big endian.  Configure with --enable-dual-endian to enable support");
#else
    if (memif->get_target_endianness() != endianness_big) {
      throw std::invalid_argument("Specified ELF is big endian, but system uses a little-endian memory system. Rerun with --big-endian");
    }
    if (IS_ELF32(*eh64))
      LOAD_ELF(Elf32_Ehdr, Elf32_Phdr, Elf32_Shdr, Elf32_Sym, from_be);
    else
      LOAD_ELF(Elf64_Ehdr, Elf64_Phdr, Elf64_Shdr, Elf64_Sym, from_be);
#endif
  }

  munmap(buf, size);

  return symbols;
}
