// See LICENSE for license details.

#include "devices.h"
#include "dts.h"
#include "libfdt.h"
#include "mmu.h"
#include "processor.h"
#include "sim.h"
#include <algorithm>
#include <cstring>
#include <sstream>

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
#define ENTRY_CFG_A_SHIFT    3

#define ETYPE_ILLEGAL_READ   0x01
#define ETYPE_ILLEGAL_WRITE  0x02
#define ETYPE_ILLEGAL_FETCH  0x03
#define ETYPE_PARTIAL_HIT    0x04
#define ETYPE_NOT_HIT        0x05
#define ETYPE_UNKNOWN_RRID   0x06

enum { IOPMP_OFF, IOPMP_TOR, IOPMP_NA4, IOPMP_NAPOT };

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

iopmp_t::iopmp_t(const simif_t* sim, abstract_interrupt_controller_t* intctrl, uint32_t interrupt_id,
                 uint32_t rrid_num, uint32_t md_num, uint32_t entry_num,
                 std::vector<std::pair<reg_t, reg_t>> protected_ranges)
  : sim(sim), intctrl(intctrl), interrupt_id(interrupt_id),
    rrid_num(rrid_num), md_num(md_num), entry_num(entry_num),
    entryoffset(entry_array_offset(rrid_num)),
    dev_size(mmio_size(rrid_num, entry_num)),
    protected_ranges(protected_ranges),
    enable(false), mdlck(0), mdlckh(0), mdcfglck(0), entrylck(0),
    err_cfg(0), err_info(0), err_reqaddr(0), err_reqaddrh(0), err_reqid(0),
    mdcfg(md_num), srcmd_en(rrid_num), srcmd_enh(rrid_num),
    entry_addr(entry_num), entry_addrh(entry_num), entry_cfg(entry_num), entry_md(entry_num, -1)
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
  flush_tlbs();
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
      if (val & ERR_INFO_V) {
        err_info &= ~ERR_INFO_V;
        if (intctrl)
          intctrl->set_interrupt_level(interrupt_id, 0);
      }
      return;
  }

  if (offset >= IOPMP_MDCFG_BASE && offset < IOPMP_MDCFG_BASE + md_num * 4) {
    reg_t m = (offset - IOPMP_MDCFG_BASE) / 4;
    if (m >= (mdcfglck >> 1)) {
      mdcfg[m] = val & 0xffff;
      update_entry_md();
    }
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

// An entry belongs to the lowest-indexed MD whose range contains its index.
void iopmp_t::update_entry_md()
{
  std::fill(entry_md.begin(), entry_md.end(), -1);
  for (uint32_t m = 0; m < md_num; m++) {
    uint32_t lo = m ? mdcfg[m - 1] : 0;
    uint32_t hi = std::min(mdcfg[m], entry_num);
    for (uint32_t i = lo; i < hi; i++)
      if (entry_md[i] < 0)
        entry_md[i] = m;
  }
}

bool iopmp_t::protects(reg_t paddr, size_t len) const
{
  for (auto& [first, last] : protected_ranges)
    if (paddr <= last && first <= paddr + len - 1)
      return true;
  return false;
}

// The region [first, last] of entry i in 4-byte units; false if the entry matches nothing.
bool iopmp_t::entry_region(uint32_t i, reg_t* first, reg_t* last) const
{
  // address bits 65:2
  reg_t addr = (reg_t(entry_addrh[i]) << 32) | entry_addr[i];

  switch ((entry_cfg[i] >> ENTRY_CFG_A_SHIFT) & 3) {
    case IOPMP_TOR:
      *first = i ? (reg_t(entry_addrh[i - 1]) << 32) | entry_addr[i - 1] : 0;
      if (addr <= *first)
        return false;
      *last = addr - 1;
      return true;
    case IOPMP_NA4:
      *first = *last = addr;
      return true;
    case IOPMP_NAPOT: {
      // k trailing 1s give 2^(k + 1) units
      reg_t mask = addr ^ (addr + 1);
      *first = addr & ~mask;
      *last = *first | mask;
      return true;
    }
  }
  return false;
}

bool iopmp_t::md_associated(uint32_t rrid, int md) const
{
  if (md < SRCMD_EN_MD_NUM)
    return (srcmd_en[rrid] >> (md + 1)) & 1;
  return (srcmd_enh[rrid] >> (md - SRCMD_EN_MD_NUM)) & 1;
}

bool iopmp_t::violation(access_type type, uint32_t etype, uint32_t rrid, uint32_t eid, reg_t paddr)
{
  if (!(err_info & ERR_INFO_V)) {
    uint32_t ttype = type == LOAD ? 1 : type == STORE ? 2 : 3;
    err_info = ERR_INFO_V | (ttype << 1) | (etype << 4);
    err_reqaddr = paddr >> 2;
    err_reqaddrh = paddr >> 34;
    err_reqid = (rrid & 0xffff) | (eid << 16);
    if ((err_cfg & ERR_CFG_IE) && intctrl)
      intctrl->set_interrupt_level(interrupt_id, 1);
  }
  return false;
}

bool iopmp_t::check(uint32_t rrid, reg_t paddr, size_t len, access_type type, bool amo)
{
  if (!enable || !protects(paddr, len))
    return true;

  // an AMO is reported as a write
  if (amo)
    type = STORE;

  if (rrid >= rrid_num)
    return violation(type, ETYPE_UNKNOWN_RRID, rrid, 0, paddr);

  // in 4-byte units
  reg_t trans_first = paddr >> 2, trans_last = (paddr + (len - 1)) >> 2;
  for (uint32_t i = 0; i < entry_num; i++) {
    reg_t first, last;
    if (entry_md[i] < 0 || !md_associated(rrid, entry_md[i]) || !entry_region(i, &first, &last))
      continue;
    if (trans_last < first || trans_first > last)
      continue;
    if (trans_first < first || trans_last > last)
      return violation(type, ETYPE_PARTIAL_HIT, rrid, i, paddr);

    uint32_t perm = amo ? 3 : type == LOAD ? 1 : type == STORE ? 2 : 4;
    uint32_t etype = type == LOAD ? ETYPE_ILLEGAL_READ : type == STORE ? ETYPE_ILLEGAL_WRITE : ETYPE_ILLEGAL_FETCH;
    return (entry_cfg[i] & perm) == perm || violation(type, etype, rrid, i, paddr);
  }

  return violation(type, ETYPE_NOT_HIT, rrid, 0, paddr);
}

// whether a boundary between x - 1 and x splits [first, last]
static bool splits(reg_t x, reg_t first, reg_t last)
{
  return x > first && x <= last;
}

bool iopmp_t::homogeneous(reg_t paddr, size_t len) const
{
  if (!enable || !protects(paddr, len))
    return true;

  reg_t last_byte = paddr + (len - 1);
  for (auto& [first, last] : protected_ranges)
    if (splits(first, paddr, last_byte) || splits(last + 1, paddr, last_byte))
      return false;
  // the entries in 4-byte units
  reg_t first_unit = paddr >> 2, last_unit = last_byte >> 2;
  for (uint32_t i = 0; i < entry_num; i++) {
    reg_t first, last;
    if (entry_md[i] >= 0 && entry_region(i, &first, &last)
        && (splits(first, first_unit, last_unit) || splits(last + 1, first_unit, last_unit)))
      return false;
  }
  return true;
}

void iopmp_t::flush_tlbs() const
{
  if (!sim)
    return;
  for (auto& [id, proc] : sim->get_harts())
    proc->get_mmu()->flush_tlb();
}

// The IOPMP checks every hart access to the memories; RRID is the hart ID.
iopmp_t* iopmp_parse_from_fdt(const void* fdt, const sim_t* sim, reg_t* base,
                              const std::vector<std::string>& sargs UNUSED)
{
  uint32_t int_id, rrid_num, md_num, entry_num;
  int rc = fdt_parse_iopmp(fdt, base, &int_id, &rrid_num, &md_num, &entry_num, "riscv,iopmp");
  if (rc == -FDT_ERR_NOTFOUND)
    return nullptr;
  if (rc != 0 || rrid_num < 1 || rrid_num > IOPMP_MAX_RRID_NUM || md_num < 1 ||
      md_num > IOPMP_MAX_MD_NUM || entry_num < 1 || entry_num > IOPMP_MAX_ENTRY_NUM)
    throw std::runtime_error("invalid IOPMP node in the device tree");

  std::vector<std::pair<reg_t, reg_t>> ranges;
  for (auto& [addr, dev] : sim->get_bus().get_devices())
    if (dynamic_cast<abstract_mem_t*>(dev))
      ranges.push_back({addr, addr + dev->size() - 1});

  // with AIA, the source enters the root domain and M-mode decides whether to delegate it
  abstract_interrupt_controller_t* intctrl = sim->aplic_m ? sim->aplic_m.get() : sim->get_intctrl();
  return new iopmp_t(sim, intctrl, int_id, rrid_num, md_num, entry_num, ranges);
}

std::string iopmp_generate_dts(const sim_t* sim, const std::vector<std::string>& sargs UNUSED)
{
  const cfg_t& cfg = sim->get_cfg();
  if (!cfg.iopmp)
    return "";

  isa_parser_t isa(cfg.isa, cfg.priv);
  bool aia = isa.extension_enabled(EXT_SMAIA);
  uint32_t rrid_num = std::min<size_t>(std::max<size_t>(IOPMP_RRID_NUM, cfg.max_hartid() + 1),
                                       IOPMP_MAX_RRID_NUM);
  reg_t base = IOPMP_BASE;
  reg_t size = iopmp_t::mmio_size(rrid_num, IOPMP_ENTRY_NUM);
  std::stringstream s;
  s << std::hex
    << "    iopmp@" << base << " {\n"
       "      compatible = \"riscv,iopmp\";\n"
       "      interrupt-parent = <&" << (aia ? "APLIC_M" : "PLIC") << ">;\n"
       "      interrupts = <" << std::dec << IOPMP_INTERRUPT_ID << (aia ? " 0x4" : "") << ">;\n"
    << std::hex
    << "      reg = <0x" << (base >> 32) << " 0x" << (base & (uint32_t)-1) <<
                   " 0x" << (size >> 32) << " 0x" << (size & (uint32_t)-1) << ">;\n"
    << std::dec
    << "      riscv,rrid-num = <" << rrid_num << ">;\n"
       "      riscv,md-num = <" << IOPMP_MD_NUM << ">;\n"
       "      riscv,entry-num = <" << IOPMP_ENTRY_NUM << ">;\n"
       "    };\n";
  return s.str();
}

REGISTER_BUILTIN_DEVICE(iopmp, iopmp_parse_from_fdt, iopmp_generate_dts)
