// See LICENSE for license details.

#ifndef _RISCV_MMU_H
#define _RISCV_MMU_H

#include "bloom_filter.h"
#include "decode.h"
#include "trap.h"
#include "common.h"
#include "simif.h"
#include "processor.h"
#include "memtracer.h"
#include "../fesvr/byteorder.h"
#include "triggers.h"
#include "cfg.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdlib>
#include <functional>

// virtual memory configuration
#define PGSHIFT 12
const reg_t PGSIZE = 1 << PGSHIFT;

#define PBMT_PMA 0
#define PBMT_NC  1
#define PBMT_IO  2
#define PBMT_RES 3

// observability hooks for load, store and fetch
// intentionally empty not to cause runtime overhead
// can be redefined if needed 
#ifndef MMU_OBSERVE_FETCH
#define MMU_OBSERVE_FETCH(addr, insn, length)
#endif

#ifndef MMU_OBSERVE_LOAD
#define MMU_OBSERVE_LOAD(addr, data, length)
#endif

#ifndef MMU_OBSERVE_STORE
#define MMU_OBSERVE_STORE(addr, data, length)
#endif

struct insn_fetch_t
{
  insn_func_t func;
  insn_t insn;
};

struct icache_entry_t {
  reg_t tag;
  icache_entry_t* next;
  insn_fetch_t data;
};

struct tlb_entry_t {
  uintptr_t host_addr;
  reg_t target_addr;
};

struct dtlb_entry_t {
  tlb_entry_t data;
  reg_t tag;
};

struct xlate_flags_t {
  const bool forced_virt : 1 {false};
  const bool hlvx : 1 {false};
  const bool lr : 1 {false};
  const bool ss_access : 1 {false};
  const bool clean_inval : 1 {false};
  const bool access_fault : 1 {false};
  const bool require_alignment : 1 {false};

  bool is_special_access() const {
    return forced_virt || hlvx || lr || ss_access || clean_inval || access_fault || require_alignment;
  }
};

struct mem_access_info_t {
  const reg_t vaddr;
  const reg_t transformed_vaddr;
  const reg_t effective_priv;
  const bool effective_virt;
  const xlate_flags_t flags;
  const access_type type;
};

enum class smmpt_status_t {
  OFF,
  PASS,
  FAULT,
};

using smmpt43_mpte_loader_t = std::function<bool(reg_t, reg_t*)>;
smmpt_status_t smmpt43_check(reg_t mmpt, reg_t paddr, reg_t len, access_type type,
                             reg_t mode, const smmpt43_mpte_loader_t& load_mpte);
using smmpt_mpte_loader_t = std::function<bool(reg_t, size_t, reg_t*)>;
smmpt_status_t smmpt_check(reg_t mmpt, unsigned xlen, reg_t paddr, reg_t len,
                           reg_t required_xwr, const smmpt_mpte_loader_t& load_mpte);

[[noreturn]] void throw_access_exception(bool virt, reg_t addr, access_type type);
[[noreturn]] void throw_page_fault_exception(bool virt, reg_t addr, access_type type);

// this class implements a processor's port into the virtual memory system.
// an MMU and instruction cache are maintained for simulator performance.
class mmu_t
{
private:
  reg_t get_pmlen(bool effective_virt, reg_t effective_priv, xlate_flags_t flags) const;
  mem_access_info_t generate_access_info(reg_t addr, access_type type, xlate_flags_t xlate_flags);

public:
  mmu_t(simif_t* sim, endianness_t endianness, processor_t* proc, reg_t cache_blocksz);
  ~mmu_t();

  template<typename T>
  T ALWAYS_INLINE load(reg_t addr, xlate_flags_t xlate_flags = {}) {
    target_endian<T> res;
    bool aligned = (addr & (sizeof(T) - 1)) == 0;
    auto [tlb_hit, host_addr, _] = access_tlb(tlb_load, addr);

    if (likely(!xlate_flags.is_special_access() && aligned && tlb_hit)) {
      res = *(target_endian<T>*)host_addr;
    } else {
      load_slow_path(addr, sizeof(T), (uint8_t*)&res, xlate_flags);
    }

    MMU_OBSERVE_LOAD(addr,from_target(res),sizeof(T));

    return from_target(res);
  }

  template<typename T>
  T load_reserved(reg_t addr) {
    return load<T>(addr, {.lr=true, .require_alignment=true});
  }

  template<typename T>
  T guest_load(reg_t addr) {
    return load<T>(addr, {.forced_virt = true});
  }

  template<typename T>
  T guest_load_x(reg_t addr) {
    return load<T>(addr, {.forced_virt=true, .hlvx=true});
  }

  // shadow stack load
  template<typename T>
  T ss_load(reg_t addr) {
    bool misaligned = addr % sizeof(T);
    return load<T>(addr, {.ss_access=true, .access_fault=misaligned});
  }

  template<typename T>
  T load_acquire(reg_t addr) {
    return load<T>(addr, {.require_alignment=enforce_amo_alignment(addr, sizeof(T))});
  }

  template<typename T>
  void ALWAYS_INLINE store(reg_t addr, T val, xlate_flags_t xlate_flags = {}) {
    MMU_OBSERVE_STORE(addr, val, sizeof(T));
    bool aligned = (addr & (sizeof(T) - 1)) == 0;
    auto [tlb_hit, host_addr, _] = access_tlb(tlb_store, addr);

    if (!xlate_flags.is_special_access() && likely(aligned && tlb_hit)) {
      *(target_endian<T>*)host_addr = to_target(val);
    } else {
      target_endian<T> target_val = to_target(val);
      store_slow_path(addr, sizeof(T), (const uint8_t*)&target_val, xlate_flags, true);
    }
  }

  template<typename T>
  void guest_store(reg_t addr, T val) {
    store(addr, val, {.forced_virt=true});
  }

  // shadow stack store
  template<typename T>
  void ss_store(reg_t addr, T val) {
    bool misaligned = addr % sizeof(T);
    store<T>(addr, val, {.ss_access=true, .access_fault=misaligned});
  }

  template<typename T>
  void store_release(reg_t addr, T val) {
    store<T>(addr, val, {.require_alignment=enforce_amo_alignment(addr, sizeof(T))});
  }

  // AMO/Zicbom faults should be reported as store faults
  #define convert_load_traps_to_store_traps(BODY) \
    try { \
      BODY \
    } catch (trap_load_address_misaligned& t) { \
      throw trap_store_address_misaligned(t.has_gva(), t.get_tval(), t.get_tval2(), t.get_tinst()); \
    } catch (trap_load_page_fault& t) { \
      throw trap_store_page_fault(t.has_gva(), t.get_tval(), t.get_tval2(), t.get_tinst()); \
    } catch (trap_load_access_fault& t) { \
      throw trap_store_access_fault(t.has_gva(), t.get_tval(), t.get_tval2(), t.get_tinst()); \
    } catch (trap_load_guest_page_fault& t) { \
      throw trap_store_guest_page_fault(t.get_tval(), t.get_tval2(), t.get_tinst()); \
    }

  inline bool enforce_amo_alignment(reg_t addr, size_t size)
  {
    if (proc->extension_enabled(EXT_ZAMA16B))
      return (addr / 16) != ((addr + size - 1) / 16);

    return addr & (size - 1);
  }

  // template for functions that perform an atomic memory operation
  template<typename T, typename op>
  T amo(reg_t addr, op f) {
    convert_load_traps_to_store_traps({
      store_slow_path(addr, sizeof(T), nullptr, {.require_alignment=enforce_amo_alignment(addr, sizeof(T))}, false);
      auto lhs = load<T>(addr);
      store<T>(addr, f(lhs));
      return lhs;
    })
  }

  // for shadow stack amoswap
  template<typename T>
  T ssamoswap(reg_t addr, reg_t value) {
    convert_load_traps_to_store_traps({
      store_slow_path(addr, sizeof(T), nullptr, {.ss_access=true, .require_alignment=true}, false);
      auto data = load<T>(addr, {.ss_access=true});
      store<T>(addr, value, {.ss_access=true});
      return data;
    })
  }

  template<typename T>
  T amo_compare_and_swap(reg_t addr, T comp, T swap) {
    convert_load_traps_to_store_traps({
      store_slow_path(addr, sizeof(T), nullptr, {.require_alignment=enforce_amo_alignment(addr, sizeof(T))}, false);
      auto lhs = load<T>(addr);
      if (lhs == comp)
        store<T>(addr, swap);
      return lhs;
    })
  }

  void cbo_zero(reg_t addr) {
    auto access_info = generate_access_info(addr, STORE, {});
    reg_t transformed_addr = access_info.transformed_vaddr;

    check_triggers(triggers::OPERATION_STORE, transformed_addr & ~(blocksz - 1),
      access_info.effective_virt, blocksz);

    reg_t paddr = translate(access_info, 1) - (transformed_addr & (blocksz - 1));
    if (auto host_addr = sim->addr_to_mem(paddr)) {
      if (tracer.interested_in_range(paddr, paddr + blocksz, STORE))
        tracer.trace(paddr, blocksz, STORE);
      memset(host_addr, 0, blocksz);
    } else {
      throw trap_store_access_fault(access_info.effective_virt, transformed_addr, 0, 0);
    }
  }

  void clean_inval(reg_t addr, bool clean, bool inval) {
    auto access_info = generate_access_info(addr, LOAD, {.clean_inval = true});
    reg_t transformed_addr = access_info.transformed_vaddr;

    check_triggers(triggers::OPERATION_STORE, transformed_addr & ~(blocksz - 1),
      access_info.effective_virt, blocksz);
    convert_load_traps_to_store_traps({
      const reg_t paddr = translate(access_info, 1) - (transformed_addr & (blocksz - 1));
      if (sim->reservable(paddr)) {
        if (tracer.interested_in_range(paddr, paddr + blocksz, LOAD))
          tracer.clean_invalidate(paddr, blocksz, clean, inval);
      } else {
        throw trap_store_access_fault(access_info.effective_virt, transformed_addr, 0, 0);
      }
    })
  }

  inline void yield_load_reservation()
  {
    load_reservation_address = (reg_t)-1;
  }

  inline bool check_load_reservation(reg_t vaddr, size_t size)
  {
    if (vaddr & (size-1)) {
      // Raise either access fault or misaligned exception
      store_slow_path(vaddr, size, nullptr, {.require_alignment=true}, false);
    }

    auto [tlb_hit, _, paddr] = access_tlb(tlb_store, vaddr);
    if (!tlb_hit)
      paddr = translate(generate_access_info(vaddr, STORE, {}), size);

    if (sim->reservable(paddr))
      // Checked reservation set subsumes paddr
      return !((load_reservation_address ^ paddr) & load_reservation_set_mask);

    // SC to non-reservable region: report the PMM-masked effective vaddr.
    auto access_info = generate_access_info(vaddr, STORE, {});
    throw trap_store_access_fault(access_info.effective_virt, access_info.transformed_vaddr, 0, 0);
  }

  template<typename T>
  bool store_conditional(reg_t addr, T val)
  {
    bool have_reservation = check_load_reservation(addr, sizeof(T));

    if (have_reservation)
      store(addr, val);

    yield_load_reservation();

    return have_reservation;
  }

  static const reg_t ICACHE_ENTRIES = 4096;

  inline size_t icache_index(reg_t addr)
  {
    return (addr / PC_ALIGN) % ICACHE_ENTRIES;
  }

  template<typename T>
  T ALWAYS_INLINE fetch_jump_table(reg_t addr) {
    T res = 0;
    for (size_t i = 0; i < sizeof(T) / sizeof(insn_parcel_t); i++)
      res |= (T)fetch_slow_path(addr + i * sizeof(insn_parcel_t)) << (i * sizeof(insn_parcel_t) * 8);

    // table accesses use data endianness, not instruction (little) endianness
    return target_big_endian ? to_be(res) : res;
  }

  inline icache_entry_t* refill_icache(reg_t addr, icache_entry_t* entry)
  {
    auto [insn, length] = fetch_insn(addr);

    insn_fetch_t fetch = {proc->decode_insn(insn), insn};
    entry->tag = addr;
    entry->next = &icache[icache_index(addr + length)];
    entry->data = fetch;

    auto [check_tracer, _, paddr] = access_tlb(tlb_insn, addr, TLB_FLAGS, TLB_CHECK_TRACER);
    if (unlikely(check_tracer)) {
      if (tracer.interested_in_range(paddr, paddr + 1, FETCH)) {
        entry->tag = -1;
        tracer.trace(paddr, paddr + length, FETCH);
      }
    }
    MMU_OBSERVE_FETCH(addr, insn, length);
    return entry;
  }

  inline icache_entry_t* access_icache(reg_t addr)
  {
    icache_entry_t* entry = &icache[icache_index(addr)];
    if (likely(entry->tag == addr)){
      MMU_OBSERVE_FETCH(addr, entry->data.insn, proc->insn_length(entry->data.insn.bits()));
      return entry;
    }
    return refill_icache(addr, entry);
  }

  inline insn_fetch_t load_insn(reg_t addr)
  {
    return refill_icache(addr, &icache[icache_index(addr)])->data;
  }

  std::tuple<bool, uintptr_t, reg_t> ALWAYS_INLINE access_tlb(const dtlb_entry_t* tlb, reg_t vaddr, reg_t allowed_flags = 0, reg_t required_flags = 0)
  {
    auto vpn = vaddr / PGSIZE, pgoff = vaddr % PGSIZE;
    auto& entry = tlb[vpn % TLB_ENTRIES];
    auto hit = likely((entry.tag & (~allowed_flags | required_flags)) == (vpn | required_flags));
    bool mmio = allowed_flags & TLB_MMIO & entry.tag;
    auto host_addr = mmio ? 0 : entry.data.host_addr + pgoff;
    auto paddr = entry.data.target_addr + pgoff;
    return std::make_tuple(hit, host_addr, paddr);
  }

  void flush_tlb();
  void flush_icache();
  void flush_icache_for_triggers() { if (check_triggers_fetch) flush_icache(); }

  void register_memtracer(memtracer_t*);

  int is_misaligned_enabled()
  {
    return proc && proc->extension_enabled(EXT_ZICCLSM);
  }

  bool is_target_big_endian()
  {
    return target_big_endian;
  }

#ifdef RISCV_ENABLE_SMMPT_TEST_HOOKS
  smmpt_status_t test_smmpt43_check(reg_t paddr, reg_t len, access_type type, reg_t mode) {
    return smmpt_check(paddr, len, type, mode);
  }
#endif

  template<typename T> inline T from_target(target_endian<T> n) const
  {
    return target_big_endian? n.from_be() : n.from_le();
  }

  template<typename T> inline target_endian<T> to_target(T n) const
  {
    return target_big_endian? target_endian<T>::to_be(n) : target_endian<T>::to_le(n);
  }

private:
  simif_t* sim;
  processor_t* proc;
  memtracer_list_t tracer;
  reg_t load_reservation_address;
  reg_t load_reservation_set_mask;
  reg_t blocksz;

  // implement an instruction cache for simulator performance
  icache_entry_t icache[ICACHE_ENTRIES];

  // implement a TLB for simulator performance
  static const reg_t TLB_ENTRIES = 256;
  // If a TLB tag has TLB_CHECK_TRIGGERS set, then the MMU must check for a
  // trigger match before completing an access.
  static const reg_t TLB_CHECK_TRIGGERS = reg_t(1) << 63;
  static const reg_t TLB_CHECK_TRACER = reg_t(1) << 62;
  static const reg_t TLB_MMIO = reg_t(1) << 61;
  static const reg_t TLB_FLAGS = TLB_CHECK_TRIGGERS | TLB_CHECK_TRACER | TLB_MMIO;
  dtlb_entry_t tlb_load[TLB_ENTRIES];
  dtlb_entry_t tlb_store[TLB_ENTRIES];
  dtlb_entry_t tlb_insn[TLB_ENTRIES];

  typedef bloom_filter_t<reg_t, simple_hash1, simple_hash2, TLB_ENTRIES * 16, 3> reverse_tags_t;
  reverse_tags_t tlb_store_reverse_tags;
  reverse_tags_t tlb_insn_reverse_tags;

  bool flush_tlb_ppn(reg_t ppn, dtlb_entry_t* tlb, reverse_tags_t& filter);
  void flush_itlb_ppn(reg_t ppn);
  void flush_stlb_ppn(reg_t ppn);

  // finish translation on a TLB miss and update the TLB
  tlb_entry_t refill_tlb(reg_t vaddr, reg_t paddr, char* host_addr, access_type type, reg_t mode);
  const char* fill_from_mmio(reg_t vaddr, reg_t paddr);

  // perform a stage2 translation for a given guest address
  std::tuple<reg_t, reg_t> s2xlate(mem_access_info_t access_info, reg_t gpa, access_type type, access_type trap_type, bool is_for_vs_pt_addr);

  // perform a page table walk for a given VA; set referenced/dirty bits
  reg_t walk(mem_access_info_t access_info);

  // handle uncommon cases: TLB misses, page faults, MMIO
  typedef uint16_t insn_parcel_t;

  insn_parcel_t fetch_slow_path(reg_t addr);
  insn_parcel_t perform_intrapage_fetch(reg_t vaddr, uintptr_t host_addr, reg_t paddr);

  void load_slow_path(reg_t original_addr, std::size_t len,
    std::uint8_t* bytes, xlate_flags_t xlate_flags);
  void load_slow_path_intrapage(reg_t len, uint8_t* bytes, mem_access_info_t access_info, bool actually_load);
  void perform_intrapage_load(reg_t vaddr, uintptr_t host_addr, reg_t paddr, reg_t len, uint8_t* bytes, xlate_flags_t xlate_flags);

  void store_slow_path(reg_t original_addr, std::size_t len, const std::uint8_t* bytes,
    xlate_flags_t xlate_flags, bool actually_store);
  void store_slow_path_intrapage(reg_t len, const uint8_t* bytes, mem_access_info_t access_info, bool actually_store);
  void perform_intrapage_store(reg_t vaddr, uintptr_t host_addr, reg_t paddr, reg_t len, const uint8_t* bytes, xlate_flags_t xlate_flags);

  bool mmio_fetch(reg_t paddr, size_t len, uint8_t* bytes);
  bool mmio_load(reg_t paddr, size_t len, uint8_t* bytes);
  bool mmio_store(reg_t paddr, size_t len, const uint8_t* bytes);
  bool mmio(reg_t paddr, size_t len, uint8_t* bytes, access_type type);

  void check_triggers(triggers::operation_t operation,
    reg_t addr, bool virt, std::size_t data_size, const std::uint8_t* bytes);
  void check_triggers(triggers::operation_t operation,
    reg_t addr, bool virt, std::size_t access_len);
  void check_triggers(triggers::operation_t operation, reg_t address,
    bool virt, std::size_t size, std::optional<reg_t> data);

  bool svukte_qualified(mem_access_info_t access_info);
  bool svukte_fault(reg_t addr, mem_access_info_t access_info);
  reg_t translate(mem_access_info_t access_info, reg_t len);

  reg_t pte_load(reg_t pte_paddr, reg_t addr, bool virt, access_type trap_type, size_t ptesize) {
    if (ptesize == 4)
      return pte_load<uint32_t>(pte_paddr, addr, virt, trap_type);
    else
      return pte_load<uint64_t>(pte_paddr, addr, virt, trap_type);
  }

  void pte_store(reg_t pte_paddr, reg_t new_pte, reg_t addr, bool virt, access_type trap_type, size_t ptesize) {
    if (ptesize == 4)
      return pte_store<uint32_t>(pte_paddr, new_pte, addr, virt, trap_type);
    else
      return pte_store<uint64_t>(pte_paddr, new_pte, addr, virt, trap_type);
  }

  template<typename T> inline reg_t pte_load(reg_t pte_paddr, reg_t addr, bool virt, access_type trap_type)
  {
    reg_t pte;
    if (!pmp_ok(pte_paddr, sizeof(T), LOAD, PRV_S, false) ||
        smmpt_check(pte_paddr, sizeof(T), LOAD, PRV_S) == smmpt_status_t::FAULT ||
        !load_table_entry<T>(pte_paddr, &pte))
      throw_access_exception(virt, addr, trap_type);
    return pte;
  }

  template<typename T> bool load_table_entry(reg_t paddr, reg_t* entry)
  {
    target_endian<T> target_entry;
    if (const void* host_addr = sim->addr_to_mem(paddr)) {
      memcpy(&target_entry, host_addr, sizeof(T));
    } else if (!mmio_load(paddr, sizeof(T), (uint8_t*)&target_entry)) {
      return false;
    }

    *entry = from_target(target_entry);
    return true;
  }

  template<typename T> inline void pte_store(reg_t pte_paddr, reg_t new_pte, reg_t addr, bool virt, access_type trap_type)
  {
    const size_t ptesize = sizeof(T);

    if (!pmp_ok(pte_paddr, ptesize, STORE, PRV_S, false) ||
        smmpt_check(pte_paddr, ptesize, STORE, PRV_S) == smmpt_status_t::FAULT)
      throw_access_exception(virt, addr, trap_type);

    void* host_pte_addr = sim->addr_to_mem(pte_paddr);
    target_endian<T> target_pte = to_target((T)new_pte);
    if (host_pte_addr) {
      memcpy(host_pte_addr, &target_pte, ptesize);
    } else if (!mmio_store(pte_paddr, ptesize, (uint8_t*)&target_pte)) {
      throw_access_exception(virt, addr, trap_type);
    }
  }

  std::tuple<insn_bits_t, size_t> ALWAYS_INLINE fetch_insn(reg_t addr)
  {
    bool intrapage = addr % PGSIZE + sizeof(insn_bits_t) <= PGSIZE;
    if (auto [tlb_hit, host_addr, paddr] = access_tlb(tlb_insn, addr); tlb_hit && intrapage) {
      insn_bits_t insn = from_le(*(insn_parcel_t*)host_addr);
      size_t length = proc->insn_length(insn);

      for (size_t pos = sizeof(insn_parcel_t); pos < length; pos += sizeof(insn_parcel_t)) {
        insn |= insn_bits_t(from_le(*(insn_parcel_t*)(host_addr + pos))) << (8 * pos);
        length = proc->insn_length(insn);
      }

      return std::make_tuple(insn, length);
    }

    insn_bits_t insn = fetch_slow_path(addr);
    size_t length = proc->insn_length(insn);

    for (size_t pos = sizeof(insn_parcel_t); pos < length; pos += sizeof(insn_parcel_t)) {
      insn |= insn_bits_t(fetch_slow_path(addr + pos)) << (8 * pos);
      length = proc->insn_length(insn);
    }

    if (check_triggers_fetch) {
      auto access_info = generate_access_info(addr, FETCH, {});
      check_triggers(triggers::OPERATION_EXECUTE, addr,
        access_info.effective_virt, length, insn);
    }

    return std::make_tuple(insn, length);
  }

  void reset_triggers()
  {
    matched_trigger.reset();
    proc->TM.clear_pending_hits();
  }

  void check_triggers_after()
  {
    if (matched_trigger) {
      proc->TM.set_pending_hits();
      throw matched_trigger.value();
    }
  }

  inline bool in_mprv() const
  {
    return proc != nullptr
           && !(proc->state.mnstatus && !get_field(proc->state.mnstatus->read(), MNSTATUS_NMIE))
           && (!proc->state.debug_mode || get_field(proc->state.dcsr->read(), DCSR_MPRVEN))
           && get_field(proc->state.mstatus->read(), MSTATUS_MPRV);
  }

  reg_t pmp_homogeneous(reg_t addr, reg_t len);
  std::optional<base_pmpaddr_csr_t*> pmp_lookup(reg_t addr, reg_t len, size_t start, size_t pmp_num);
  bool pmp_ok(reg_t addr, reg_t len, access_type type, reg_t mode, bool hlvx);
  bool spmp_ok(reg_t addr, reg_t len, access_type type, reg_t mode);
  reg_t active_mmpt(reg_t effective_priv) const;
  smmpt_status_t smmpt_check(reg_t addr, reg_t len, access_type type, reg_t mode, bool ss_access = false);

#ifdef RISCV_ENABLE_DUAL_ENDIAN
  bool target_big_endian;
#else
  static const bool target_big_endian = false;
#endif
  bool check_triggers_fetch;
  bool check_triggers_load;
  bool check_triggers_store;
  std::optional<triggers::matched_t> matched_trigger;

  friend class processor_t;
};

struct vm_info {
  int levels;
  int idxbits;
  int widenbits;
  int ptesize;
  reg_t ptbase;
};

inline vm_info decode_vm_info(int xlen, bool stage2, reg_t prv, reg_t satp)
{
  if (prv == PRV_M) {
    return {0, 0, 0, 0, 0};
  } else if (!stage2 && prv <= PRV_S && xlen == 32) {
    switch (get_field(satp, SATP32_MODE)) {
      case SATP_MODE_OFF: return {0, 0, 0, 0, 0};
      case SATP_MODE_SV32: return {2, 10, 0, 4, (satp & SATP32_PPN) << PGSHIFT};
      default: abort();
    }
  } else if (!stage2 && prv <= PRV_S && xlen == 64) {
    switch (get_field(satp, SATP64_MODE)) {
      case SATP_MODE_OFF: return {0, 0, 0, 0, 0};
      case SATP_MODE_SV39: return {3, 9, 0, 8, (satp & SATP64_PPN) << PGSHIFT};
      case SATP_MODE_SV48: return {4, 9, 0, 8, (satp & SATP64_PPN) << PGSHIFT};
      case SATP_MODE_SV57: return {5, 9, 0, 8, (satp & SATP64_PPN) << PGSHIFT};
      case SATP_MODE_SV64: return {6, 9, 0, 8, (satp & SATP64_PPN) << PGSHIFT};
      default: abort();
    }
  } else if (stage2 && xlen == 32) {
    switch (get_field(satp, HGATP32_MODE)) {
      case HGATP_MODE_OFF: return {0, 0, 0, 0, 0};
      case HGATP_MODE_SV32X4: return {2, 10, 2, 4, (satp & HGATP32_PPN) << PGSHIFT};
      default: abort();
    }
  } else if (stage2 && xlen == 64) {
    switch (get_field(satp, HGATP64_MODE)) {
      case HGATP_MODE_OFF: return {0, 0, 0, 0, 0};
      case HGATP_MODE_SV39X4: return {3, 9, 2, 8, (satp & HGATP64_PPN) << PGSHIFT};
      case HGATP_MODE_SV48X4: return {4, 9, 2, 8, (satp & HGATP64_PPN) << PGSHIFT};
      case HGATP_MODE_SV57X4: return {5, 9, 2, 8, (satp & HGATP64_PPN) << PGSHIFT};
      default: abort();
    }
  } else {
    abort();
  }
}

#endif
