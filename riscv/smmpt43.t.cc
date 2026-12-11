#include "mmu.h"
#include "encoding.h"
#include "cfg.h"
#include "isa_parser.h"
#include "processor.h"
#include "simif.h"
#include "trap.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <map>
#include <string>
#include <unordered_map>

static constexpr reg_t root = 0x100000;
static constexpr reg_t l1 = 0x200000;
static constexpr reg_t l0 = 0x300000;
static constexpr reg_t mmio_root = 0x400000;
static constexpr reg_t test_pa = 0x12345000;
static constexpr reg_t test_value = 0x1234abcd5678ef00;

static reg_t mmpt43(reg_t base)
{
  return (reg_t(MMPT_MODE_43) << 60) | (base >> PGSHIFT);
}

static reg_t table_mpte(reg_t base)
{
  return MPTE_V | ((base >> PGSHIFT) << MPTE_PPN_SHIFT);
}

static reg_t leaf_mpte(reg_t xwr = MPTE_XWR_R | MPTE_XWR_W | MPTE_XWR_X)
{
  reg_t mpte = MPTE_V | MPTE_L;
  for (unsigned i = 0; i < 16; ++i)
    mpte |= xwr << (MPTE_XWR_SHIFT + i * 3);
  return mpte;
}

static reg_t leaf_mpte_tuple(unsigned tuple, reg_t xwr)
{
  return (leaf_mpte(0) & ~(MPTE_XWR_MASK << (MPTE_XWR_SHIFT + tuple * 3))) |
         (xwr << (MPTE_XWR_SHIFT + tuple * 3));
}

static reg_t napot_mpte(reg_t xwr = MPTE_XWR_R | MPTE_XWR_W | MPTE_XWR_X, reg_t g = 4)
{
  return MPTE_V | MPTE_L | MPTE_N | (xwr << MPTE_XWR_SHIFT) |
         (g << MPTE_NAPOT_G_SHIFT);
}

static reg_t mpte_addr(reg_t base, reg_t pa, int level)
{
  const reg_t idx = (pa >> (16 + level * 9)) & 0x1ff;
  return base + idx * sizeof(uint64_t);
}

static unsigned tuple_index(reg_t pa, int level)
{
  // Above level zero, the tuple is selected by the high four bits of the next index.
  return (pa >> (PGSHIFT + level * 9)) & 0xf;
}

class fixture_t {
 public:
  fixture_t()
  {
    pt[mpte_addr(root, test_pa, 2)] = table_mpte(l1);
    pt[mpte_addr(l1, test_pa, 1)] = table_mpte(l0);
    pt[mpte_addr(l0, test_pa, 0)] = leaf_mpte();
  }

  smmpt43_mpte_loader_t loader()
  {
    return [this](reg_t addr, reg_t* mpte) {
      auto it = pt.find(addr);
      if (it == pt.end())
        return false;
      *mpte = it->second;
      return true;
    };
  }

  smmpt_status_t check(reg_t pa, reg_t len, access_type type, reg_t mode = PRV_S)
  {
    return smmpt43_check(mmpt43(root), pa, len, type, mode, loader());
  }

  std::unordered_map<reg_t, reg_t> pt;
};

class fake_sim_t : public simif_t {
 public:
  explicit fake_sim_t(cfg_t& cfg) : cfg(cfg) {}

  char* addr_to_mem(reg_t paddr) override
  {
    auto it = pages.find(paddr & -PGSIZE);
    if (it == pages.end())
      return nullptr;
    return reinterpret_cast<char*>(it->second.data() + (paddr & (PGSIZE - 1)));
  }

  bool mmio_load(reg_t paddr, size_t len, uint8_t* bytes) override
  {
    auto it = mmio.find(paddr);
    if (it == mmio.end())
      return false;

    if (len == sizeof(uint32_t)) {
      auto target = target_endian<uint32_t>::to_le(it->second);
      std::memcpy(bytes, &target, sizeof(target));
    } else if (len == sizeof(uint64_t)) {
      auto target = target_endian<uint64_t>::to_le(it->second);
      std::memcpy(bytes, &target, sizeof(target));
    } else {
      return false;
    }
    return true;
  }

  bool mmio_store(reg_t, size_t, const uint8_t*) override { return false; }
  void proc_reset(unsigned) override {}
  const cfg_t& get_cfg() const override { return cfg; }
  const std::map<size_t, processor_t*>& get_harts() const override { return harts; }
  const char* get_symbol(uint64_t) override { return nullptr; }

  void write_host64(reg_t paddr, uint64_t value)
  {
    auto& page = pages[paddr & -PGSIZE];
    target_endian<uint64_t> target = target_endian<uint64_t>::to_le(value);
    std::memcpy(page.data() + (paddr & (PGSIZE - 1)), &target, sizeof(target));
  }

  void write_mmio64(reg_t paddr, uint64_t value)
  {
    mmio[paddr] = value;
  }

 private:
  cfg_t& cfg;
  std::map<size_t, processor_t*> harts;
  std::unordered_map<reg_t, std::array<uint8_t, PGSIZE>> pages;
  std::unordered_map<reg_t, uint64_t> mmio;
};

static int failures = 0;

static void expect(const char* name, bool value)
{
  if (!value) {
    std::fprintf(stderr, "FAIL: %s\n", name);
    failures++;
  }
}

static void test_inactive_modes()
{
  fixture_t f;
  expect("off mode", smmpt43_check(0, test_pa, 8, LOAD, PRV_S, f.loader()) == smmpt_status_t::OFF);
  expect("M mode bypass", f.check(test_pa, 8, LOAD, PRV_M) == smmpt_status_t::OFF);
  expect("zero length pass", f.check(test_pa, 0, LOAD) == smmpt_status_t::PASS);
}

static void test_permissions()
{
  fixture_t f;
  expect("read leaf", f.check(test_pa, 8, LOAD) == smmpt_status_t::PASS);
  expect("write leaf", f.check(test_pa, 8, STORE) == smmpt_status_t::PASS);
  expect("execute leaf", f.check(test_pa, 2, FETCH) == smmpt_status_t::PASS);

  f.pt[mpte_addr(l0, test_pa, 0)] = leaf_mpte(MPTE_XWR_R);
  expect("write denied", f.check(test_pa, 8, STORE) == smmpt_status_t::FAULT);
  expect("execute denied", f.check(test_pa, 2, FETCH) == smmpt_status_t::FAULT);

  f.pt[mpte_addr(l0, test_pa, 0)] = leaf_mpte(MPTE_XWR_X | MPTE_XWR_R);
  expect("read execute allowed", f.check(test_pa, 8, LOAD) == smmpt_status_t::PASS);
  expect("read execute store denied", f.check(test_pa, 8, STORE) == smmpt_status_t::FAULT);
}

static void test_range_checks()
{
  fixture_t f;
  expect("high address denied", f.check(reg_t(1) << 43, 1, LOAD) == smmpt_status_t::FAULT);
  expect("wrapped range denied", f.check(~reg_t(0) - 3, 8, LOAD) == smmpt_status_t::FAULT);

  const reg_t pa1 = test_pa + PGSIZE;
  f.pt[mpte_addr(l0, pa1, 0)] = leaf_mpte(MPTE_XWR_R);
  expect("cross-page pass", f.check(test_pa + PGSIZE - 4, 8, LOAD) == smmpt_status_t::PASS);

  f.pt[mpte_addr(l0, pa1, 0)] = leaf_mpte(MPTE_XWR_W | MPTE_XWR_R);
  expect("cross-page fault", f.check(test_pa + PGSIZE - 4, 8, FETCH) == smmpt_status_t::FAULT);

  const reg_t pa16 = (test_pa & ~reg_t(0xffff)) + 0x10000;
  f.pt[mpte_addr(l0, test_pa, 0)] = leaf_mpte_tuple(15, MPTE_XWR_R);
  f.pt[mpte_addr(l0, pa16, 0)] = leaf_mpte_tuple(tuple_index(pa16, 0), MPTE_XWR_X);
  expect("cross-range tuple fault", f.check(pa16 - 4, 8, LOAD) == smmpt_status_t::FAULT);
}

static void test_bad_mptes()
{
  fixture_t f;
  f.pt[mpte_addr(l0, test_pa, 0)] = 0;
  expect("invalid zero mpte", f.check(test_pa, 8, LOAD) == smmpt_status_t::FAULT);

  f = fixture_t();
  f.pt[mpte_addr(l0, test_pa, 0)] = leaf_mpte(MPTE_XWR_R) | _RISCV_ULL(1) << 56;
  expect("reserved leaf bit", f.check(test_pa, 8, LOAD) == smmpt_status_t::FAULT);

  f = fixture_t();
  f.pt[mpte_addr(l0, test_pa, 0)] = leaf_mpte(MPTE_XWR_W);
  expect("reserved write-only xwr", f.check(test_pa, 8, STORE) == smmpt_status_t::FAULT);

  f = fixture_t();
  f.pt[mpte_addr(l0, test_pa, 0)] = leaf_mpte(MPTE_XWR_X | MPTE_XWR_W);
  expect("reserved execute-write xwr", f.check(test_pa, 8, FETCH) == smmpt_status_t::FAULT);

  f = fixture_t();
  f.pt[mpte_addr(root, test_pa, 2)] = table_mpte(l1) | MPTE_N;
  expect("nonleaf with N", f.check(test_pa, 8, LOAD) == smmpt_status_t::FAULT);

  f = fixture_t();
  f.pt[mpte_addr(root, test_pa, 2)] = table_mpte(l1) | _RISCV_ULL(1) << 2;
  expect("nonleaf reserved bit", f.check(test_pa, 8, LOAD) == smmpt_status_t::FAULT);

  f = fixture_t();
  f.pt.erase(mpte_addr(l1, test_pa, 1));
  expect("mpte load failure", f.check(test_pa, 8, LOAD) == smmpt_status_t::FAULT);
}

static void test_leaf_levels()
{
  fixture_t f;
  const unsigned l2_tuple = tuple_index(test_pa, 2);
  f.pt[mpte_addr(root, test_pa, 2)] = leaf_mpte_tuple(l2_tuple, MPTE_XWR_R);
  expect("l2 leaf read", f.check(test_pa, 8, LOAD) == smmpt_status_t::PASS);
  expect("l2 leaf write denied", f.check(test_pa, 8, STORE) == smmpt_status_t::FAULT);

  f = fixture_t();
  const unsigned l1_tuple = tuple_index(test_pa, 1);
  f.pt[mpte_addr(l1, test_pa, 1)] = leaf_mpte_tuple(l1_tuple, MPTE_XWR_X);
  expect("l1 leaf fetch", f.check(test_pa, 2, FETCH) == smmpt_status_t::PASS);
  expect("l1 leaf load denied", f.check(test_pa, 8, LOAD) == smmpt_status_t::FAULT);
}

static void test_napot()
{
  fixture_t f;
  f.pt[mpte_addr(l0, test_pa, 0)] = napot_mpte(MPTE_XWR_R);
  expect("napot read", f.check(test_pa, 8, LOAD) == smmpt_status_t::PASS);
  expect("napot write denied", f.check(test_pa, 8, STORE) == smmpt_status_t::FAULT);

  f.pt[mpte_addr(l0, test_pa, 0)] = napot_mpte(MPTE_XWR_W);
  expect("napot reserved xwr", f.check(test_pa, 8, STORE) == smmpt_status_t::FAULT);

  f.pt[mpte_addr(l0, test_pa, 0)] = napot_mpte(MPTE_XWR_R, 3);
  expect("napot reserved g low", f.check(test_pa, 8, LOAD) == smmpt_status_t::FAULT);

  f.pt[mpte_addr(l0, test_pa, 0)] = napot_mpte(MPTE_XWR_R, 5);
  expect("napot reserved g high", f.check(test_pa, 8, LOAD) == smmpt_status_t::FAULT);

  f.pt[mpte_addr(l0, test_pa, 0)] = napot_mpte(MPTE_XWR_R) | _RISCV_ULL(1) << 16;
  expect("napot reserved bit", f.check(test_pa, 8, LOAD) == smmpt_status_t::FAULT);
}

static void test_mode_layouts()
{
  const std::array<reg_t, 5> tables = {root, l1, l0, 0x500000, 0x600000};
  const struct {
    unsigned xlen;
    reg_t mode;
    unsigned address_bits;
    reg_t pa;
    std::initializer_list<reg_t> indices;
    unsigned root_tuple;
    unsigned leaf_tuple;
    reg_t napot_g;
  } cases[] = {
    {32, MMPT_MODE_34, 34, (reg_t(0x1a5) << 25) | (0x37b << 15) | (7 << 12),
     {0x1a5, 0x37b}, 6, 7, 6},
    {64, MMPT_MODE_52, 52, (reg_t(0x157) << 43) | (reg_t(0x1ab) << 34) |
                           (reg_t(0x118) << 25) | (0x1cd << 16) | (13 << 12),
     {0x157, 0x1ab, 0x118, 0x1cd}, 13, 13, 4},
    {64, MMPT_MODE_64, 64, (reg_t(0xf67) << 52) | (reg_t(0x1e3) << 43) |
                           (reg_t(0x143) << 34) | (reg_t(0x165) << 25) | (0x1ab << 16) | (15 << 12),
     {0xf67, 0x1e3, 0x143, 0x165, 0x1ab}, 15, 15, 4},
  };

  for (const auto& c : cases) {
    const size_t entry_size = c.xlen == 32 ? 4 : 8;
    const reg_t mode_mask = c.xlen == 32 ? MMPT32_MODE : MMPT_MODE;
    const reg_t mmpt = set_field(root >> PGSHIFT, mode_mask, c.mode);
    const reg_t root_entry = root + *c.indices.begin() * entry_size;
    reg_t leaf_entry = 0;
    std::unordered_map<reg_t, reg_t> entries;
    size_t level = 0;
    for (reg_t index : c.indices) {
      leaf_entry = tables[level] + index * entry_size;
      ++level;
      if (level < c.indices.size())
        entries[leaf_entry] = table_mpte(tables[level]);
    }
    auto loader = [&](reg_t paddr, size_t len, reg_t* mpte) {
      expect("mode-specific MPTE access size", len == entry_size);
      auto it = entries.find(paddr);
      if (it == entries.end())
        return false;
      *mpte = it->second;
      return true;
    };
    auto check = [&](reg_t xwr) {
      return smmpt_check(mmpt, c.xlen, c.pa, 8, xwr, loader);
    };

    entries[leaf_entry] = leaf_mpte_tuple(c.leaf_tuple, MPTE_XWR_R | MPTE_XWR_W);
    expect("mode-specific complete walk", check(MPTE_XWR_R) == smmpt_status_t::PASS);
    expect("mode-specific write permission", check(MPTE_XWR_W) == smmpt_status_t::PASS);
    expect("mode-specific execute denial", check(MPTE_XWR_X) == smmpt_status_t::FAULT);
    entries[leaf_entry] = leaf_mpte_tuple(c.leaf_tuple - 1, MPTE_XWR_R);
    expect("neighboring tuple does not grant access", check(MPTE_XWR_R) == smmpt_status_t::FAULT);
    entries[leaf_entry] = table_mpte(root);
    expect("last level requires a leaf", check(MPTE_XWR_R) == smmpt_status_t::FAULT);

    entries[root_entry] = leaf_mpte_tuple(c.root_tuple, MPTE_XWR_X);
    expect("mode-specific upper-level tuple", check(MPTE_XWR_X) == smmpt_status_t::PASS);
    entries[root_entry] = napot_mpte(MPTE_XWR_X, c.napot_g);
    expect("mode-specific NAPOT encoding", check(MPTE_XWR_X) == smmpt_status_t::PASS);
    entries[root_entry] = napot_mpte(MPTE_XWR_X, c.napot_g - 1);
    expect("mode-specific reserved NAPOT encoding", check(MPTE_XWR_X) == smmpt_status_t::FAULT);
    entries[root_entry] = leaf_mpte_tuple(c.root_tuple, MPTE_XWR_X) | (reg_t(1) << 7);
    expect("mode-specific reserved leaf bit", check(MPTE_XWR_X) == smmpt_status_t::FAULT);

    const reg_t max_address = ~reg_t(0) >> (64 - c.address_bits);
    expect("mode-specific range overflow",
           smmpt_check(mmpt, c.xlen, max_address, 2, MPTE_XWR_R, loader) == smmpt_status_t::FAULT);
  }
}

static void install_host_tables(fake_sim_t& sim, reg_t leaf = leaf_mpte(MPTE_XWR_R))
{
  sim.write_host64(mpte_addr(root, test_pa, 2), table_mpte(l1));
  sim.write_host64(mpte_addr(l1, test_pa, 1), table_mpte(l0));
  sim.write_host64(mpte_addr(l0, test_pa, 0), leaf);
  sim.write_host64(test_pa, test_value);
}

static void install_mmio_root(fake_sim_t& sim)
{
  sim.write_mmio64(mpte_addr(mmio_root, test_pa, 2), table_mpte(l1));
}

template<typename Access>
static bool traps_with_cause(Access access, reg_t cause, reg_t addr = test_pa)
{
  try {
    access();
    return false;
  } catch (trap_t& t) {
    return t.cause() == cause && t.get_tval() == addr;
  }
}

static bool load_traps_with_cause(processor_t& proc, reg_t cause)
{
  return traps_with_cause([&] { proc.get_mmu()->load<uint64_t>(test_pa); }, cause);
}

static void test_isa_and_csr()
{
  isa_parser_t by_mode("rv64i_smmpt43", "MSU");
  isa_parser_t by_family("rv64i_smmpt", "MSU");
  expect("smmpt43 isa extension bit", by_mode.extension_enabled(EXT_SMMPT));
  expect("smmpt isa extension bit", by_family.extension_enabled(EXT_SMMPT));
  expect("smmpt34 isa extension bit", isa_parser_t("rv32i_smmpt34", "MSU").extension_enabled(EXT_SMMPT));
  expect("smmpt52 isa extension bit", isa_parser_t("rv64i_smmpt52", "MSU").extension_enabled(EXT_SMMPT));
  expect("smmpt64 isa extension bit", isa_parser_t("rv64i_smmpt64", "MSU").extension_enabled(EXT_SMMPT));

  cfg_t cfg;
  cfg.isa = "rv64imac_smmpt43";
  cfg.priv = "MSU";
  fake_sim_t sim(cfg);
  processor_t proc(cfg.isa, cfg.priv, &cfg, &sim, 0, false, stderr, std::cerr);

  proc.put_csr(CSR_MMPT, (reg_t(4) << 60) | 0x12345);
  expect("unsupported mmpt mode warl zero", proc.get_csr(CSR_MMPT) == 0);

  const reg_t ppn = 0x12345;
  proc.put_csr(CSR_MMPT, (reg_t(MMPT_MODE_43) << 60) | (_RISCV_ULL(0x3f) << 52) | ppn);
  expect("mmpt mode43 with zero sdid", proc.get_csr(CSR_MMPT) == ((reg_t(MMPT_MODE_43) << 60) | ppn));

  const reg_t mode52 = set_field(ppn, MMPT_MODE, MMPT_MODE_52);
  proc.put_csr(CSR_MMPT, mode52);
  expect("mmpt mode52 retains 4 KiB alignment", proc.get_csr(CSR_MMPT) == mode52);

  const reg_t mode64 = set_field(ppn, MMPT_MODE, MMPT_MODE_64);
  proc.put_csr(CSR_MMPT, mode64);
  expect("mmpt mode64 aligns root to 32 KiB", proc.get_csr(CSR_MMPT) == (mode64 & ~reg_t(7)));

  proc.put_csr(CSR_MMPT, 0);
  expect("mmpt bare clears ppn", proc.get_csr(CSR_MMPT) == 0);
}

static void test_live_mmu_integration()
{
  cfg_t cfg;
  cfg.isa = "rv64imac_smmpt43";
  cfg.priv = "MSU";
  fake_sim_t sim(cfg);
  processor_t proc(cfg.isa, cfg.priv, &cfg, &sim, 0, false, stderr, std::cerr);
  proc.get_state()->prv = PRV_S;

  install_host_tables(sim);
  proc.put_csr(CSR_MMPT, mmpt43(root));
  expect("live mmu host mpte load pass", proc.get_mmu()->load<uint64_t>(test_pa) == test_value);

  sim.write_host64(mpte_addr(l0, test_pa, 0), leaf_mpte(MPTE_XWR_X));
  proc.get_mmu()->flush_tlb();
  expect("live mmu denied load traps", load_traps_with_cause(proc, CAUSE_LOAD_ACCESS));

  proc.get_state()->prv = PRV_M;
  expect("live mmu m-mode bypass", proc.get_mmu()->load<uint64_t>(test_pa) == test_value);
  proc.put_csr(CSR_MSTATUS, set_field(reg_t(MSTATUS_MPRV), MSTATUS_MPP, PRV_S));
  expect("MPRV applies MPT at the effective privilege", load_traps_with_cause(proc, CAUSE_LOAD_ACCESS));
  proc.put_csr(CSR_MSTATUS, 0);
  proc.get_state()->prv = PRV_S;

  sim.write_host64(mpte_addr(l0, test_pa, 0), leaf_mpte(MPTE_XWR_R));
  install_mmio_root(sim);
  proc.put_csr(CSR_MMPT, mmpt43(mmio_root));
  expect("live mmu mmio mpte load pass", proc.get_mmu()->load<uint64_t>(test_pa) == test_value);

  proc.put_csr(CSR_MMPT, mmpt43(0x700000));
  expect("live mmu missing mpte traps", load_traps_with_cause(proc, CAUSE_LOAD_ACCESS));

  proc.put_csr(CSR_PMPADDR0, (l0 + PGSIZE) >> PMP_SHIFT);
  proc.put_csr(CSR_PMPADDR1, ~reg_t(0));
  proc.put_csr(CSR_PMPCFG0, (PMP_TOR | PMP_L) | ((PMP_R | PMP_W | PMP_X | PMP_NAPOT) << 8));
  proc.put_csr(CSR_MMPT, mmpt43(root));
  expect("live mmu mpte pmp deny traps", load_traps_with_cause(proc, CAUSE_LOAD_ACCESS));
}

static void test_smmpt34_mmu()
{
  cfg_t cfg;
  cfg.isa = "rv32imac_smmpt34";
  cfg.priv = "MSU";
  fake_sim_t sim(cfg);
  processor_t proc(cfg.isa, cfg.priv, &cfg, &sim, 0, false, stderr, std::cerr);

  proc.put_csr(CSR_MMPT, set_field(reg_t(1), MMPT32_MODE, 2));
  expect("RV32 unsupported mmpt mode", proc.get_csr(CSR_MMPT) == 0);
  const reg_t mmpt = set_field(reg_t(root >> PGSHIFT), MMPT32_MODE, MMPT_MODE_34);
  proc.put_csr(CSR_MMPT, mmpt | (reg_t(0xff) << 22));
  expect("RV32 mmpt clears reserved bits and SDID", proc.get_csr(CSR_MMPT) == mmpt);

  const reg_t root_entry = root + (test_pa >> 25) * 4;
  const reg_t leaf_entry = l0 + ((test_pa >> 15) & 0x3ff) * 4;
  sim.write_mmio64(root_entry, table_mpte(l0));
  sim.write_mmio64(leaf_entry, leaf_mpte_tuple((test_pa >> PGSHIFT) & 7, MPTE_XWR_R));
  sim.write_host64(test_pa, test_value);
  proc.set_privilege(PRV_S, false);
  auto mmu = proc.get_mmu();
  expect("RV32 load through 4-byte MPTEs", mmu->load<uint32_t>(test_pa) == uint32_t(test_value));

  proc.put_csr(CSR_PMPADDR0, (root + PGSIZE) >> PMP_SHIFT);
  proc.put_csr(CSR_PMPADDR1, ~reg_t(0));
  proc.put_csr(CSR_PMPCFG0, (PMP_TOR | PMP_L) | ((PMP_R | PMP_W | PMP_X | PMP_NAPOT) << 8));
  expect("RV32 MPTE PMP denial reports the original load",
         traps_with_cause([&] { mmu->load<uint32_t>(test_pa); }, CAUSE_LOAD_ACCESS));
}

static void test_smmpt52_pte_accesses()
{
  cfg_t cfg;
  cfg.isa = "rv64imach_smmpt52_svadu_zicfiss";
  cfg.priv = "MSU";
  fake_sim_t sim(cfg);
  processor_t proc(cfg.isa, cfg.priv, &cfg, &sim, 0, false, stderr, std::cerr);

  const reg_t sv39_root = 0x40000000;
  const reg_t pte = PTE_V | PTE_R | PTE_W | PTE_X;
  proc.set_max_vaddr_bits(39);
  proc.put_csr(CSR_SATP, set_field(sv39_root >> PGSHIFT, SATP64_MODE, SATP_MODE_SV39));
  proc.put_csr(CSR_MENVCFG, MENVCFG_ADUE | MENVCFG_SSE);
  proc.put_csr(CSR_MMPT, set_field(reg_t(root >> PGSHIFT), MMPT_MODE, MMPT_MODE_52));
  sim.write_host64(root, table_mpte(l1));
  sim.write_host64(test_pa, test_value);
  // The Sv39 root PTE maps the first GiB, while the page table is in the second GiB.
  auto set_permissions = [&](reg_t data_xwr, reg_t pt_xwr, reg_t g_pt_xwr = 0) {
    sim.write_host64(l1, leaf_mpte_tuple(0, data_xwr) | leaf_mpte_tuple(1, pt_xwr) | leaf_mpte_tuple(2, g_pt_xwr));
    proc.get_mmu()->flush_tlb();
  };
  sim.write_host64(sv39_root, pte | PTE_A | PTE_D);
  proc.set_privilege(PRV_S, false);
  auto mmu = proc.get_mmu();

  const reg_t rw = MPTE_XWR_R | MPTE_XWR_W;
  const reg_t rwx = rw | MPTE_XWR_X;
  set_permissions(rwx, MPTE_XWR_R);
  expect("Smmpt52 permits implicit PTE reads", mmu->load<uint64_t>(test_pa) == test_value);

  set_permissions(rwx, MPTE_XWR_X);
  expect("PTE read denial reports an instruction access fault",
         traps_with_cause([&] { mmu->load_insn(test_pa); }, CAUSE_FETCH_ACCESS));
  expect("PTE read denial reports a store access fault",
         traps_with_cause([&] { mmu->store<uint64_t>(test_pa, 0); }, CAUSE_STORE_ACCESS));

  sim.write_host64(sv39_root, pte);
  set_permissions(rwx, MPTE_XWR_R);
  expect("PTE update denial reports a load access fault", load_traps_with_cause(proc, CAUSE_LOAD_ACCESS));
  set_permissions(rwx, rw);
  expect("Smmpt52 permits implicit PTE updates", mmu->load<uint64_t>(test_pa) == test_value);

  sim.write_host64(sv39_root, PTE_V | PTE_W | PTE_A | PTE_D);
  set_permissions(MPTE_XWR_R, MPTE_XWR_R);
  expect("shadow-stack load requires write permission in the MPTE",
         traps_with_cause([&] { mmu->ss_load<uint64_t>(test_pa); }, CAUSE_STORE_ACCESS));
  set_permissions(rw, MPTE_XWR_R);
  expect("shadow-stack load with read/write MPTE", mmu->ss_load<uint64_t>(test_pa) == test_value);

  const reg_t gstage_root = 0x80000000;
  const reg_t g_pte = pte | PTE_U | PTE_A | PTE_D;
  sim.write_host64(gstage_root, g_pte);
  sim.write_host64(gstage_root + 8, g_pte | ((sv39_root >> PGSHIFT) << PTE_PPN_SHIFT));
  sim.write_host64(sv39_root, pte | PTE_A | PTE_D);
  proc.put_csr(CSR_VSATP, set_field(sv39_root >> PGSHIFT, SATP64_MODE, SATP_MODE_SV39));
  proc.put_csr(CSR_HGATP, set_field(gstage_root >> PGSHIFT, HGATP64_MODE, HGATP_MODE_SV39X4));
  proc.put_csr(CSR_HSTATUS, HSTATUS_SPVP);

  auto hlvx = [&] { return mmu->guest_load_x<uint16_t>(test_pa); };
  set_permissions(MPTE_XWR_R, MPTE_XWR_R, MPTE_XWR_R);
  expect("HLVX uses MPT read permission after two-stage translation", hlvx() == uint16_t(test_value));
  set_permissions(MPTE_XWR_X, MPTE_XWR_R, MPTE_XWR_R);
  expect("MPT execute permission does not allow HLVX", traps_with_cause(hlvx, CAUSE_LOAD_ACCESS));
  set_permissions(MPTE_XWR_R, MPTE_XWR_X, MPTE_XWR_R);
  expect("MPT protects the VS-stage PTE read", traps_with_cause(hlvx, CAUSE_LOAD_ACCESS));
  set_permissions(MPTE_XWR_R, MPTE_XWR_R, MPTE_XWR_X);
  expect("MPT protects the G-stage PTE read", traps_with_cause(hlvx, CAUSE_LOAD_ACCESS));
}

static void test_smmpt64_mmu()
{
  cfg_t cfg;
  cfg.isa = "rv64imac_smmpt64";
  cfg.priv = "MSU";
  fake_sim_t sim(cfg);
  processor_t proc(cfg.isa, cfg.priv, &cfg, &sim, 0, false, stderr, std::cerr);

  const reg_t pa = (reg_t(10) << 52) | test_pa;
  sim.write_host64(root + 10 * 8, leaf_mpte_tuple(0, MPTE_XWR_R));
  sim.write_host64(pa, test_value);
  proc.put_csr(CSR_MMPT, set_field((root >> PGSHIFT) | 7, MMPT_MODE, MMPT_MODE_64));
  proc.set_privilege(PRV_S, false);
  expect("Smmpt64 allows a physical address above bit 51", proc.get_mmu()->load<uint64_t>(pa) == test_value);
}

int main()
{
  test_inactive_modes();
  test_permissions();
  test_range_checks();
  test_bad_mptes();
  test_leaf_levels();
  test_napot();
  test_mode_layouts();
  test_isa_and_csr();
  test_live_mmu_integration();
  test_smmpt34_mmu();
  test_smmpt52_pte_accesses();
  test_smmpt64_mmu();
  return failures == 0 ? 0 : 1;
}
