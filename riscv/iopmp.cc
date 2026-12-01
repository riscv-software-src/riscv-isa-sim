// See LICENSE for license details.

#include "devices.h"
#include "mmu.h"
#include <cstring>

#define IOPMP_VERSION        0x0000
#define IOPMP_IMPLEMENTATION 0x0004
#define IOPMP_HWCFG0         0x0008
#define IOPMP_HWCFG1         0x000c
#define IOPMP_ENTRYOFFSET    0x002c
#define IOPMP_MDLCK          0x0040
#define IOPMP_MDLCKH         0x0044
#define IOPMP_MDCFGLCK       0x0048
#define IOPMP_ENTRYLCK       0x004c
#define IOPMP_ERR_CFG        0x0060
#define IOPMP_ERR_INFO       0x0064
#define IOPMP_ERR_REQADDR    0x0068
#define IOPMP_ERR_REQADDRH   0x006c
#define IOPMP_ERR_REQID      0x0070
#define IOPMP_MDCFG_BASE     0x0800
#define IOPMP_SRCMD_BASE     0x1000
#define IOPMP_SRCMD_STRIDE   32
#define IOPMP_ENTRY_STRIDE   16

#define IOPMP_SPECVER        0x08

#define IOPMP_MAX_RRID_NUM   65535
#define IOPMP_MAX_MD_NUM     63
#define IOPMP_MAX_ENTRY_NUM  65535
// MD 0 ~ 30 are in SRCMD_EN and MDLCK, the others in SRCMD_ENH and MDLCKH
#define SRCMD_EN_MD_NUM      31

#define HWCFG0_ENABLE        (1u << 0)
#define HWCFG0_ADDRH_EN      (1u << 30)
#define HWCFG0_TOR_EN        (1u << 31)
#define LCK_L                (1u << 0)
#define ERR_CFG_IE           (1u << 1)
#define ERR_INFO_V           (1u << 0)
#define ENTRY_CFG_MASK       0x1f

static reg_t align_up(reg_t x, reg_t align)
{
  return (x + align - 1) & ~(align - 1);
}

static reg_t entry_array_offset(uint32_t rrid_num)
{
  return align_up(IOPMP_SRCMD_BASE + reg_t(rrid_num) * IOPMP_SRCMD_STRIDE, PGSIZE);
}

reg_t iopmp_t::mmio_size(uint32_t rrid_num, uint32_t entry_num)
{
  return align_up(entry_array_offset(rrid_num) + reg_t(entry_num) * IOPMP_ENTRY_STRIDE, PGSIZE);
}

// SRCMD_EN.md and MDLCK.md: bit m + 1 for MD m
static uint32_t md_mask_lo(uint32_t md_num)
{
  return (md_num >= SRCMD_EN_MD_NUM ? 0x7fffffffu : (1u << md_num) - 1) << 1;
}

// SRCMD_ENH.mdh and MDLCKH.mdh: bit m - SRCMD_EN_MD_NUM for MD m
static uint32_t md_mask_hi(uint32_t md_num)
{
  return md_num <= SRCMD_EN_MD_NUM ? 0 : uint32_t((uint64_t(1) << (md_num - SRCMD_EN_MD_NUM)) - 1);
}

iopmp_t::iopmp_t(uint32_t rrid_num, uint32_t md_num, uint32_t entry_num)
  : rrid_num(rrid_num), md_num(md_num), entry_num(entry_num),
    entryoffset(entry_array_offset(rrid_num)),
    dev_size(mmio_size(rrid_num, entry_num)),
    enable(false), mdlck(0), mdlckh(0), mdcfglck(0), entrylck(0),
    err_cfg(0), err_info(0), err_reqaddr(0), err_reqaddrh(0), err_reqid(0),
    mdcfg(md_num), srcmd_en(rrid_num), srcmd_enh(rrid_num),
    entry_addr(entry_num), entry_addrh(entry_num), entry_cfg(entry_num)
{
  assert(rrid_num >= 1 && rrid_num <= IOPMP_MAX_RRID_NUM);
  assert(md_num >= 1 && md_num <= IOPMP_MAX_MD_NUM);
  assert(entry_num >= 1 && entry_num <= IOPMP_MAX_ENTRY_NUM);
}

bool iopmp_t::load(reg_t addr, size_t len, uint8_t* bytes)
{
  if (len == 8)
    return load(addr, 4, bytes) && load(addr + 4, 4, bytes + 4);
  if (len != 4 || addr % 4 != 0 || addr >= dev_size)
    return false;

  uint32_t val = read_reg(addr);
  memcpy(bytes, &val, len);
  return true;
}

bool iopmp_t::store(reg_t addr, size_t len, const uint8_t* bytes)
{
  if (len == 8)
    return store(addr, 4, bytes) && store(addr + 4, 4, bytes + 4);
  if (len != 4 || addr % 4 != 0 || addr >= dev_size)
    return false;

  uint32_t val;
  memcpy(&val, bytes, len);
  write_reg(addr, val);
  return true;
}

uint32_t iopmp_t::read_reg(reg_t offset) const
{
  switch (offset) {
    case IOPMP_VERSION: return IOPMP_SPECVER << 24;
    case IOPMP_IMPLEMENTATION: return 0;
    case IOPMP_HWCFG0: return (enable ? HWCFG0_ENABLE : 0) | (md_num << 24) | HWCFG0_ADDRH_EN | HWCFG0_TOR_EN;
    case IOPMP_HWCFG1: return rrid_num | (entry_num << 16);
    case IOPMP_ENTRYOFFSET: return entryoffset;
    case IOPMP_MDLCK: return mdlck;
    case IOPMP_MDLCKH: return mdlckh;
    case IOPMP_MDCFGLCK: return mdcfglck;
    case IOPMP_ENTRYLCK: return entrylck;
    case IOPMP_ERR_CFG: return err_cfg;
    case IOPMP_ERR_INFO: return err_info;
    case IOPMP_ERR_REQADDR: return err_reqaddr;
    case IOPMP_ERR_REQADDRH: return err_reqaddrh;
    case IOPMP_ERR_REQID: return err_reqid;
  }

  if (offset >= IOPMP_MDCFG_BASE && offset < IOPMP_MDCFG_BASE + md_num * 4)
    return mdcfg[(offset - IOPMP_MDCFG_BASE) / 4];

  if (offset >= IOPMP_SRCMD_BASE && offset < IOPMP_SRCMD_BASE + reg_t(rrid_num) * IOPMP_SRCMD_STRIDE) {
    reg_t s = (offset - IOPMP_SRCMD_BASE) / IOPMP_SRCMD_STRIDE;
    switch ((offset - IOPMP_SRCMD_BASE) % IOPMP_SRCMD_STRIDE) {
      case 0: return srcmd_en[s];
      case 4: return srcmd_enh[s];
    }
    return 0;
  }

  if (offset >= entryoffset && offset < entryoffset + reg_t(entry_num) * IOPMP_ENTRY_STRIDE) {
    reg_t i = (offset - entryoffset) / IOPMP_ENTRY_STRIDE;
    switch ((offset - entryoffset) % IOPMP_ENTRY_STRIDE) {
      case 0: return entry_addr[i];
      case 4: return entry_addrh[i];
      case 8: return entry_cfg[i];
    }
    return 0;
  }

  return 0;
}

void iopmp_t::write_reg(reg_t offset, uint32_t val)
{
  switch (offset) {
    case IOPMP_HWCFG0:
      enable |= val & HWCFG0_ENABLE;
      return;
    case IOPMP_MDLCK:
      if (!(mdlck & LCK_L))
        mdlck |= val & (LCK_L | md_mask_lo(md_num));
      return;
    case IOPMP_MDLCKH:
      if (!(mdlck & LCK_L))
        mdlckh |= val & md_mask_hi(md_num);
      return;
    case IOPMP_MDCFGLCK:
      if (!(mdcfglck & LCK_L)) {
        uint32_t f = (val >> 1) & 0x3f;
        if (f > (mdcfglck >> 1))
          mdcfglck = (mdcfglck & LCK_L) | (f << 1);
        mdcfglck |= val & LCK_L;
      }
      return;
    case IOPMP_ENTRYLCK:
      if (!(entrylck & LCK_L)) {
        uint32_t f = (val >> 1) & 0xffff;
        if (f > (entrylck >> 1))
          entrylck = (entrylck & LCK_L) | (f << 1);
        entrylck |= val & LCK_L;
      }
      return;
    case IOPMP_ERR_CFG:
      if (!(err_cfg & LCK_L))
        err_cfg = ((err_cfg | val) & LCK_L) | (val & ERR_CFG_IE);
      return;
    case IOPMP_ERR_INFO:
      if (val & ERR_INFO_V)
        err_info &= ~ERR_INFO_V;
      return;
  }

  if (offset >= IOPMP_MDCFG_BASE && offset < IOPMP_MDCFG_BASE + md_num * 4) {
    reg_t m = (offset - IOPMP_MDCFG_BASE) / 4;
    if (m >= (mdcfglck >> 1))
      mdcfg[m] = val & 0xffff;
    return;
  }

  if (offset >= IOPMP_SRCMD_BASE && offset < IOPMP_SRCMD_BASE + reg_t(rrid_num) * IOPMP_SRCMD_STRIDE) {
    reg_t s = (offset - IOPMP_SRCMD_BASE) / IOPMP_SRCMD_STRIDE;
    if (srcmd_en[s] & LCK_L)
      return;
    switch ((offset - IOPMP_SRCMD_BASE) % IOPMP_SRCMD_STRIDE) {
      case 0: {
        uint32_t w = md_mask_lo(md_num) & ~mdlck;
        srcmd_en[s] = (srcmd_en[s] & ~w) | (val & w) | (val & LCK_L);
        break;
      }
      case 4: {
        uint32_t w = md_mask_hi(md_num) & ~mdlckh;
        srcmd_enh[s] = (srcmd_enh[s] & ~w) | (val & w);
        break;
      }
    }
    return;
  }

  if (offset >= entryoffset && offset < entryoffset + reg_t(entry_num) * IOPMP_ENTRY_STRIDE) {
    reg_t i = (offset - entryoffset) / IOPMP_ENTRY_STRIDE;
    if (i < (entrylck >> 1))
      return;
    switch ((offset - entryoffset) % IOPMP_ENTRY_STRIDE) {
      case 0: entry_addr[i] = val; break;
      case 4: entry_addrh[i] = val; break;
      case 8: entry_cfg[i] = val & ENTRY_CFG_MASK; break;
    }
  }
}
