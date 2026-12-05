// See LICENSE for license details.

#include "config.h"
#include "mmu.h"
#include "arith.h"
#include "memif.h"
#include "simif.h"
#include "processor.h"
#include "decode_macros.h"
#include "platform.h"
#include "triggers.h"

#include <cassert>

static reg_t compute_reservation_set_mask(const processor_t *proc) {
  reg_t reservation_size = 1;
  // explicit extensions overwrite the argument
  if (proc) {
    // EXT_ZA4RS..EXT_ZA512RS are consecutive in the isa_parser.h, that means
    // EXT_ZA4RS + i is Za(2^(i+2))rs. If several are enabled, the smallest
    // (most restrictive) one wins.
    static_assert(EXT_ZA512RS - EXT_ZA4RS == 7, "ZaNrs extensions must be consecutive");
    for (unsigned i = 0; i <= EXT_ZA512RS - EXT_ZA4RS; i++) {
      if (proc->extension_enabled(isa_extension_t(EXT_ZA4RS + i))) {
        reservation_size = reg_t(1) << (i + 2);
        break;
      }
    }
  }
  return ~(reservation_size - (reg_t)1);
}

mmu_t::mmu_t(simif_t* sim, endianness_t endianness, processor_t* proc, reg_t cache_blocksz)
 : sim(sim), proc(proc), blocksz(cache_blocksz),
#ifdef RISCV_ENABLE_DUAL_ENDIAN
  target_big_endian(endianness == endianness_big),
#endif
  check_triggers_fetch(false),
  check_triggers_load(false),
  check_triggers_store(false)
{
#ifndef RISCV_ENABLE_DUAL_ENDIAN
  assert(endianness == endianness_little);
#endif
  flush_tlb();
  yield_load_reservation();

  load_reservation_set_mask = compute_reservation_set_mask(proc);
}

mmu_t::~mmu_t()
{
}

void mmu_t::flush_icache()
{
  for (size_t i = 0; i < ICACHE_ENTRIES; i++)
    icache[i].tag = -1;
}

void mmu_t::flush_tlb()
{
  memset(tlb_insn, -1, sizeof(tlb_insn));
  memset(tlb_load, -1, sizeof(tlb_load));
  memset(tlb_store, -1, sizeof(tlb_store));

  flush_icache();
}

[[noreturn]] void throw_access_exception(bool virt, reg_t addr, access_type type)
{
  switch (type) {
    case FETCH: throw trap_instruction_access_fault(virt, addr, 0, 0);
    case LOAD: throw trap_load_access_fault(virt, addr, 0, 0);
    case STORE: throw trap_store_access_fault(virt, addr, 0, 0);
    default: abort();
  }
}

[[noreturn]] void throw_page_fault_exception(bool virt, reg_t addr, access_type type)
{
  switch (type) {
    case FETCH: throw trap_instruction_page_fault(virt, addr, 0, 0);
    case LOAD: throw trap_load_page_fault(virt, addr, 0, 0);
    case STORE: throw trap_store_page_fault(virt, addr, 0, 0);
    default: abort();
  }
}

reg_t mmu_t::translate(mem_access_info_t access_info, reg_t len)
{
  reg_t addr = access_info.transformed_vaddr;
  access_type type = access_info.type;
  if (!proc)
    return addr;

  bool virt = access_info.effective_virt;
  reg_t mode = (reg_t) access_info.effective_priv;

  reg_t paddr = walk(access_info) | (addr & (PGSIZE-1));

  reg_t satp = proc->get_state()->satp->readvirt(virt);
  if (proc->extension_enabled_const(EXT_SSPMP)) {
    if ((satp == SATP_MODE_OFF) && (mode < PRV_M) && !spmp_ok(paddr, len, type, mode))
      throw_page_fault_exception(virt, addr, type);
  }
  const bool ss_access = access_info.flags.ss_access;
  const access_type trap_type = ss_access ? STORE : type;
  if (!pmp_ok(paddr, len, trap_type, mode, access_info.flags.hlvx) ||
      smmpt_check(paddr, len, type, mode, ss_access) == smmpt_status_t::FAULT)
    throw_access_exception(virt, addr, trap_type);
  return paddr;
}

inline mmu_t::insn_parcel_t mmu_t::perform_intrapage_fetch(reg_t vaddr, uintptr_t host_addr, reg_t paddr)
{
  insn_parcel_t res;

  if (host_addr)
    memcpy(&res, (char*)host_addr, sizeof(res));
  else if (!mmio_fetch(paddr, sizeof(res), (uint8_t*)&res))
    throw trap_instruction_access_fault(proc->state.v, vaddr, 0, 0);

  return from_le(res);
}

mmu_t::insn_parcel_t mmu_t::fetch_slow_path(reg_t vaddr)
{
  if  (auto [tlb_hit, host_addr, paddr] = access_tlb(tlb_insn, vaddr, TLB_FLAGS & ~TLB_CHECK_TRIGGERS); tlb_hit) {
    // Fast path for simple cases
    return perform_intrapage_fetch(vaddr, host_addr, paddr);
  }

  auto [tlb_hit, host_addr, paddr] = access_tlb(tlb_insn, vaddr, TLB_FLAGS);
  auto access_info = generate_access_info(vaddr, FETCH, {});

  if (check_triggers_fetch)
    check_triggers(triggers::OPERATION_EXECUTE, vaddr,
      access_info.effective_virt, sizeof(insn_parcel_t));

  if (!tlb_hit) {
    paddr = translate(access_info, sizeof(insn_parcel_t));
    host_addr = (uintptr_t)sim->addr_to_mem(paddr);

    if (proc->extension_enabled(EXT_ZICCID)) {
      // Maintain exclusion with all store TLBs
      for (auto [_, p2] : sim->get_harts())
        p2->mmu->flush_stlb_ppn(paddr >> PGSHIFT);

      tlb_insn_reverse_tags.insert(paddr >> PGSHIFT);
    }

    refill_tlb(vaddr, paddr, (char*)host_addr, FETCH, access_info.effective_priv);
  }

  return perform_intrapage_fetch(vaddr, host_addr, paddr);
}

static reg_t reg_from_bytes(size_t len, const uint8_t* bytes)
{
  assert(len <= sizeof(reg_t));

  size_t res = 0;
  for (size_t i = 0; i < len; i++)
    res = (res << 8) | bytes[len - 1 - i];
  return res;
}

bool mmu_t::mmio_fetch(reg_t paddr, size_t len, uint8_t* bytes)
{
  return sim->mmio_fetch(paddr, len, bytes);
}

bool mmu_t::mmio_load(reg_t paddr, size_t len, uint8_t* bytes)
{
  return mmio(paddr, len, bytes, LOAD);
}

bool mmu_t::mmio_store(reg_t paddr, size_t len, const uint8_t* bytes)
{
  return mmio(paddr, len, const_cast<uint8_t*>(bytes), STORE);
}

bool mmu_t::mmio(reg_t paddr, size_t len, uint8_t* bytes, access_type type)
{
  bool power_of_2 = (len & (len - 1)) == 0;
  bool naturally_aligned = (paddr & (len - 1)) == 0;

  if (power_of_2 && naturally_aligned) {
    if (type == STORE)
      return sim->mmio_store(paddr, len, bytes);
    else
      return sim->mmio_load(paddr, len, bytes);
  }

  for (size_t i = 0; i < len; i++) {
    if (!mmio(paddr + i, 1, bytes + i, type))
      return false;
  }

  return true;
}

void mmu_t::check_triggers(triggers::operation_t operation,
  reg_t addr, bool virt, std::size_t data_size, const std::uint8_t* bytes)
{
  assert(data_size > 0);

  check_triggers(operation, addr, virt, data_size, reg_from_bytes(std::min(data_size, sizeof(reg_t)), bytes));
}

void mmu_t::check_triggers(triggers::operation_t operation,
  reg_t addr, bool virt, size_t access_len)
{
  check_triggers(operation, addr, virt, access_len, std::nullopt);
}

void mmu_t::check_triggers(triggers::operation_t operation, reg_t address, bool virt,
  std::size_t size, std::optional<reg_t> data)
{
  if (matched_trigger || !proc)
    return;

  auto match = proc->TM.detect_memory_access_match(operation, address, size, data);
  if (!match.has_value())
    return;

  switch (match->timing) {
    case triggers::TIMING_BEFORE:
      throw triggers::matched_t(operation, match->breakpoint_tval, match->action, virt);

    case triggers::TIMING_AFTER:
      // We want to take this exception on the next instruction.  We check
      // whether to do so outside of the main simulation loop, which we can
      // force by flushing the I$.
      flush_icache();
      matched_trigger = triggers::matched_t(operation, match->breakpoint_tval, match->action, virt);
  }
}

inline void mmu_t::perform_intrapage_load(reg_t vaddr, uintptr_t host_addr, reg_t paddr, reg_t len, uint8_t* bytes, xlate_flags_t xlate_flags)
{
  if (host_addr) {
    memcpy(bytes, (char*)host_addr, len);
  } else if (!mmio_load(paddr, len, bytes)) {
    auto trap_type = xlate_flags.ss_access ? STORE : LOAD;
    auto access_info = generate_access_info(vaddr, trap_type, xlate_flags);
    throw_access_exception(access_info.effective_virt, access_info.transformed_vaddr, trap_type);
  }

  if (tracer.interested_in_range(paddr, paddr + len, LOAD))
    tracer.trace(paddr, len, LOAD);
}

void mmu_t::load_slow_path_intrapage(reg_t len, uint8_t* bytes, mem_access_info_t access_info, bool actually_load)
{
  reg_t vaddr = access_info.vaddr;
  auto [tlb_hit, host_addr, paddr] = access_tlb(tlb_load, vaddr, TLB_FLAGS);
  bool special = access_info.flags.is_special_access() && !access_info.flags.lr;
  if (!tlb_hit || special) {
    paddr = translate(access_info, len);
    host_addr = (uintptr_t)sim->addr_to_mem(paddr);

    if (!special)
      refill_tlb(vaddr, paddr, (char*)host_addr, LOAD, access_info.effective_priv);
  }

  if (access_info.flags.lr && !sim->reservable(paddr)) {
    throw trap_load_access_fault(access_info.effective_virt, access_info.transformed_vaddr, 0, 0);
  }

  if (actually_load) {
    perform_intrapage_load(vaddr, host_addr, paddr, len, bytes, access_info.flags);

    if (access_info.flags.lr) {
      load_reservation_address = paddr;
    }
  }
}

void mmu_t::load_slow_path(reg_t original_addr, std::size_t len,
  std::uint8_t* bytes, xlate_flags_t xlate_flags)
{
  assert(len > 0);

  if (likely(!xlate_flags.is_special_access())) {
    // Fast path for simple cases
    auto [tlb_hit, host_addr, paddr] = access_tlb(tlb_load, original_addr, TLB_FLAGS & ~TLB_CHECK_TRIGGERS);
    bool intrapage = (original_addr % PGSIZE) + len <= PGSIZE;
    bool aligned = (original_addr & (len - 1)) == 0;

    if (likely(tlb_hit && (aligned || (intrapage && is_misaligned_enabled())))) {
      return perform_intrapage_load(original_addr, host_addr, paddr, len, bytes, xlate_flags);
    }
  }

  auto access_info = generate_access_info(original_addr, LOAD, xlate_flags);
  reg_t transformed_addr = access_info.transformed_vaddr;

  if (check_triggers_load)
    check_triggers(triggers::OPERATION_LOAD,
      transformed_addr, access_info.effective_virt, len);

  const auto trap_type = xlate_flags.ss_access ? STORE : LOAD;
  if (access_info.flags.access_fault)
    throw_access_exception(access_info.effective_virt, transformed_addr, trap_type);

  if ((transformed_addr & (len - 1)) == 0) {
    load_slow_path_intrapage(len, bytes, access_info, true);
  } else {
    if (!is_misaligned_enabled())
      throw trap_load_address_misaligned(access_info.effective_virt, transformed_addr, 0, 0);

    reg_t len_page0 = std::min<reg_t>(len, PGSIZE - transformed_addr % PGSIZE);
    load_slow_path_intrapage(len_page0, bytes, access_info, !access_info.flags.require_alignment);
    if (len_page0 != len) {
      auto tail_access_info = generate_access_info(original_addr + len_page0, LOAD, access_info.flags);
      load_slow_path_intrapage(len - len_page0, bytes + len_page0, tail_access_info, !access_info.flags.require_alignment);
    }

    if (access_info.flags.require_alignment)
      throw_access_exception(access_info.effective_virt, transformed_addr, trap_type);
  }

  if (!proc)
    return;

  if (check_triggers_load)
    check_triggers(triggers::OPERATION_LOAD,
      transformed_addr, access_info.effective_virt, len, bytes);

  if (unlikely(proc->get_log_commits_enabled()))
    proc->state.log_mem_read.push_back(std::make_tuple(original_addr, 0, len));
}

inline void mmu_t::perform_intrapage_store(reg_t vaddr, uintptr_t host_addr, reg_t paddr, reg_t len, const uint8_t* bytes, xlate_flags_t xlate_flags)
{
  if (host_addr) {
     memcpy((char*)host_addr, bytes, len);
  } else if (!mmio_store(paddr, len, bytes)) {
    auto access_info = generate_access_info(vaddr, STORE, xlate_flags);
    throw trap_store_access_fault(access_info.effective_virt, access_info.transformed_vaddr, 0, 0);
  }

  if (tracer.interested_in_range(paddr, paddr + len, STORE))
    tracer.trace(paddr, len, STORE);
}

void mmu_t::store_slow_path_intrapage(reg_t len, const uint8_t* bytes, mem_access_info_t access_info, bool actually_store)
{
  reg_t vaddr = access_info.vaddr;
  auto [tlb_hit, host_addr, paddr] = access_tlb(tlb_store, vaddr, TLB_FLAGS);
  if (!tlb_hit || access_info.flags.is_special_access()) {
    paddr = translate(access_info, len);
    host_addr = (uintptr_t)sim->addr_to_mem(paddr);

    if (proc && proc->extension_enabled(EXT_ZICCID)) {
      // Maintain exclusion with all instruction TLBs
      for (auto [_, p2] : sim->get_harts())
        p2->mmu->flush_itlb_ppn(paddr >> PGSHIFT);

      tlb_store_reverse_tags.insert(paddr >> PGSHIFT);
    }

    if (!access_info.flags.is_special_access())
      refill_tlb(vaddr, paddr, (char*)host_addr, STORE, access_info.effective_priv);
  }

  if (actually_store)
    perform_intrapage_store(vaddr, host_addr, paddr, len, bytes, access_info.flags);
}

void mmu_t::store_slow_path(reg_t original_addr, std::size_t len,
    const std::uint8_t* bytes, xlate_flags_t xlate_flags,
    bool actually_store)
{
  if (likely(!xlate_flags.is_special_access())) {
    // Fast path for simple cases
    auto [tlb_hit, host_addr, paddr] = access_tlb(tlb_store, original_addr, TLB_FLAGS & ~TLB_CHECK_TRIGGERS);
    bool intrapage = (original_addr % PGSIZE) + len <= PGSIZE;
    bool aligned = (original_addr & (len - 1)) == 0;
    bool misaligned_ok = intrapage && is_misaligned_enabled();

    if (likely(tlb_hit && (aligned || misaligned_ok))) {
      if (actually_store)
        perform_intrapage_store(original_addr, host_addr, paddr, len, bytes, xlate_flags);
      return;
    }
  }

  auto access_info = generate_access_info(original_addr, STORE, xlate_flags);
  reg_t transformed_addr = access_info.transformed_vaddr;

  if (check_triggers_store) {
    if (actually_store) {
      check_triggers(triggers::OPERATION_STORE,
        transformed_addr, access_info.effective_virt, len, bytes);
    } else {
      check_triggers(triggers::OPERATION_STORE,
        transformed_addr, access_info.effective_virt, len);
    }
  }

  if (access_info.flags.access_fault)
    throw trap_store_access_fault(access_info.effective_virt, transformed_addr, 0, 0);

  if (transformed_addr & (len - 1)) {
    if (!is_misaligned_enabled())
      throw trap_store_address_misaligned(access_info.effective_virt, transformed_addr, 0, 0);

    if (access_info.flags.require_alignment)
      actually_store = false;

    reg_t len_page0 = std::min<reg_t>(len, PGSIZE - transformed_addr % PGSIZE);
    store_slow_path_intrapage(len_page0, bytes, access_info, actually_store);
    if (len_page0 != len) {
      auto tail_access_info = generate_access_info(original_addr + len_page0, STORE, access_info.flags);
      store_slow_path_intrapage(len - len_page0, bytes + len_page0, tail_access_info, actually_store);
    }

    if (access_info.flags.require_alignment)
      throw trap_store_access_fault(access_info.effective_virt, transformed_addr, 0, 0);
  } else {
    store_slow_path_intrapage(len, bytes, access_info, actually_store);
  }

  if (actually_store && proc && unlikely(proc->get_log_commits_enabled())) {
    for (size_t offset = 0; offset < len; offset += sizeof(reg_t)) {
      auto this_size = std::min(len - offset, sizeof(reg_t));
      auto this_data = reg_from_bytes(this_size, bytes + offset);
      proc->state.log_mem_write.push_back(std::make_tuple(original_addr + offset, this_data, this_size));
    }
  }
}

bool mmu_t::flush_tlb_ppn(reg_t ppn, dtlb_entry_t* tlb, reverse_tags_t& filter)
{
  if (!filter.contains(ppn))
    return false;

  filter.clear();

  for (size_t i = 0; i < TLB_ENTRIES; i++) {
    auto entry_ppn = tlb[i].data.target_addr >> PGSHIFT;
    if (entry_ppn == ppn)
      tlb[i].tag = -1;
    else if (tlb[i].tag != (reg_t)-1)
      filter.insert(entry_ppn);
  }

  return true;
}

void mmu_t::flush_stlb_ppn(reg_t ppn)
{
  flush_tlb_ppn(ppn, tlb_store, tlb_store_reverse_tags);
}

void mmu_t::flush_itlb_ppn(reg_t ppn)
{
  if (flush_tlb_ppn(ppn, tlb_insn, tlb_insn_reverse_tags))
    flush_icache();
}

tlb_entry_t mmu_t::refill_tlb(reg_t vaddr, reg_t paddr, char* host_addr, access_type type, reg_t mode)
{
  reg_t idx = (vaddr >> PGSHIFT) % TLB_ENTRIES;
  reg_t expected_tag = vaddr >> PGSHIFT;
  reg_t base_paddr = paddr & ~reg_t(PGSIZE - 1);

  tlb_entry_t entry = {uintptr_t(host_addr) - (vaddr % PGSIZE), paddr - (vaddr % PGSIZE)};

  if (in_mprv()
      || !pmp_homogeneous(base_paddr, PGSIZE)
      || active_mmpt(mode)
      || (proc && proc->get_log_commits_enabled()))
    return entry;

  auto trace_flag = tracer.interested_in_range(base_paddr, base_paddr + PGSIZE, type) ? TLB_CHECK_TRACER : 0;
  auto mmio_flag = host_addr ? 0 : TLB_MMIO;

  switch (type) {
    case FETCH:
      tlb_insn[idx].data = entry;
      tlb_insn[idx].tag = expected_tag | (check_triggers_fetch ? TLB_CHECK_TRIGGERS : 0) | trace_flag | mmio_flag;
      break;
    case LOAD:
      tlb_load[idx].data = entry;
      tlb_load[idx].tag = expected_tag | (check_triggers_load ? TLB_CHECK_TRIGGERS : 0) | trace_flag | mmio_flag;
      break;
    case STORE:
      tlb_store[idx].data = entry;
      tlb_store[idx].tag = expected_tag | (check_triggers_store ? TLB_CHECK_TRIGGERS : 0) | trace_flag | mmio_flag;
      break;
    default:
      abort();
  }

  return entry;
}

class always_fail_pmp_t : public base_pmpaddr_csr_t {
 public:
  always_fail_pmp_t() : base_pmpaddr_csr_t(nullptr, 0, 0) {}
  bool access_ok(access_type UNUSED type, reg_t UNUSED mode, bool UNUSED hlvx) const noexcept override { return false; }
  reg_t read() const noexcept override { abort(); }
} always_fail_pmp;

std::optional<base_pmpaddr_csr_t*> mmu_t::pmp_lookup(reg_t addr, reg_t len, size_t start, size_t pmp_num)
{
  reg_t gran = reg_t(1) << proc->lg_pmp_granularity;
  reg_t addr_aligned = addr & -gran;
  reg_t len_aligned = ((addr + len + gran - 1) & -gran) - addr_aligned;

  for (size_t i = 0; i < pmp_num; i++) {
    // Check each 4-byte sector of the access
    bool any_match = false;
    bool all_match = true;
    for (reg_t offset = 0; offset < len_aligned; offset += gran) {
      bool match = proc->state.pmpaddr[start + i]->match4(addr_aligned + offset);
      any_match |= match;
      all_match &= match;
    }

    if (any_match) {
      // If the PMP matches only a strict subset of the access, fail it
      if (!all_match)
        return &always_fail_pmp;

      return proc->state.pmpaddr[start + i].get();
    }
  }

  return std::nullopt;
}

bool mmu_t::pmp_ok(reg_t addr, reg_t len, access_type type, reg_t mode, bool hlvx)
{
  // The debug module implementation relies on firmware (ROM) owned by spike.
  // The Debug Module address region is hidden from normal software.
  // A hart can access it only in debug mode.
  if (proc && sim && sim->is_debug_module_access(addr, len))
    return proc->state.debug_mode;

  if (!proc || proc->n_pmp == 0)
    return true;

  if (auto pmp = pmp_lookup(addr, len, 0, proc->n_pmp); pmp.has_value())
    return (*pmp)->access_ok(type, mode, hlvx);

  // in case matching region is not found
  const bool mseccfg_mml = proc->state.mseccfg->get_mml();
  const bool mseccfg_mmwp = proc->state.mseccfg->get_mmwp();
  return ((mode == PRV_M) && !mseccfg_mmwp
      && (!mseccfg_mml || ((type == LOAD) || (type == STORE))));
}

bool mmu_t::spmp_ok(reg_t addr, reg_t len, access_type type, reg_t mode)
{
  if (!proc)
    return true;

  if (auto pmp = pmp_lookup(addr, len, proc->n_pmp, proc->state.max_pmp - proc->n_pmp); pmp.has_value())
    return (*pmp)->access_ok(type, mode, false);

  return true;
}

static reg_t mpt_access_mask(access_type type)
{
  switch (type) {
    case FETCH: return MPTE_XWR_X;
    case LOAD: return MPTE_XWR_R;
    case STORE: return MPTE_XWR_W;
    default: abort();
  }
}

smmpt_status_t smmpt_check(reg_t mmpt, unsigned xlen, reg_t addr, reg_t len,
                           reg_t required_xwr, const smmpt_mpte_loader_t& load_mpte)
{
  const bool rv32 = xlen == 32;
  const reg_t mode = get_field(mmpt, rv32 ? MMPT32_MODE : MMPT_MODE);
  if (mode == MMPT_MODE_OFF || mode > (rv32 ? MMPT_MODE_34 : MMPT_MODE_64))
    return smmpt_status_t::OFF;
  if (len == 0)
    return smmpt_status_t::PASS;

  const int levels = rv32 ? 2 : mode + 2;
  const unsigned entry_size = rv32 ? sizeof(uint32_t) : sizeof(uint64_t);
  const unsigned tuple_bits = rv32 ? 3 : 4;
  const unsigned index_bits = rv32 ? 10 : 9;
  const unsigned root_index_bits = mode == MMPT_MODE_64 ? 12 : 9;
  const unsigned range_offset_bits = PGSHIFT + tuple_bits;
  const unsigned address_bits = range_offset_bits + (levels - 1) * index_bits + root_index_bits;
  const reg_t max_address = ~reg_t(0) >> (64 - address_bits);
  const reg_t end = addr + (len - 1);
  if (end < addr || end > max_address)
    return smmpt_status_t::FAULT;

  const reg_t root = (mmpt & (rv32 ? MMPT32_PPN : MMPT_PPN)) << PGSHIFT;
  const reg_t nonleaf_reserved = rv32 ? MPTE32_NONLEAF_RSVD : MPTE_NONLEAF_RSVD;
  const reg_t leaf_reserved = rv32 ? MPTE32_LEAF_RSVD : MPTE_LEAF_RSVD;
  const reg_t first_page = addr & -PGSIZE;
  const reg_t last_page = end & -PGSIZE;
  for (reg_t page = first_page;; page += PGSIZE) {
    reg_t base = root;
    for (int level = levels - 1; level >= 0; --level) {
      const unsigned index_shift = range_offset_bits + level * index_bits;
      const unsigned width = level == levels - 1 ? root_index_bits : index_bits;
      const reg_t idx = (page >> index_shift) & ((reg_t(1) << width) - 1);
      reg_t mpte;
      if (!load_mpte(base + idx * entry_size, entry_size, &mpte) || !(mpte & MPTE_V))
        return smmpt_status_t::FAULT;

      if (!(mpte & MPTE_L)) {
        if ((mpte & nonleaf_reserved) || level == 0)
          return smmpt_status_t::FAULT;
        base = (mpte >> MPTE_PPN_SHIFT) << PGSHIFT;
        continue;
      }

      reg_t tuples = mpte >> MPTE_XWR_SHIFT;
      reg_t pi = 0;
      if (mpte & MPTE_N) {
        const reg_t valid_g = rv32 ? 6 : 4;
        if ((mpte & MPTE_NAPOT_RSVD) || get_field(mpte, MPTE_NAPOT_G) != valid_g)
          return smmpt_status_t::FAULT;
        tuples &= MPTE_XWR_MASK;
      } else {
        if (mpte & leaf_reserved)
          return smmpt_status_t::FAULT;
        const unsigned tuple_shift = level == 0 ? PGSHIFT : index_shift - tuple_bits;
        pi = (page >> tuple_shift) & ((reg_t(1) << tuple_bits) - 1);
      }

      for (reg_t remaining = tuples; remaining; remaining >>= 3) {
        if ((remaining & MPTE_XWR_W) && !(remaining & MPTE_XWR_R))
          return smmpt_status_t::FAULT;
      }
      const reg_t xwr = (tuples >> (pi * 3)) & MPTE_XWR_MASK;
      if ((xwr & required_xwr) != required_xwr)
        return smmpt_status_t::FAULT;
      break;
    }

    if (page == last_page)
      return smmpt_status_t::PASS;
  }
}

smmpt_status_t smmpt43_check(reg_t mmpt, reg_t addr, reg_t len, access_type type,
                             reg_t mode, const smmpt43_mpte_loader_t& load_mpte)
{
  if (mode == PRV_M || get_field(mmpt, MMPT_MODE) != MMPT_MODE_43)
    return smmpt_status_t::OFF;
  return smmpt_check(mmpt, 64, addr, len, mpt_access_mask(type),
                     [&load_mpte](reg_t paddr, size_t, reg_t* mpte) { return load_mpte(paddr, mpte); });
}

reg_t mmu_t::active_mmpt(reg_t effective_priv) const
{
  if (effective_priv == PRV_M || !proc || !proc->extension_enabled_const(EXT_SMMPT) || !proc->state.mmpt)
    return 0;
  return proc->state.mmpt->read();
}

smmpt_status_t mmu_t::smmpt_check(reg_t addr, reg_t len, access_type type, reg_t mode, bool ss_access)
{
  const reg_t mmpt = active_mmpt(mode);
  if (!mmpt)
    return smmpt_status_t::OFF;

  const reg_t required_xwr = ss_access ? MPTE_XWR_R | MPTE_XWR_W : mpt_access_mask(type);
  return ::smmpt_check(mmpt, proc->get_const_xlen(), addr, len, required_xwr,
      [this](reg_t paddr, size_t size, reg_t* mpte) {
        // MPTE reads use M-mode PMP checks and MBE, which is fixed to the target endianness.
        if (!pmp_ok(paddr, size, LOAD, PRV_M, false))
          return false;
        if (size == sizeof(uint32_t))
          return load_table_entry<uint32_t>(paddr, mpte);
        return load_table_entry<uint64_t>(paddr, mpte);
      });
}

reg_t mmu_t::pmp_homogeneous(reg_t addr, reg_t len)
{
  if ((addr | len) & (len - 1))
    abort();

  if (!proc)
    return true;

  const size_t pmp_num = proc->extension_enabled_const(EXT_SSPMP)
                           ? proc->state.max_pmp : proc->n_pmp;

  for (size_t i = 0; i < pmp_num; i++)
    if (proc->state.pmpaddr[i]->subset_match(addr, len))
      return false;

  return true;
}

std::tuple<reg_t, reg_t> mmu_t::s2xlate(mem_access_info_t access_info, reg_t gpa, access_type type, access_type trap_type, bool is_for_vs_pt_addr)
{
  const reg_t gva = access_info.transformed_vaddr;
  const bool virt = access_info.effective_virt;
  const bool hlvx = access_info.flags.hlvx && !is_for_vs_pt_addr;
  const bool ss_access = access_info.flags.ss_access && !is_for_vs_pt_addr;

  if (!virt)
    return std::make_tuple(gpa, 0);

  const vm_info vm = decode_vm_info(proc->get_const_xlen(), true, 0, proc->get_state()->hgatp->read());
  if (vm.levels == 0)
    return std::make_tuple(gpa, 0);

  const int maxgpabits = vm.levels * vm.idxbits + vm.widenbits + PGSHIFT;
  const reg_t maxgpa = (1ULL << maxgpabits) - 1;

  const bool mxr = !is_for_vs_pt_addr && (proc->state.sstatus->readvirt(false) & MSTATUS_MXR);
  // tinst is set to 0x3000/0x3020 - for RV64 read/write respectively for
  // VS-stage address translation (for spike HSXLEN == VSXLEN always) else
  // tinst is set to 0x2000/0x2020 - for RV32 read/write respectively for
  // VS-stage address translation else set to 0
  const int tinst = !is_for_vs_pt_addr ? 0 :
    (proc->get_const_xlen() == 64 ? 0x3000 : 0x2000) + (type == STORE ? 0x20 : 0);

  reg_t base = vm.ptbase;
  if ((gpa & ~maxgpa) == 0) {
    for (int i = vm.levels - 1; i >= 0; i--) {
      int ptshift = i * vm.idxbits;
      int idxbits = (i == (vm.levels - 1)) ? vm.idxbits + vm.widenbits : vm.idxbits;
      reg_t idx = (gpa >> (PGSHIFT + ptshift)) & ((reg_t(1) << idxbits) - 1);

      // check that physical address of PTE is legal
      auto pte_paddr = base + idx * vm.ptesize;
      reg_t pte = pte_load(pte_paddr, gva, virt, trap_type, vm.ptesize);
      reg_t ppn = (pte & ~reg_t(PTE_ATTR)) >> PTE_PPN_SHIFT;
      bool pbmte = proc->get_state()->menvcfg->read() & MENVCFG_PBMTE;
      bool hade = proc->get_state()->menvcfg->read() & MENVCFG_ADUE;
      auto pte_pbmt = get_field(pte, PTE_PBMT);
      int napot_bits = ((pte & PTE_N) ? (ctz(ppn) + 1) : 0);

      if (pte & PTE_RSVD) {
        break;
      } else if (!proc->extension_enabled(EXT_SVRSW60T59B) && (pte & PTE_SVRSW60T59B)) {
        break;
      } else if (!proc->extension_enabled(EXT_SVNAPOT) && (pte & PTE_N)) {
        break;
      } else if (!pbmte && pte_pbmt) {
        break;
      } else if (pte_pbmt == PBMT_RES) {
        break;
      } else if (PTE_TABLE(pte)) { // next level of page table
        if (pte & (PTE_D | PTE_A | PTE_U | PTE_N | PTE_PBMT))
          break;
        base = ppn << PGSHIFT;
      } else if (!(pte & PTE_V) || (!(pte & PTE_R) && (pte & PTE_W))) {
        break;
      } else if (((pte & PTE_N) && (ppn == 0 || i != 0)) || (napot_bits != 0 && napot_bits != 4)) {
        break;
      } else if (!(pte & PTE_U)) {
        break;
      } else if (type == FETCH || hlvx      ? !(pte & PTE_X) :
                 type == LOAD && !ss_access ? !(pte & PTE_R) && !(mxr && (pte & PTE_X)) :
                                              !((pte & PTE_R) && (pte & PTE_W))) {
        break;
      } else if ((ppn & ((reg_t(1) << ptshift) - 1)) != 0) {
        break;
      } else {
        reg_t ad = PTE_A | ((type == STORE) * PTE_D);

        if ((pte & ad) != ad) {
          if (hade) {
            // set accessed and possibly dirty bits
            pte |= ad;
            pte_store(pte_paddr, pte, gva, virt, trap_type, vm.ptesize);
          } else {
            // take exception if access or possibly dirty bit is not set.
            break;
          }
        }

        reg_t vpn = gpa >> PGSHIFT;
        reg_t page_mask = (reg_t(1) << PGSHIFT) - 1;

        reg_t page_base = ((ppn & ~((reg_t(1) << napot_bits) - 1))
                          | (vpn & ((reg_t(1) << napot_bits) - 1))
                          | (vpn & ((reg_t(1) << ptshift) - 1))) << PGSHIFT;
        return std::make_tuple(page_base | (gpa & page_mask), pte);
      }
    }
  }

  switch (trap_type) {
    case FETCH: throw trap_instruction_guest_page_fault(gva, gpa >> 2, tinst);
    case LOAD: throw trap_load_guest_page_fault(gva, gpa >> 2, tinst);
    case STORE: throw trap_store_guest_page_fault(gva, gpa >> 2, tinst);
    default: abort();
  }
}

bool mmu_t::svukte_qualified(mem_access_info_t access_info)
{
  state_t* state = proc->get_state();

  if (access_info.effective_priv != PRV_U)
    return false;

  bool ukte = get_field(state->senvcfg->read(), SENVCFG_UKTE);
  if (access_info.flags.forced_virt && state->prv == PRV_U)
    ukte = get_field(state->hstatus->read(), HSTATUS_HUKTE);

  if (!ukte)
    return false;

  reg_t mode_mask = proc->get_xlen() == 32 ? SATP32_MODE : SATP64_MODE;
  if (get_field(proc->get_state()->satp->readvirt(access_info.effective_virt), mode_mask) == 0)
    return false;

  return true;
}

bool mmu_t::svukte_fault(reg_t addr, mem_access_info_t access_info)
{
  if (!svukte_qualified(access_info))
    return false;

  return addr >> (proc->get_xlen() - 1);
}

reg_t mmu_t::walk(mem_access_info_t access_info)
{
  const access_type type = access_info.type;
  const reg_t addr = access_info.transformed_vaddr;
  const bool virt = access_info.effective_virt;
  const bool hlvx = access_info.flags.hlvx;
  const reg_t mode = access_info.effective_priv;
  const reg_t page_mask = (reg_t(1) << PGSHIFT) - 1;
  const reg_t satp = proc->get_state()->satp->readvirt(virt);
  const vm_info vm = decode_vm_info(proc->get_const_xlen(), false, mode, satp);
  const bool ss_access = access_info.flags.ss_access;
  const access_type trap_type = ss_access ? STORE : type;

  if (ss_access && vm.levels == 0)
    throw trap_store_access_fault(virt, addr, 0, 0);

  if (vm.levels == 0) {
    auto [gpa, _] = s2xlate(access_info, addr & ((reg_t(2) << (proc->xlen-1))-1), type, trap_type, false);
    return gpa & ~page_mask; // zero-extend from xlen
  }

  if (svukte_fault(addr, access_info)) {
    throw_page_fault_exception(virt, addr, trap_type);
  }

  const bool s_mode = mode == PRV_S;
  const bool sum = proc->state.sstatus->readvirt(virt) & MSTATUS_SUM;
  const bool mxr = (proc->state.sstatus->readvirt(false) | proc->state.sstatus->readvirt(virt)) & MSTATUS_MXR;

  // verify bits xlen-1:va_bits-1 are all equal
  const int va_bits = PGSHIFT + vm.levels * vm.idxbits;
  const reg_t mask = (reg_t(1) << (proc->xlen - (va_bits-1))) - 1;
  const reg_t masked_msbs = (addr >> (va_bits-1)) & mask;
  if (masked_msbs != 0 && masked_msbs != mask)
    throw_page_fault_exception(virt, addr, trap_type);

  reg_t base = vm.ptbase;
  for (int i = vm.levels - 1; i >= 0; i--) {
    const int ptshift = i * vm.idxbits;
    const reg_t idx = (addr >> (PGSHIFT + ptshift)) & ((1 << vm.idxbits) - 1);

    // check that physical address of PTE is legal
    const auto [pte_paddr, _] = s2xlate(access_info, base + idx * vm.ptesize, LOAD, trap_type, true);
    const reg_t pte = pte_load(pte_paddr, addr, virt, trap_type, vm.ptesize);
    const reg_t ppn = (pte & ~reg_t(PTE_ATTR)) >> PTE_PPN_SHIFT;
    const bool pbmte = virt ? (proc->get_state()->henvcfg->read() & HENVCFG_PBMTE) : (proc->get_state()->menvcfg->read() & MENVCFG_PBMTE);
    const bool hade = virt ? (proc->get_state()->henvcfg->read() & HENVCFG_ADUE) : (proc->get_state()->menvcfg->read() & MENVCFG_ADUE);
    const bool sse = virt ? (proc->get_state()->henvcfg->read() & HENVCFG_SSE) : (proc->get_state()->menvcfg->read() & MENVCFG_SSE);
    const bool ss_page = !(pte & PTE_R) && (pte & PTE_W) && !(pte & PTE_X);
    const auto pte_pbmt = get_field(pte, PTE_PBMT);
    const int napot_bits = ((pte & PTE_N) ? (ctz(ppn) + 1) : 0);

    if (pte & PTE_RSVD) {
      break;
    } else if (!proc->extension_enabled(EXT_SVRSW60T59B) && (pte & PTE_SVRSW60T59B)) {
        break;
    } else if (!proc->extension_enabled(EXT_SVNAPOT) && (pte & PTE_N)) {
      break;
    } else if (!pbmte && pte_pbmt) {
      break;
    } else if (pte_pbmt == PBMT_RES) {
      break;
    } else if (PTE_TABLE(pte)) { // next level of page table
      if (pte & (PTE_D | PTE_A | PTE_U | PTE_N | PTE_PBMT))
        break;
      base = ppn << PGSHIFT;
    } else if ((pte & PTE_U) ? s_mode && (type == FETCH || !sum) : !s_mode) {
      break;
    } else if (!(pte & PTE_V) ||
              (!(pte & PTE_R) && (pte & PTE_W) && ((!sse && !(pte & PTE_X)) || (pte & PTE_X)))) {
      // invalid
      // not shadow stack access xwr=110 or xwr=010 page cause page fault
      // shadow stack access with PTE_X moved to following check
      break;
    } else if (((pte & PTE_N) && (ppn == 0 || i != 0)) || (napot_bits != 0 && napot_bits != 4)) {
      break;
    } else if ((ppn & ((reg_t(1) << ptshift) - 1)) != 0) {
      break;
    } else if (ss_page && ((type == STORE && !ss_access) || access_info.flags.clean_inval)) {
      // non-shadow-stack store or CBO with xwr = 010 causes access-fault
      throw trap_store_access_fault(virt, addr, 0, 0);
    } else if (ss_page && type == FETCH) {
      // fetch from shadow stack pages cause instruction access-fault
      throw trap_instruction_access_fault(virt, addr, 0, 0);
    } else if ((((pte & PTE_R) && (pte & PTE_W)) || (pte & PTE_X)) && ss_access) {
      // shadow stack access cause store access fault if xwr!=010 and xwr!=001
      throw trap_store_access_fault(virt, addr, 0, 0);
    } else if (type == FETCH || hlvx      ? !(pte & PTE_X) :
               type == LOAD && !ss_access ? !(sse && ss_page) && !(pte & PTE_R) && !(mxr && (pte & PTE_X)) :
                                            !(pte & PTE_W)) {
      break;
    } else {
      const reg_t ad = PTE_A | ((type == STORE) * PTE_D);

      if ((pte & ad) != ad) {
        if (hade) {
          // Check for write permission to the first-stage PT in second-stage
          // PTE and set the D bit in the second-stage PTE if needed
          s2xlate(access_info, base + idx * vm.ptesize, STORE, trap_type, true);
          // set accessed and possibly dirty bits.
          pte_store(pte_paddr, pte | ad, addr, virt, trap_type, vm.ptesize);
        } else {
          // take exception if access or possibly dirty bit is not set.
          break;
        }
      }

      // for superpage or Svnapot NAPOT mappings, make a fake leaf PTE for the TLB's benefit.
      const reg_t vpn = addr >> PGSHIFT;

      const reg_t page_base = ((ppn & ~((reg_t(1) << napot_bits) - 1))
                            | (vpn & ((reg_t(1) << napot_bits) - 1))
                            | (vpn & ((reg_t(1) << ptshift) - 1))) << PGSHIFT;
      const reg_t phys = page_base | (addr & page_mask);
      const auto [gpa, g_pte] = s2xlate(access_info, phys, type, trap_type, false);

      auto combined_pbmt = pte_pbmt != PBMT_PMA ? pte_pbmt : get_field(g_pte, PTE_PBMT);
      if (ss_access && combined_pbmt == PBMT_IO)
        throw trap_store_access_fault(virt, addr, 0, 0);

      return gpa & ~page_mask;
    }
  }

  throw_page_fault_exception(virt, addr, trap_type);
}

void mmu_t::register_memtracer(memtracer_t* t)
{
  flush_tlb();
  tracer.hook(t);
}

reg_t mmu_t::get_pmlen(bool effective_virt, reg_t effective_priv, xlate_flags_t flags) const {
  if (!proc || proc->get_xlen() != 64 || flags.hlvx)
    return 0;

  reg_t pmm = 0;
  if (effective_priv == PRV_M)
    pmm = get_field(proc->state.mseccfg->read(), MSECCFG_PMM);
  else if ((proc->state.sstatus->readvirt(false) | proc->state.sstatus->readvirt(effective_virt)) & MSTATUS_MXR)
    pmm = 0;
  else if (!effective_virt && (effective_priv == PRV_S || (!proc->extension_enabled('S') && effective_priv == PRV_U)))
    pmm = get_field(proc->state.menvcfg->read(), MENVCFG_PMM);
  else if (effective_virt && effective_priv == PRV_S)
    pmm = get_field(proc->state.henvcfg->read(), HENVCFG_PMM);
  else if (proc->state.prv == PRV_U && flags.forced_virt)
    pmm = get_field(proc->state.hstatus->read(), HSTATUS_HUPMM);
  else if (effective_priv == PRV_U)
    pmm = get_field(proc->state.senvcfg->read(), SENVCFG_PMM);
  else
    assert(false);

  switch (pmm) {
    case 2: return 7;
    case 3: return 16;
  }
  return 0;
}

mem_access_info_t mmu_t::generate_access_info(reg_t addr, access_type type, xlate_flags_t xlate_flags) {
  if (!proc)
    return {addr, addr, 0, false, {}, type};
  bool virt = proc->state.v;
  reg_t mode = proc->state.prv;
  reg_t transformed_addr = addr;
  if (type != FETCH) {
    if (in_mprv()) {
      mode = get_field(proc->state.mstatus->read(), MSTATUS_MPP);
      if (get_field(proc->state.mstatus->read(), MSTATUS_MPV) && mode != PRV_M)
        virt = true;
    }
    if (xlate_flags.forced_virt) {
      virt = true;
      mode = get_field(proc->state.hstatus->read(), HSTATUS_SPVP);
    }
    auto xlen = proc->get_const_xlen();
    reg_t pmlen = get_pmlen(virt, mode, xlate_flags);
    reg_t satp = proc->state.satp->readvirt(virt);
    bool is_physical_addr = mode == PRV_M || get_field(satp, SATP64_MODE) == SATP_MODE_OFF;
    transformed_addr = is_physical_addr ? zext(addr, xlen - pmlen) : sext(addr, xlen - pmlen);
  }
  return {addr, transformed_addr, mode, virt, xlate_flags, type};
}
