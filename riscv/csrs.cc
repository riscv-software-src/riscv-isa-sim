// See LICENSE for license details.

#include "config.h"

// For std::any_of
#include <algorithm>

#include "csrs.h"
// For processor_t:
#include "processor.h"
#include "mmu.h"
// For get_field():
#include "decode_macros.h"
// For trap_virtual_instruction and trap_illegal_instruction:
#include "trap.h"
// For require():
#include "insn_macros.h"
// For CSR_DCSR_V:
#include "debug_defines.h"
// For ctz:
#include "arith.h"

// STATE macro used by require_privilege() macro:
#undef STATE
#define STATE (*state)

// implement class csr_t
csr_t::csr_t(processor_t* const proc, const reg_t addr):
  proc(proc),
  state(proc->get_state()),
  address(addr),
  csr_priv(get_field(addr, 0x300)),
  csr_read_only(get_field(addr, 0xC00) == 3) {
}

void csr_t::verify_permissions(insn_t insn, bool write) const {
  // Check permissions. Raise virtual-instruction exception if V=1,
  // privileges are insufficient, and the CSR belongs to supervisor or
  // hypervisor. Raise illegal-instruction exception otherwise.
  unsigned priv = state->prv == PRV_S && !state->v ? PRV_HS : state->prv;

  if ((csr_priv == PRV_S && !proc->extension_enabled('S')) ||
      (csr_priv == PRV_HS && !proc->extension_enabled('H')))
    throw trap_illegal_instruction(insn.bits());

  if (write && csr_read_only)
    throw trap_illegal_instruction(insn.bits());
  if (priv < csr_priv) {
    if (state->v && csr_priv <= PRV_HS)
      throw trap_virtual_instruction(insn.bits());
    throw trap_illegal_instruction(insn.bits());
  }
}

csr_t::~csr_t() {
}

void csr_t::write(const reg_t val) noexcept {
  const bool success = unlogged_write(val);
  if (success) {
    log_write();
  }
}

void csr_t::log_write() const noexcept {
  log_special_write(address, written_value());
}

void csr_t::log_special_write(const reg_t UNUSED address, const reg_t UNUSED val) const noexcept {
  if (proc->get_log_commits_enabled())
    proc->get_state()->log_reg_write[((address) << 4) | 4] = {val, 0};
}

reg_t csr_t::written_value() const noexcept {
  return read();
}

// implement class basic_csr_t
basic_csr_t::basic_csr_t(processor_t* const proc, const reg_t addr, const reg_t init):
  csr_t(proc, addr),
  val(init) {
}

bool basic_csr_t::unlogged_write(const reg_t val) noexcept {
  this->val = val;
  return true;
}

// implement class base_pmpaddr_csr_t
base_pmpaddr_csr_t::base_pmpaddr_csr_t(processor_t* const proc, const reg_t addr, const size_t idx):
  csr_t(proc, addr),
  val(0),
  cfg(0),
  pmpidx(idx) {
}

bool base_pmpaddr_csr_t::next_locked_and_tor() const noexcept {
  if (pmpidx+1 >= state->max_pmp) return false;  // this is the last entry
  const bool lock_bypass = state->mseccfg->get_rlb();
  const bool next_locked = !lock_bypass && (state->pmpaddr[pmpidx+1]->cfg & PMP_L);
  const bool next_tor = (state->pmpaddr[pmpidx+1]->cfg & PMP_A) == PMP_TOR;
  return next_locked && next_tor;
}

reg_t base_pmpaddr_csr_t::tor_paddr() const noexcept {
  return (val & proc->pmp_tor_mask()) << PMP_SHIFT;
}

reg_t base_pmpaddr_csr_t::tor_base_paddr() const noexcept {
  if (pmpidx == 0) return 0;  // entry 0 always uses 0 as base
  return state->pmpaddr[pmpidx-1]->tor_paddr();
}

reg_t base_pmpaddr_csr_t::napot_mask() const noexcept {
  bool is_na4 = (cfg & PMP_A) == PMP_NA4;
  reg_t mask = (val << 1) | (!is_na4) | ~proc->pmp_tor_mask();
  return ~(mask & ~(mask + 1)) << PMP_SHIFT;
}

bool base_pmpaddr_csr_t::match4(reg_t addr) const noexcept {
  if (proc->extension_enabled_const(EXT_SSPMPEN) && (pmpidx >= proc->n_pmp)) {
    if (!((state->spmpen->read() >> (pmpidx - proc->n_pmp)) & 1))
      return false;
  }

  if ((cfg & PMP_A) == 0) return false;
  bool is_tor = (cfg & PMP_A) == PMP_TOR;
  if (is_tor) return tor_base_paddr() <= addr && addr < tor_paddr();
  // NAPOT or NA4:
  return ((addr ^ tor_paddr()) & napot_mask()) == 0;
}

bool base_pmpaddr_csr_t::subset_match(reg_t addr, reg_t len) const noexcept {
  if (proc->extension_enabled_const(EXT_SSPMPEN) && (pmpidx >= proc->n_pmp)) {
    if (!((state->spmpen->read() >> (pmpidx - proc->n_pmp)) & 1))
      return false;
  }

  if ((addr | len) & (len - 1))
    abort();
  reg_t base = tor_base_paddr();
  reg_t tor = tor_paddr();

  if ((cfg & PMP_A) == 0) return false;

  bool is_tor = (cfg & PMP_A) == PMP_TOR;
  bool begins_after_lower = addr >= base;
  bool begins_after_upper = addr >= tor;
  bool ends_before_lower = (addr & -len) < (base & -len);
  bool ends_before_upper = (addr & -len) < (tor & -len);
  bool tor_homogeneous = ends_before_lower || begins_after_upper ||
    (begins_after_lower && ends_before_upper);

  bool mask_homogeneous = ~(napot_mask() << 1) & len;
  bool napot_homogeneous = mask_homogeneous || ((addr ^ tor) / len) != 0;

  return !(is_tor ? tor_homogeneous : napot_homogeneous);
}

pmpaddr_csr_t::pmpaddr_csr_t(processor_t* const proc, const reg_t addr, const size_t idx):
  base_pmpaddr_csr_t(proc, addr, idx) {
}

void pmpaddr_csr_t::verify_permissions(insn_t insn, bool write) const {
  csr_t::verify_permissions(insn, write);
  // If n_pmp is zero, that means pmp is not implemented hence raise
  // trap if it tries to access the csr. I would prefer to implement
  // this by not instantiating any base_pmpaddr_csr_t for these regs, but
  // n_pmp can change after reset() is run.
  if (proc->n_pmp == 0)
    throw trap_illegal_instruction(insn.bits());
}

reg_t pmpaddr_csr_t::read() const noexcept {
  if (pmpidx >= proc->n_pmp)
    return 0;

  if ((cfg & PMP_A) >= PMP_NAPOT)
    return val | (~proc->pmp_tor_mask() >> 1);
  return val & proc->pmp_tor_mask();
}

bool pmpaddr_csr_t::unlogged_write(const reg_t val) noexcept {
  // If no PMPs are configured, disallow access to all. Otherwise,
  // allow access to all, but unimplemented ones are hardwired to
  // zero. Note that n_pmp can change after reset(); otherwise I would
  // implement this in state_t::reset() by instantiating the correct
  // number of base_pmpaddr_csr_t.
  if (proc->n_pmp == 0)
    return false;

  if (pmpidx >= proc->n_pmp)
    return true;

  const bool lock_bypass = state->mseccfg->get_rlb();
  const bool locked = !lock_bypass && (cfg & PMP_L);

  if (pmpidx >= proc->n_pmp || locked || next_locked_and_tor())
    return false;

  this->val = val & ((reg_t(1) << (proc->paddr_bits() - PMP_SHIFT)) - 1);
  proc->get_mmu()->flush_tlb();
  return true;
}

bool pmpaddr_csr_t::access_ok(access_type type, reg_t mode, bool hlvx) const noexcept {
  const bool cfgx = cfg & PMP_X;
  const bool cfgw = cfg & PMP_W;
  const bool cfgr = cfg & PMP_R;
  const bool cfgl = cfg & PMP_L;

  const bool prvm = mode == PRV_M;

  const bool typer = type == LOAD;
  const bool typex = type == FETCH;
  const bool typew = type == STORE;
  const bool normal_rwx = (typer && cfgr && (!hlvx || cfgx)) || (typew && cfgw) || (typex && cfgx);
  const bool mseccfg_mml = state->mseccfg->get_mml();

  if (mseccfg_mml) {
    if (cfgx && cfgw && cfgr && cfgl) {
      // Locked Shared data region: Read only on both M and S/U mode.
      return typer && !hlvx;
    } else {
      const bool mml_shared_region = !cfgr && cfgw;
      const bool mml_chk_normal = (prvm == cfgl) && normal_rwx;
      const bool mml_chk_shared =
              (!cfgl && cfgx && ((typer && !hlvx) || typew)) ||
              (!cfgl && !cfgx && ((typer && !hlvx) || (typew && prvm))) ||
              (cfgl && typex) ||
              (cfgl && typer && cfgx && prvm);
      return mml_shared_region ? mml_chk_shared : mml_chk_normal;
    }
  } else {
    const bool m_bypass = (prvm && !cfgl);
    return m_bypass || normal_rwx;
  }
}

// implement class pmpcfg_csr_t
pmpcfg_csr_t::pmpcfg_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

void pmpcfg_csr_t::verify_permissions(insn_t insn, bool write) const {
  csr_t::verify_permissions(insn, write);
  // If n_pmp is zero, that means pmp is not implemented hence raise
  // trap if it tries to access the csr. I would prefer to implement
  // this by not instantiating any pmpcfg_csr_t for these regs, but
  // n_pmp can change after reset() is run.
  if (proc->n_pmp == 0)
    throw trap_illegal_instruction(insn.bits());
}

reg_t pmpcfg_csr_t::read() const noexcept {
  reg_t cfg_res = 0;
  for (size_t i0 = (address - CSR_PMPCFG0) * 4, i = i0; i < i0 + proc->get_xlen() / 8 && i < state->max_pmp; i++)
    cfg_res |= reg_t(state->pmpaddr[i]->cfg) << (8 * (i - i0));
  return cfg_res;
}

bool pmpcfg_csr_t::unlogged_write(const reg_t val) noexcept {
  if (proc->n_pmp == 0)
    return false;

  bool write_success = false;
  const bool rlb = state->mseccfg->get_rlb();
  const bool mml = state->mseccfg->get_mml();
  for (size_t i0 = (address - CSR_PMPCFG0) * 4, i = i0; i < i0 + proc->get_xlen() / 8; i++) {
    if (i < proc->n_pmp) {
      const bool locked = (state->pmpaddr[i]->cfg & PMP_L);
      if (rlb || !locked) {
        uint8_t all_cfg_fields = (PMP_R | PMP_W | PMP_X | PMP_A |
            (proc->extension_enabled(EXT_SMPMPMT) ? PMP_MT : 0) |
            PMP_L);
        uint8_t cfg = (val >> (8 * (i - i0))) & all_cfg_fields;
        // Drop R=0 W=1 when MML = 0
        // Remove the restriction when MML = 1
        if (!mml) {
          cfg &= ~PMP_W | ((cfg & PMP_R) ? PMP_W : 0);
        }
        // Disallow A=NA4 when granularity > 4
        if (proc->lg_pmp_granularity != PMP_SHIFT && (cfg & PMP_A) == PMP_NA4)
          cfg |= PMP_NAPOT;
        // MT value 0x3 is reserved
        if (get_field(cfg, PMP_MT) == 0x3)
          cfg = set_field(cfg, PMP_MT, 0);
        /*
         * Adding a rule with executable privileges that either is M-mode-only or a locked Shared-Region
         * is not possible and such pmpcfg writes are ignored, leaving pmpcfg unchanged.
         * This restriction can be temporarily lifted e.g. during the boot process, by setting mseccfg.RLB.
         */
        const bool cfgx = cfg & PMP_X;
        const bool cfgw = cfg & PMP_W;
        const bool cfgr = cfg & PMP_R;
        if (rlb || !(mml && ((cfg & PMP_L)      // M-mode-only or a locked Shared-Region
                && !(cfgx && cfgw && cfgr)      // RWX = 111 is allowed
                && (cfgx || (cfgw && !cfgr))    // X=1 or RW=01 is not allowed
        ))) {
          state->pmpaddr[i]->cfg = cfg;
        }
      }
      write_success = true;
    }
  }
  proc->get_mmu()->flush_tlb();
  return write_success;
}

mpmpdeleg_csr_t::mpmpdeleg_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  masked_csr_t(proc, addr, mask, init) {
}

bool mpmpdeleg_csr_t::unlogged_write(const reg_t val) noexcept {
  int max_locked_pmp_index = -1;
  for(reg_t i = 0; i < proc->n_pmp; ++i) {
    if (state->pmpaddr[i]->is_locked())
      max_locked_pmp_index = i;
  }

  reg_t new_val = val & MPMPDELEG_PMPNUM;
  if (new_val > state->max_pmp)
    new_val = state->max_pmp;

  bool write_success = false;
  if (max_locked_pmp_index < (int)new_val) {
    for (size_t i = 0; i < proc->n_pmp; ++i)
      state->csrmap.erase(CSR_PMPADDR0 + i);

    proc->n_pmp = new_val;
    for (size_t i = 0; i < proc->n_pmp; ++i) {
      state->add_csr(CSR_PMPADDR0 + i, state->pmpaddr[i] = std::make_shared<pmpaddr_csr_t>(proc, CSR_PMPADDR0 + i, i));
    }
    proc->set_spmp_addr_entry();
    write_success = masked_csr_t::unlogged_write(new_val);
  }

  return write_success;
}

spmpaddr_csr_t::spmpaddr_csr_t(processor_t* const proc, const reg_t addr):
  base_pmpaddr_csr_t(proc, addr, addr) {
}

reg_t spmpaddr_csr_t::read() const noexcept {
  if ((cfg & PMP_A) >= PMP_NAPOT)
    return val | (~proc->pmp_tor_mask() >> 1);
  return val & proc->pmp_tor_mask();
}

bool spmpaddr_csr_t::unlogged_write(const reg_t val) noexcept {
  if ((state->prv != PRV_M && (cfg & PMP_L)) || next_locked_and_tor())
    return false;

  this->val = val & ((reg_t(1) << (proc->paddr_bits() - PMP_SHIFT)) - 1);
  proc->get_mmu()->flush_tlb();
  return true;
}

bool spmpaddr_csr_t::access_ok(access_type type, reg_t mode, bool) const noexcept {
  const bool cfgx = cfg & PMP_X;
  const bool cfgw = cfg & PMP_W;
  const bool cfgr = cfg & PMP_R;
  const bool cfgu = cfg & SPMP_U;
  const bool cfgs = cfg & SPMP_SHARED;

  const bool prvs = mode == PRV_S;
  const bool prvu = mode == PRV_U;

  const bool typer = type == LOAD;
  const bool typex = type == FETCH;
  const bool typew = type == STORE;

  const bool sum = STATE.sstatus->read() & SSTATUS_SUM;

  const bool reserved = !cfgr && cfgw;
  const bool deny = !cfgs && ((cfgu && prvs && !sum) || (!cfgu && prvu));

  bool enforce_no_x(false), share_read_only(false), share_exec_only(false);
  if (cfgu) {
    if (!cfgs) {
      if (prvs && sum) enforce_no_x = true;
    } else if (cfgr && cfgw) {
      if (cfgx) share_exec_only = true;
      else share_read_only = true;
    }
  }

  const bool normal_rwx = (typer && cfgr && !share_exec_only) ||
                          (typew && cfgw && !share_read_only && !share_exec_only) ||
                          (typex && cfgx && !share_read_only && !enforce_no_x);

  return !reserved && !deny && normal_rwx;
}

spmpcfg_csr_t::spmpcfg_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  masked_csr_t(proc, addr, mask, init) {
}

reg_t spmpcfg_csr_t::read() const noexcept {
  const size_t idx = proc->n_pmp + address;
  if (idx >= state->max_pmp) return 0;
  else return masked_csr_t::read();
}

bool spmpcfg_csr_t::unlogged_write(const reg_t val) noexcept {
  const size_t idx = proc->n_pmp + address;
  if (idx >= state->max_pmp) return false;

  const bool locked = (state->pmpaddr[idx]->cfg & PMP_L);

  bool write_success = false;
  if (!locked) {
    state->pmpaddr[idx]->cfg = val;
    write_success = masked_csr_t::unlogged_write(val);
  }
  proc->get_mmu()->flush_tlb();

  return write_success;
}

spmpen_csr_t::spmpen_csr_t(processor_t* const proc, const reg_t addr, const reg_t init):
  basic_csr_t(proc, addr, init) {
}

bool spmpen_csr_t::unlogged_write(const reg_t val) noexcept {
  // Bit k of spmpen enables pmpaddr[n_pmp + k]: that is the numbering
  // base_pmpaddr_csr_t::match4() and subset_match() read, and the lock that
  // gates bit k is that same entry's.
  reg_t write_val = 0;
  for (reg_t k = 0; proc->n_pmp + k < state->max_pmp; ++k) {
    if (!state->pmpaddr[proc->n_pmp + k]->is_locked() && ((val >> k) & 1))
      write_val |= reg_t(1) << k;
  }

  return basic_csr_t::unlogged_write(write_val);
}

// implement class mseccfg_csr_t
mseccfg_csr_t::mseccfg_csr_t(processor_t* const proc, const reg_t addr):
    basic_csr_t(proc, addr, 0) {
}

void mseccfg_csr_t::verify_permissions(insn_t insn, bool write) const {
  basic_csr_t::verify_permissions(insn, write);
  if (!proc->extension_enabled(EXT_SMEPMP) &&
      !proc->extension_enabled(EXT_SMMPM) &&
      !proc->extension_enabled(EXT_ZICFILP) &&
      !proc->extension_enabled(EXT_ZKR))
    throw trap_illegal_instruction(insn.bits());
}

bool mseccfg_csr_t::get_mml() const noexcept {
  return (read() & MSECCFG_MML);
}

bool mseccfg_csr_t::get_mmwp() const noexcept {
  return (read() & MSECCFG_MMWP);
}

bool mseccfg_csr_t::get_rlb() const noexcept {
  return (read() & MSECCFG_RLB);
}

bool mseccfg_csr_t::get_useed() const noexcept {
  return (read() & MSECCFG_USEED);
}

bool mseccfg_csr_t::get_sseed() const noexcept {
  return (read() & MSECCFG_SSEED);
}

bool mseccfg_csr_t::unlogged_write(const reg_t val) noexcept {
  reg_t new_val = read();

  if (proc->n_pmp != 0 && proc->extension_enabled(EXT_SMEPMP)) {
    // pmpcfg.L is 1 in any rule or entry (including disabled entries)
    const bool pmplock_recorded = std::any_of(state->pmpaddr, state->pmpaddr + proc->n_pmp,
        [](const base_pmpaddr_csr_t_p & c) { return c->is_locked(); } );

    // When RLB is 0 and pmplock_recorded, RLB is locked to 0.
    // Otherwise set the RLB bit according val
    if (!(pmplock_recorded && (read() & MSECCFG_RLB) == 0)) {
      new_val &= ~MSECCFG_RLB;
      new_val |= (val & MSECCFG_RLB);
    }

    new_val |= (val & MSECCFG_MMWP);  //MMWP is sticky
    new_val |= (val & MSECCFG_MML);   //MML is sticky

    proc->get_mmu()->flush_tlb();
  }

  if (proc->extension_enabled(EXT_ZKR)) {
    reg_t mask =
      (proc->extension_enabled('U') ? MSECCFG_USEED : 0) |
      (proc->extension_enabled('S') ? MSECCFG_SSEED : 0);
    new_val = (new_val & ~mask) | (val & mask);
  }

  if (proc->extension_enabled(EXT_ZICFILP)) {
    new_val &= ~MSECCFG_MLPE;
    new_val |= (val & MSECCFG_MLPE);
  }

  if (proc->extension_enabled(EXT_SMMPM)) {
    const reg_t pmm_reserved = 1; // Reserved value of mseccfg.PMM
    reg_t pmm = get_field(val, MSECCFG_PMM);
    new_val = set_field(new_val, MSECCFG_PMM, pmm != pmm_reserved ? pmm : 0);
    if (get_field(new_val, MSECCFG_PMM) != get_field(read(), MSECCFG_PMM))
      proc->get_mmu()->flush_tlb();
  }

  return basic_csr_t::unlogged_write(new_val);
}

// implement class virtualized_csr_t
virtualized_csr_t::virtualized_csr_t(processor_t* const proc, csr_t_p orig, csr_t_p virt):
  csr_t(proc, orig->address),
  orig_csr(orig),
  virt_csr(std::move(virt)) {
}

reg_t virtualized_csr_t::read() const noexcept {
  return readvirt(state->v);
}

reg_t virtualized_csr_t::readvirt(bool virt) const noexcept {
  return virt ? virt_csr->read() : orig_csr->read();
}

bool virtualized_csr_t::unlogged_write(const reg_t val) noexcept {
  if (state->v)
    virt_csr->write(val);
  else
    orig_csr->write(val);
  return false; // virt_csr or orig_csr has already logged
}

// implement class epc_csr_t
epc_csr_t::epc_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr),
  val(0) {
}

reg_t epc_csr_t::read() const noexcept {
  return val & proc->pc_alignment_mask();
}

bool epc_csr_t::unlogged_write(const reg_t val) noexcept {
  this->val = val & ~(reg_t)1;
  return true;
}

// implement class tvec_csr_t
tvec_csr_t::tvec_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr),
  val(0) {
}

reg_t tvec_csr_t::read() const noexcept {
  return val;
}

bool tvec_csr_t::unlogged_write(const reg_t val) noexcept {
  this->val = val & ~(reg_t)2;
  return true;
}

// implement class cause_csr_t
cause_csr_t::cause_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0) {
}

reg_t cause_csr_t::read() const noexcept {
  reg_t val = basic_csr_t::read();
  // When reading, the interrupt bit needs to adjust to xlen. Spike does
  // not generally support dynamic xlen, but this code was (partly)
  // there since at least 2015 (ea58df8 and c4350ef).
  if (proc->get_isa().get_max_xlen() > proc->get_xlen()) // Move interrupt bit to top of xlen
    return val | ((val >> (proc->get_isa().get_max_xlen()-1)) << (proc->get_xlen()-1));
  return val;
}

// implement class base_status_csr_t
base_status_csr_t::base_status_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr),
  has_page(proc->extension_enabled_const('S') && proc->has_mmu()),
  sstatus_write_mask(compute_sstatus_write_mask()),
  sstatus_read_mask(sstatus_write_mask | SSTATUS_UBE | SSTATUS_UXL
                    | (proc->get_const_xlen() == 32 ? SSTATUS32_SD : SSTATUS64_SD)) {
}

reg_t base_status_csr_t::compute_sstatus_write_mask() const noexcept {
  // If a configuration has FS bits, they will always be accessible no
  // matter the state of misa.
  const bool has_fs = (proc->extension_enabled('S') || proc->extension_enabled('F')) && !proc->extension_enabled(EXT_ZFINX);
  // Implementations w/o V may still have mstatus.vs,
  const bool has_vs = proc->any_vector_extensions();
  return 0
    | (proc->extension_enabled('S') ? (SSTATUS_SIE | SSTATUS_SPIE | SSTATUS_SPP) : 0)
    | (has_page || proc->extension_enabled_const(EXT_SSPMP)? (SSTATUS_SUM | SSTATUS_MXR) : 0)
    | (has_fs ? SSTATUS_FS : 0)
    | (proc->any_custom_extensions() ? SSTATUS_XS : 0)
    | (has_vs ? SSTATUS_VS : 0)
    | (proc->extension_enabled(EXT_ZVTBASE) ? SSTATUS_MS : 0)
    | (proc->extension_enabled('S') && proc->extension_enabled(EXT_ZICFILP) ? SSTATUS_SPELP : 0)
    | (proc->extension_enabled(EXT_SSDBLTRP) ? SSTATUS_SDT : 0)
    ;
}

reg_t base_status_csr_t::adjust_sd(const reg_t val) const noexcept {
  // This uses get_const_xlen() instead of get_xlen()
  // because the SD bit moves when XLEN changes, which means we would
  // need to call adjust_sd() on every read, instead of on every
  // write.
  const reg_t sd_bit = proc->get_const_xlen() == 64 ? SSTATUS64_SD : SSTATUS32_SD;
  if (((val & SSTATUS_FS) == SSTATUS_FS) ||
      ((val & SSTATUS_VS) == SSTATUS_VS) ||
      ((val & SSTATUS_MS) == SSTATUS_MS) ||
      ((val & SSTATUS_XS) == SSTATUS_XS)) {
    return val | sd_bit;
  }
  return val & ~sd_bit;
}

void base_status_csr_t::maybe_flush_tlb(const reg_t newval) noexcept {
  if ((newval ^ read()) &
      (MSTATUS_MPP | MSTATUS_MPRV
       | (has_page ? (MSTATUS_MXR | MSTATUS_SUM) : 0)
      ))
    proc->get_mmu()->flush_tlb();
  else if ((newval ^ read()) & (MSTATUS_MIE | MSTATUS_SIE))
    proc->get_mmu()->flush_icache_for_triggers();
}

namespace {
  int xlen_to_uxl(int xlen) {
    if (xlen == 32)
      return 1;
    if (xlen == 64)
      return 2;
    abort();
  }
}

// implement class vsstatus_csr_t
vsstatus_csr_t::vsstatus_csr_t(processor_t* const proc, const reg_t addr):
  base_status_csr_t(proc, addr),
  val(proc->get_state()->mstatus->read() & sstatus_read_mask) {
}

bool vsstatus_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t hDTE = (state->henvcfg->read() & HENVCFG_DTE);
  const reg_t adj_write_mask = sstatus_write_mask & ~(hDTE ? 0 : SSTATUS_SDT);
  reg_t newval = (this->val & ~adj_write_mask) | (val & adj_write_mask);

  newval = hDTE && (newval & SSTATUS_SDT) ? (newval & ~SSTATUS_SIE) : newval;

  if (state->v) maybe_flush_tlb(newval);
  this->val = adjust_sd(newval);
  return true;
}

reg_t vsstatus_csr_t::read() const noexcept {
  const reg_t hDTE = state->henvcfg->read() & HENVCFG_DTE;
  const reg_t adj_read_mask = sstatus_read_mask & ~(hDTE ? 0 : SSTATUS_SDT);
  return this->val & adj_read_mask;
}

// implement class sstatus_proxy_csr_t
sstatus_proxy_csr_t::sstatus_proxy_csr_t(processor_t* const proc, const reg_t addr, mstatus_csr_t_p mstatus):
  base_status_csr_t(proc, addr),
  mstatus(std::move(mstatus)) {
}

bool sstatus_proxy_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t mDTE = (state->menvcfg->read() & MENVCFG_DTE);
  const reg_t adj_write_mask = sstatus_write_mask & ~(mDTE ? 0 : SSTATUS_SDT);
  reg_t new_mstatus = (mstatus->read() & ~adj_write_mask) | (val & adj_write_mask);

  new_mstatus = mDTE && (new_mstatus & SSTATUS_SDT) ? (new_mstatus & ~SSTATUS_SIE) : new_mstatus;

  // On RV32 this will only log the low 32 bits, so make sure we're
  // not modifying anything in the upper 32 bits.
  assert((adj_write_mask & 0xffffffffU) == adj_write_mask);

  mstatus->write(new_mstatus);
  return false; // avoid double logging: already logged by mstatus->write()
}

reg_t sstatus_proxy_csr_t::read() const noexcept {
  const reg_t mDTE = state->menvcfg->read() & MENVCFG_DTE;
  const reg_t adj_read_mask = sstatus_read_mask & ~(mDTE ? 0 : SSTATUS_SDT);
  return mstatus->read() & adj_read_mask;
}

// implement class mstatus_csr_t
mstatus_csr_t::mstatus_csr_t(processor_t* const proc, const reg_t addr):
  base_status_csr_t(proc, addr),
  val(compute_mstatus_initial_value()) {
}

reg_t mstatus_csr_t::read() const noexcept {
  return val & ~reg_t(state->menvcfg->read() & MENVCFG_DTE ? 0 : MSTATUS_SDT);
}

bool mstatus_csr_t::unlogged_write(const reg_t val) noexcept {
  const bool has_mpv = proc->extension_enabled('H');
  const bool has_gva = has_mpv;
  const reg_t adj_write_mask = sstatus_write_mask & ~reg_t(state->menvcfg->read() & MENVCFG_DTE ? 0 : SSTATUS_SDT);

  const reg_t mask = adj_write_mask
                   | MSTATUS_MIE | MSTATUS_MPIE
                   | (proc->extension_enabled('U') ? MSTATUS_MPRV : 0)
                   | MSTATUS_MPP
                   | (proc->extension_enabled('U') ? MSTATUS_TW : 0)
                   | (proc->extension_enabled('S') ? MSTATUS_TSR : 0)
                   | (has_page ? MSTATUS_TVM : 0)
                   | (has_gva ? MSTATUS_GVA : 0)
                   | (has_mpv ? MSTATUS_MPV : 0)
                   | (proc->extension_enabled(EXT_SMDBLTRP) ? MSTATUS_MDT : 0)
                   | (proc->extension_enabled(EXT_ZICFILP) ? (MSTATUS_MPELP | (proc->extension_enabled('S') ? MSTATUS_SPELP : 0)) : 0)
                   ;

  const reg_t requested_mpp = proc->legalize_privilege(get_field(val, MSTATUS_MPP));
  const reg_t adjusted_val = set_field(val, MSTATUS_MPP, requested_mpp);
  reg_t new_mstatus = (this->val & ~mask) | (adjusted_val & mask);
  new_mstatus = (new_mstatus & MSTATUS_MDT) ? (new_mstatus & ~MSTATUS_MIE) : new_mstatus;
  new_mstatus = (new_mstatus & MSTATUS_SDT) ? (new_mstatus & ~MSTATUS_SIE) : new_mstatus;
  maybe_flush_tlb(new_mstatus);
  this->val = adjust_sd(new_mstatus);
  return true;
}

reg_t mstatus_csr_t::compute_mstatus_initial_value() const noexcept {
  const reg_t big_endian_bits = (proc->extension_enabled_const('U') ? MSTATUS_UBE : 0)
                              | (proc->extension_enabled_const('S') ? MSTATUS_SBE : 0)
                              | MSTATUS_MBE;
  return 0
         | set_field((reg_t)0, MSTATUS_MPP, proc->extension_enabled_const('U') ? PRV_U : PRV_M)
         | (proc->extension_enabled_const('U') && (proc->get_const_xlen() != 32) ? set_field((reg_t)0, MSTATUS_UXL, xlen_to_uxl(proc->get_const_xlen())) : 0)
         | (proc->extension_enabled_const('S') && (proc->get_const_xlen() != 32) ? set_field((reg_t)0, MSTATUS_SXL, xlen_to_uxl(proc->get_const_xlen())) : 0)
         | (proc->get_mmu()->is_target_big_endian() ? big_endian_bits : 0)
         | (proc->extension_enabled(EXT_SMDBLTRP) ? MSTATUS_MDT : 0)
         | 0;  // initial value for mstatus
}

// implement class mnstatus_csr_t
mnstatus_csr_t::mnstatus_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0) {
}

bool mnstatus_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t mask = MNSTATUS_NMIE
                   | (proc->extension_enabled('H') ? MNSTATUS_MNPV : 0)
                   | (proc->extension_enabled(EXT_ZICFILP) ? MNSTATUS_MNPELP : 0)
                   | MNSTATUS_MNPP;

  const reg_t requested_mnpp = proc->legalize_privilege(get_field(val, MNSTATUS_MNPP));
  const reg_t adjusted_val = set_field(val, MNSTATUS_MNPP, requested_mnpp);
  // NMIE can be set but not cleared
  const reg_t new_mnstatus = (read() & MNSTATUS_NMIE) | (adjusted_val & mask);

  return basic_csr_t::unlogged_write(new_mnstatus);
}

void mnstatus_csr_t::clear_nmie() noexcept {
  basic_csr_t::unlogged_write(read() & ~MNSTATUS_NMIE);
  log_write();
}

// implement class rv32_low_csr_t
rv32_low_csr_t::rv32_low_csr_t(processor_t* const proc, const reg_t addr, csr_t_p orig):
  csr_t(proc, addr),
  orig(std::move(orig)) {
}

reg_t rv32_low_csr_t::read() const noexcept {
  return orig->read() & 0xffffffffU;
}

void rv32_low_csr_t::verify_permissions(insn_t insn, bool write) const {
  orig->verify_permissions(insn, write);
}

bool rv32_low_csr_t::unlogged_write(const reg_t val) noexcept {
  return orig->unlogged_write((orig->written_value() >> 32 << 32) | (val & 0xffffffffU));
}

reg_t rv32_low_csr_t::written_value() const noexcept {
  return orig->written_value() & 0xffffffffU;
}

// implement class rv32_high_csr_t
rv32_high_csr_t::rv32_high_csr_t(processor_t* const proc, const reg_t addr, csr_t_p orig):
  csr_t(proc, addr),
  orig(std::move(orig)) {
}

reg_t rv32_high_csr_t::read() const noexcept {
  return (orig->read() >> 32) & 0xffffffffU;
}

void rv32_high_csr_t::verify_permissions(insn_t insn, bool write) const {
  orig->verify_permissions(insn, write);
}

bool rv32_high_csr_t::unlogged_write(const reg_t val) noexcept {
  return orig->unlogged_write((orig->written_value() << 32 >> 32) | ((val & 0xffffffffU) << 32));
}

reg_t rv32_high_csr_t::written_value() const noexcept {
  return (orig->written_value() >> 32) & 0xffffffffU;
}

aia_rv32_high_csr_t::aia_rv32_high_csr_t(processor_t* const proc, const reg_t addr, csr_t_p orig):
  rv32_high_csr_t(proc, addr, orig) {
}

void aia_rv32_high_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_AIA))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_AIA))
      throw trap_virtual_instruction(insn.bits());
  }

  rv32_high_csr_t::verify_permissions(insn, write);
}

// implement class hedelegh_csr_t
hedelegh_csr_t::hedelegh_csr_t(processor_t* const proc, const reg_t addr, csr_t_p orig):
  rv32_high_csr_t(proc, addr, orig) {
}

void hedelegh_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_PRIV113))
      throw trap_illegal_instruction(insn.bits());
  }

  rv32_high_csr_t::verify_permissions(insn, write);
}

// implement class sstatus_csr_t
sstatus_csr_t::sstatus_csr_t(processor_t* const proc, sstatus_proxy_csr_t_p orig, vsstatus_csr_t_p virt):
  virtualized_csr_t(proc, orig, virt),
  orig_sstatus(orig),
  virt_sstatus(virt) {
}

void sstatus_csr_t::dirty(const reg_t dirties) {
  // As an optimization, return early if already dirty.
  if ((orig_sstatus->read() & dirties) == dirties) {
    if (likely(!state->v || (virt_sstatus->read() & dirties) == dirties))
      return;
  }

  // Catch problems like #823 where P-extension instructions were not
  // checking for mstatus.VS!=Off:
  if (!enabled(dirties)) abort();

  orig_sstatus->write(orig_sstatus->read() | dirties);
  if (state->v) {
    virt_sstatus->write(virt_sstatus->read() | dirties);
  }
}

bool sstatus_csr_t::enabled(const reg_t which) {
  if ((orig_sstatus->read() & which) != 0) {
    if (!state->v || (virt_sstatus->read() & which) != 0)
      return true;
  }
  return false;
}

// implement class misa_csr_t
misa_csr_t::misa_csr_t(processor_t* const proc, const reg_t addr, const reg_t max_isa):
  basic_csr_t(proc, addr, max_isa),
  write_mask(max_isa & (0  // allow MABFDQCHV bits in MISA to be modified
                        | (1L << ('M' - 'A'))
                        | (1L << ('A' - 'A'))
                        | (1L << ('B' - 'A'))
                        | (1L << ('F' - 'A'))
                        | (1L << ('D' - 'A'))
                        | (1L << ('Q' - 'A'))
                        | (1L << ('C' - 'A'))
                        | (1L << ('H' - 'A'))
                        | (1L << ('V' - 'A'))
                        )
             ) {
}

reg_t misa_csr_t::dependency(const reg_t val, const char feature, const char depends_on) const noexcept {
  return (val & (1L << (depends_on - 'A'))) ? val : (val & ~(1L << (feature - 'A')));
}

bool misa_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t old_misa = read();

  // the write is ignored if increasing IALIGN would misalign the PC
  if (!(val & (1L << ('C' - 'A'))) && (old_misa & (1L << ('C' - 'A'))) && (state->pc & 2))
    return false;

  reg_t adjusted_val = val;
  adjusted_val = dependency(adjusted_val, 'D', 'F');
  adjusted_val = dependency(adjusted_val, 'Q', 'D');
  adjusted_val = dependency(adjusted_val, 'V', 'D');

  const bool prev_h = old_misa & (1L << ('H' - 'A'));
  const reg_t new_misa = (adjusted_val & write_mask) | (old_misa & ~write_mask);
  const bool new_h = new_misa & (1L << ('H' - 'A'));
  const bool new_v = proc->get_isa().has_any_vector();

  proc->set_extension_enable(EXT_ZCA, (new_misa & (1L << ('C' - 'A'))) || !proc->get_isa().extension_enabled('C'));
  proc->set_extension_enable(EXT_ZCF, (new_misa & (1L << ('F' - 'A'))) && proc->extension_enabled(EXT_ZCA) && proc->get_xlen() == 32);
  proc->set_extension_enable(EXT_ZCD, (new_misa & (1L << ('D' - 'A'))) && proc->extension_enabled(EXT_ZCA));
  proc->set_extension_enable(EXT_ZCB, proc->extension_enabled(EXT_ZCA));
  proc->set_extension_enable(EXT_ZCMP, proc->extension_enabled(EXT_ZCA));
  proc->set_extension_enable(EXT_ZCMT, proc->extension_enabled(EXT_ZCA));
  proc->set_extension_enable(EXT_ZFH, new_misa & (1L << ('F' - 'A')));
  proc->set_extension_enable(EXT_ZFHMIN, new_misa & (1L << ('F' - 'A')));
  proc->set_extension_enable(EXT_ZVFH, new_v && proc->get_isa().get_zvf() && proc->extension_enabled(EXT_ZFHMIN));
  proc->set_extension_enable(EXT_ZVFHMIN, new_v && proc->get_isa().get_zvf());
  proc->set_extension_enable(EXT_ZAAMO, (new_misa & (1L << ('A' - 'A'))) || !proc->get_isa().extension_enabled('A'));
  proc->set_extension_enable(EXT_ZALRSC, (new_misa & (1L << ('A' - 'A'))) || !proc->get_isa().extension_enabled('A'));
  proc->set_extension_enable(EXT_ZABHA, (new_misa & (1L << ('A' - 'A'))) || !proc->get_isa().extension_enabled('A'));
  proc->set_extension_enable(EXT_ZACAS, (new_misa & (1L << ('A' - 'A'))) || !proc->get_isa().extension_enabled('A'));
  proc->set_extension_enable(EXT_ZBA, (new_misa & (1L << ('B' - 'A'))) || !proc->get_isa().extension_enabled('B'));
  proc->set_extension_enable(EXT_ZBB, (new_misa & (1L << ('B' - 'A'))) || !proc->get_isa().extension_enabled('B'));
  proc->set_extension_enable(EXT_ZBS, (new_misa & (1L << ('B' - 'A'))) || !proc->get_isa().extension_enabled('B'));

  // clear the hypervisor-only bits in MSTATUS while they are still writable
  if (!new_h && prev_h) {
    const reg_t new_mstatus = state->mstatus->read() & ~(MSTATUS_GVA | MSTATUS_MPV);
    state->mstatus->write(new_mstatus);
    if (state->mstatush) state->mstatush->write(new_mstatus >> 32);  // log mstatush change
  }

  basic_csr_t::unlogged_write(new_misa);

  // update the hypervisor-only bits in MEDELEG and other CSRs
  if (!new_h && prev_h) {
    state->medeleg->write(state->medeleg->read());
    if (state->mnstatus) state->mnstatus->write(state->mnstatus->read());
    state->mie->write_with_mask(MIP_HS_MASK, 0);  // also takes care of hie, sie
    state->mip->write_with_mask(MIP_HS_MASK, 0);  // also takes care of hip, sip, hvip
    state->hstatus->write(0);
    for (reg_t i = 0; i < N_HPMCOUNTERS; ++i) {
      state->mevent[i]->write(state->mevent[i]->read());
    }
    state->mcyclecfg->write(state->mcyclecfg->read());
    state->minstretcfg->write(state->minstretcfg->read());
  }

  proc->get_mmu()->flush_tlb();
  proc->build_opcode_map();

  return true;
}

bool misa_csr_t::extension_enabled_const(unsigned char ext) const noexcept {
  assert(!(1 & (write_mask >> (ext - 'A'))));
  return extension_enabled(ext);
}

// implement class mip_or_mie_csr_t
mip_or_mie_csr_t::mip_or_mie_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr),
  val(0) {
}

reg_t mip_or_mie_csr_t::read() const noexcept {
  return val;
}

void mip_or_mie_csr_t::write_with_mask(const reg_t mask, const reg_t val) noexcept {
  this->val = (this->val & ~mask) | (val & mask);
  log_write();
}

bool mip_or_mie_csr_t::unlogged_write(const reg_t val) noexcept {
  write_with_mask(write_mask(), val);
  return false; // avoid double logging: already logged by write_with_mask()
}

mip_csr_t::mip_csr_t(processor_t* const proc, const reg_t addr):
  mip_or_mie_csr_t(proc, addr) {
}

void mip_csr_t::write_with_mask(const reg_t mask, const reg_t val) noexcept {
  if (!(state->mvien->read() & MIP_SEIP) && (mask & MIP_SEIP))
    state->mvip->write_with_mask(MIP_SEIP, val); // mvip.SEIP is an alias of mip.SEIP when mvien.SEIP=0
  mip_or_mie_csr_t::write_with_mask(mask & ~MIP_SEIP, val);
}

reg_t mip_csr_t::read() const noexcept {
  return val | state->hvip->basic_csr_t::read() | ((state->mvien->read() & MIP_SEIP) ? 0 : (state->mvip->basic_csr_t::read() & MIP_SEIP));
}

reg_t mip_csr_t::read_for_write() const noexcept {
  return (read() & ~MIP_SEIP) | (state->mvip->basic_csr_t::read() & MIP_SEIP);
}

void mip_csr_t::backdoor_write_with_mask(const reg_t mask, const reg_t val) noexcept {
  this->val = (this->val & ~mask) | (val & mask);
}

reg_t mip_csr_t::write_mask() const noexcept {
  // MIP_STIP is writable unless SSTC exists and STCE is set in MENVCFG
  const reg_t supervisor_ints = proc->extension_enabled('S') ? MIP_SSIP | ((state->menvcfg->read() &  MENVCFG_STCE) ? 0 : MIP_STIP) | MIP_SEIP : 0;
  const reg_t lscof_int = proc->extension_enabled(EXT_SSCOFPMF) ? MIP_LCOFIP : 0;
  const reg_t vssip_int = proc->extension_enabled('H') ? MIP_VSSIP : 0;
  const reg_t hypervisor_ints = proc->extension_enabled('H') ? MIP_HS_MASK : 0;
  // We must mask off sgeip, vstip, and vseip. All three of these
  // bits are aliases for the same bits in hip. The hip spec says:
  //  * sgeip is read-only -- write hgeip instead
  //  * vseip is read-only -- write hvip instead
  //  * vstip is read-only -- write hvip instead
  return (supervisor_ints | hypervisor_ints | lscof_int) &
         (MIP_SEIP | MIP_SSIP | MIP_STIP | MIP_LCOFIP | vssip_int);
}

mie_csr_t::mie_csr_t(processor_t* const proc, const reg_t addr):
  mip_or_mie_csr_t(proc, addr) {
}

reg_t mie_csr_t::write_mask() const noexcept {
  const reg_t supervisor_ints = proc->extension_enabled('S') ? MIP_SSIP | MIP_STIP | MIP_SEIP : 0;
  const reg_t lscof_int = proc->extension_enabled(EXT_SSCOFPMF) ? MIP_LCOFIP : 0;
  const reg_t hypervisor_ints = proc->extension_enabled('H') ? MIP_HS_MASK : 0;
  const reg_t coprocessor_ints = (reg_t)proc->any_custom_extensions() << IRQ_COP;
  const reg_t delegable_ints = supervisor_ints | coprocessor_ints | lscof_int;
  const reg_t all_ints = delegable_ints | hypervisor_ints | MIP_MSIP | MIP_MTIP | MIP_MEIP;
  return all_ints;
}

// implement class generic_int_accessor_t
generic_int_accessor_t::generic_int_accessor_t(state_t* const state,
                                               const reg_t read_mask,
                                               const reg_t ip_write_mask,
                                               const reg_t ie_write_mask,
                                               const mask_mode_t mask_mode,
                                               const int shiftamt):
  state(state),
  read_mask(read_mask),
  ip_write_mask(ip_write_mask),
  ie_write_mask(ie_write_mask),
  mask_mideleg(mask_mode == MIDELEG),
  mask_hideleg(mask_mode == HIDELEG),
  shiftamt(shiftamt) {
}

reg_t generic_int_accessor_t::ip_read() const noexcept {
  return (state->mip->read() & deleg_mask() & read_mask) >> shiftamt;
}

void generic_int_accessor_t::ip_write(const reg_t val) noexcept {
  const reg_t mask = deleg_mask() & ip_write_mask;
  state->mip->write_with_mask(mask, val << shiftamt);
}

reg_t generic_int_accessor_t::ie_read() const noexcept {
  return (state->mie->read() & deleg_mask() & read_mask) >> shiftamt;
}

void generic_int_accessor_t::ie_write(const reg_t val) noexcept {
  const reg_t mask = deleg_mask() & ie_write_mask;
  state->mie->write_with_mask(mask, val << shiftamt);
}

reg_t generic_int_accessor_t::deleg_mask() const {
  const reg_t hideleg_mask = mask_hideleg ? state->hideleg->read() : (reg_t)~0;
  const reg_t mideleg_mask = mask_mideleg ? state->mideleg->read() : (reg_t)~0;
  return hideleg_mask & mideleg_mask;
}

// implement class mip_proxy_csr_t
mip_proxy_csr_t::mip_proxy_csr_t(processor_t* const proc, const reg_t addr, generic_int_accessor_t_p accr):
  csr_t(proc, addr),
  accr(std::move(accr)) {
}

void mip_proxy_csr_t::verify_permissions(insn_t insn, bool write) const {
  csr_t::verify_permissions(insn, write);
  if (proc->extension_enabled_const(EXT_SSAIA) && proc->extension_enabled('H')) {
    if ((state->csrmap[CSR_HVICTL]->read() & HVICTL_VTI) &&
        proc->extension_enabled('S') && state->v)
      throw trap_virtual_instruction(insn.bits()); // VS-mode attempts to access sip when hvictl.VTI=1
  }
}

reg_t mip_proxy_csr_t::read() const noexcept {
  return accr->ip_read();
}

bool mip_proxy_csr_t::unlogged_write(const reg_t val) noexcept {
  accr->ip_write(val);
  return false;  // accr has already logged
}

// implement class mie_proxy_csr_t
mie_proxy_csr_t::mie_proxy_csr_t(processor_t* const proc, const reg_t addr, generic_int_accessor_t_p accr):
  csr_t(proc, addr),
  accr(std::move(accr)) {
}

void mie_proxy_csr_t::verify_permissions(insn_t insn, bool write) const {
  csr_t::verify_permissions(insn, write);
  if (proc->extension_enabled_const(EXT_SSAIA) && proc->extension_enabled('H')) {
    if ((state->csrmap[CSR_HVICTL]->read() & HVICTL_VTI) &&
        proc->extension_enabled('S') && state->v)
      throw trap_virtual_instruction(insn.bits()); // VS-mode attempts to access sie when hvictl.VTI=1
  }
}

reg_t mie_proxy_csr_t::read() const noexcept {
  return accr->ie_read();
}

bool mie_proxy_csr_t::unlogged_write(const reg_t val) noexcept {
  accr->ie_write(val);
  return false;  // accr has already logged
}

// implement class mideleg_csr_t
mideleg_csr_t::mideleg_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0) {
}

reg_t mideleg_csr_t::read() const noexcept {
  reg_t val = basic_csr_t::read();
  if (proc->extension_enabled('H')) return val | MIDELEG_FORCED_MASK;
  // No need to clear MIDELEG_FORCED_MASK because those bits can never
  // get set in val.
  return val;
}

void mideleg_csr_t::verify_permissions(insn_t insn, bool write) const {
  basic_csr_t::verify_permissions(insn, write);
  if (!proc->extension_enabled('S'))
    throw trap_illegal_instruction(insn.bits());
}

bool mideleg_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t supervisor_ints = proc->extension_enabled('S') ? MIP_SSIP | MIP_STIP | MIP_SEIP : 0;
  const reg_t lscof_int = proc->extension_enabled(EXT_SSCOFPMF) ? MIP_LCOFIP : 0;
  const reg_t coprocessor_ints = (reg_t)proc->any_custom_extensions() << IRQ_COP;
  const reg_t delegable_ints = supervisor_ints | coprocessor_ints | lscof_int;

  return basic_csr_t::unlogged_write(val & delegable_ints);
}

// implement class medeleg_csr_t
medeleg_csr_t::medeleg_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0),
  hypervisor_exceptions(0
                        | (1 << CAUSE_VIRTUAL_SUPERVISOR_ECALL)
                        | (1 << CAUSE_FETCH_GUEST_PAGE_FAULT)
                        | (1 << CAUSE_LOAD_GUEST_PAGE_FAULT)
                        | (1 << CAUSE_VIRTUAL_INSTRUCTION)
                        | (1 << CAUSE_STORE_GUEST_PAGE_FAULT)),
  mmu_exceptions(0
                 | (1 << CAUSE_FETCH_PAGE_FAULT)
                 | (1 << CAUSE_LOAD_PAGE_FAULT)
                 | (1 << CAUSE_STORE_PAGE_FAULT)) {
}

void medeleg_csr_t::verify_permissions(insn_t insn, bool write) const {
  basic_csr_t::verify_permissions(insn, write);
  if (!proc->extension_enabled('S'))
    throw trap_illegal_instruction(insn.bits());
}

bool medeleg_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t mask = 0
    | (proc->ialign() == 16 ? 0 : 1 << CAUSE_MISALIGNED_FETCH)
    | (1 << CAUSE_FETCH_ACCESS)
    | (1 << CAUSE_ILLEGAL_INSTRUCTION)
    | (1 << CAUSE_BREAKPOINT)
    | (1 << CAUSE_MISALIGNED_LOAD)
    | (1 << CAUSE_LOAD_ACCESS)
    | (1 << CAUSE_MISALIGNED_STORE) 
    | (1 << CAUSE_STORE_ACCESS)
    | (1 << CAUSE_USER_ECALL)
    | (1 << CAUSE_SUPERVISOR_ECALL)
    | (proc->has_mmu() ? mmu_exceptions : 0)
    | (proc->extension_enabled('H') ? hypervisor_exceptions : 0)
    | ((proc->extension_enabled(EXT_ZICFISS) || proc->extension_enabled(EXT_ZICFILP))?
        (1 << CAUSE_SOFTWARE_CHECK_FAULT) : 0)
    | (proc->extension_enabled(EXT_ZICNTR)?
        (1 << CAUSE_HARDWARE_ERROR_FAULT) : 0)
    ;
  proc->get_mmu()->flush_icache_for_triggers();
  return basic_csr_t::unlogged_write(val & mask);
}

sip_csr_t::sip_csr_t(processor_t* const proc, const reg_t addr, generic_int_accessor_t_p accr):
  mip_proxy_csr_t(proc, addr, accr) {
}

reg_t sip_csr_t::read() const noexcept {
  const reg_t mask = ~state->mideleg->read() & state->mvien->read();
  return (mip_proxy_csr_t::read() & ~mask) | (state->mvip->read() & mask);
}

bool sip_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t mask = ~state->mideleg->read() & state->mvien->read();
  state->mvip->write_with_mask(mask & accr->get_ip_write_mask(), val);
  return mip_proxy_csr_t::unlogged_write(val & ~mask);
}

sie_csr_t::sie_csr_t(processor_t* const proc, const reg_t addr, generic_int_accessor_t_p accr):
  mie_proxy_csr_t(proc, addr, accr),
  val(0) {
}

reg_t sie_csr_t::read() const noexcept {
  const reg_t mask = ~state->mideleg->read() & state->mvien->read();
  return (mie_proxy_csr_t::read() & ~mask) | (val & mask);
}

bool sie_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t mask = ~state->mideleg->read() & state->mvien->read();
  this->val = (this->val & ~mask) | (val & mask);
  mie_proxy_csr_t::unlogged_write(val & ~mask);
  return true;
}

// implement class masked_csr_t
masked_csr_t::masked_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  basic_csr_t(proc, addr, init),
  mask(mask) {
}

bool masked_csr_t::unlogged_write(const reg_t val) noexcept {
  return basic_csr_t::unlogged_write((read() & ~mask) | (val & mask));
}

envcfg_csr_t::envcfg_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask,
                             const reg_t init):
  masked_csr_t(proc, addr, mask, init) {
  // In unlogged_write() we WARLize this field for all three of [msh]envcfg
  assert(MENVCFG_CBIE == SENVCFG_CBIE && MENVCFG_CBIE == HENVCFG_CBIE);
}

bool envcfg_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t cbie_reserved = 2; // Reserved value of xenvcfg.CBIE
  reg_t adjusted_val = get_field(val, MENVCFG_CBIE) != cbie_reserved ? val : set_field(val, MENVCFG_CBIE, 0);

  const reg_t pmm_reserved = 1; // Reserved value of xseccfg.PMM
  const reg_t pmm = get_field(adjusted_val, MENVCFG_PMM);
  adjusted_val = set_field(adjusted_val, MENVCFG_PMM, pmm != pmm_reserved ? pmm : 0);

  if (get_field(adjusted_val, MENVCFG_PMM) != get_field(read(), MENVCFG_PMM))
    proc->get_mmu()->flush_tlb();

  bool ret = masked_csr_t::unlogged_write(adjusted_val);
  state->time->sync();
  return ret;
}

// implement class henvcfg_csr_t
henvcfg_csr_t::henvcfg_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init, csr_t_p menvcfg):
  envcfg_csr_t(proc, addr, mask, init),
  menvcfg(std::move(menvcfg)) {
}

// implement class base_atp_csr_t and family
base_atp_csr_t::base_atp_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0) {
}

bool base_atp_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t newval = proc->has_mmu() ? compute_new_satp(val) : 0;
  if (newval != read())
    proc->get_mmu()->flush_tlb();
  return basic_csr_t::unlogged_write(newval);
}

bool base_atp_csr_t::satp_valid(reg_t val) const noexcept {
  if (proc->get_xlen() == 32) {
    switch (get_field(val, SATP32_MODE)) {
      case SATP_MODE_OFF: return true;
      case SATP_MODE_SV32: return proc->get_max_vaddr_bits() >= 32;
      default: return false;
    }
  } else {
    switch (get_field(val, SATP64_MODE)) {
      case SATP_MODE_OFF: return true;
      case SATP_MODE_SV39: return proc->get_max_vaddr_bits() >= 39;
      case SATP_MODE_SV48: return proc->get_max_vaddr_bits() >= 48;
      case SATP_MODE_SV57: return proc->get_max_vaddr_bits() >= 57;
      default: return false;
    }
  }
}

reg_t base_atp_csr_t::compute_new_satp(reg_t val) const noexcept {
  reg_t rv64_ppn_mask = (reg_t(1) << (proc->paddr_bits() - PGSHIFT)) - 1;

  reg_t mode_mask = proc->get_xlen() == 32 ? SATP32_MODE : SATP64_MODE;
  reg_t asid_mask_if_enabled = proc->get_xlen() == 32 ? SATP32_ASID : SATP64_ASID;
  reg_t asid_mask = proc->supports_impl(IMPL_MMU_ASID) ? asid_mask_if_enabled : 0;
  reg_t ppn_mask = proc->get_xlen() == 32 ? SATP32_PPN : SATP64_PPN & rv64_ppn_mask;
  reg_t new_mask = (satp_valid(val) ? mode_mask : 0) | asid_mask | ppn_mask;
  reg_t old_mask = satp_valid(val) ? 0 : mode_mask;

  return (new_mask & val) | (old_mask & read());
}

satp_csr_t::satp_csr_t(processor_t* const proc, const reg_t addr):
  base_atp_csr_t(proc, addr) {
}

void satp_csr_t::verify_permissions(insn_t insn, bool write) const {
  base_atp_csr_t::verify_permissions(insn, write);
  if (get_field(state->mstatus->read(), MSTATUS_TVM))
    require(state->prv == PRV_M);
}

virtualized_satp_csr_t::virtualized_satp_csr_t(processor_t* const proc, satp_csr_t_p orig, csr_t_p virt):
  virtualized_csr_t(proc, orig, virt),
  orig_satp(orig) {
}

void virtualized_satp_csr_t::verify_permissions(insn_t insn, bool write) const {
  virtualized_csr_t::verify_permissions(insn, write);

  // If satp is accessed from VS mode, it's really accessing vsatp,
  // and the hstatus.VTVM bit controls.
  if (state->v) {
    if (get_field(state->hstatus->read(), HSTATUS_VTVM))
      throw trap_virtual_instruction(insn.bits());
  }
  else {
    orig_csr->verify_permissions(insn, write);
  }
}

bool virtualized_satp_csr_t::unlogged_write(const reg_t val) noexcept {
  // If unsupported Mode field: no change to contents
  const reg_t newval = orig_satp->satp_valid(val) ? val : read();
  return virtualized_csr_t::unlogged_write(newval);
}

// implement class wide_counter_csr_t
wide_counter_csr_t::wide_counter_csr_t(processor_t* const proc, const reg_t addr, smcntrpmf_csr_t_p config_csr):
  csr_t(proc, addr),
  val(0),
  written(false),
  config_csr(std::move(config_csr)) {
}

reg_t wide_counter_csr_t::read() const noexcept {
  return val;
}

void wide_counter_csr_t::bump(const reg_t howmuch) noexcept {
  if (written) {
    // Because writing a CSR serializes the simulator, howmuch should
    // reflect exactly one instruction: the explicit CSR write.
    // If counting is disabled, though, howmuch will be zero.
    assert(howmuch <= 1);
    // The ISA mandates that explicit writes to instret take precedence
    // over the instret, so simply skip the increment.
    written = false;
  } else if (is_counting_enabled()) {
    val += howmuch;  // to keep log reasonable size, don't log every bump
  }
  // Clear cached value
  config_csr->reset_prev();
}

bool wide_counter_csr_t::unlogged_write(const reg_t val) noexcept {
  // Because writing a CSR serializes the simulator and is followed by a
  // bump, back-to-back writes with no intervening bump should never occur.
  assert(!written);
  written = true;

  this->val = val;
  return true;
}

// Returns true if counting is not inhibited by Smcntrpmf.
// Note that minstretcfg / mcyclecfg / mhpmevent* share the same inhibit bits.
bool wide_counter_csr_t::is_counting_enabled() const noexcept {
  auto prv = state->prv_changed ? state->prev_prv : state->prv;
  auto v = state->v_changed ? state->prev_v : state->v;
  auto mask = MHPMEVENT_MINH;
  if (prv == PRV_S) {
    mask = v ? MHPMEVENT_VSINH : MHPMEVENT_SINH;
  } else if (prv == PRV_U) {
    mask = v ? MHPMEVENT_VUINH : MHPMEVENT_UINH;
  }
  return (config_csr->read_prev() & mask) == 0;
}

// implement class time_counter_csr_t
time_counter_csr_t::time_counter_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr),
  shadow_val(0) {
}

reg_t time_counter_csr_t::read() const noexcept {
  // reading the time CSR in VS or VU mode returns the sum of the contents of
  // htimedelta and the actual value of time.
  if (state->v)
    return shadow_val + state->htimedelta->read();
  else
    return shadow_val;
}

void time_counter_csr_t::sync() noexcept {
  if (proc->extension_enabled(EXT_SSTC)) {
    const reg_t mip_val = (shadow_val >= state->stimecmp->read() ? MIP_STIP : 0) |
      (shadow_val + state->htimedelta->read() >= state->vstimecmp->read() ? MIP_VSTIP : 0);
    // STIP is software-writable when menvcfg.STCE = 0, so leave it alone then.
    // VSTIP is not (hvip.VSTIP is ORed in on read), so clear it when henvcfg.STCE = 0.
    const reg_t mask = ((state->menvcfg->read() & MENVCFG_STCE) ? MIP_STIP : 0) | MIP_VSTIP;
    const reg_t vstip = (state->henvcfg->read() & HENVCFG_STCE) ? (mip_val & MIP_VSTIP) : 0;
    state->mip->backdoor_write_with_mask(mask, (mip_val & MIP_STIP) | vstip);
  }
}

void time_counter_csr_t::sync(const reg_t val) noexcept {
  shadow_val = val;
  sync();
}

proxy_csr_t::proxy_csr_t(processor_t* const proc, const reg_t addr, csr_t_p delegate):
  csr_t(proc, addr),
  delegate(std::move(delegate)) {
}

reg_t proxy_csr_t::read() const noexcept {
  return delegate->read();
}

bool proxy_csr_t::unlogged_write(const reg_t val) noexcept {
  delegate->write(val);  // log only under the original (delegate's) name
  return false;
}

const_csr_t::const_csr_t(processor_t* const proc, const reg_t addr, reg_t val):
  csr_t(proc, addr),
  val(val) {
}

reg_t const_csr_t::read() const noexcept {
  return val;
}

bool const_csr_t::unlogged_write(const reg_t UNUSED val) noexcept {
  return false;
}

counter_proxy_csr_t::counter_proxy_csr_t(processor_t* const proc, const reg_t addr, csr_t_p delegate):
  proxy_csr_t(proc, addr, delegate) {
}

bool counter_proxy_csr_t::myenable(csr_t_p counteren) const noexcept {
  return 1 & (counteren->read() >> (address & 31));
}

void counter_proxy_csr_t::verify_permissions(insn_t insn, bool write) const {
  proxy_csr_t::verify_permissions(insn, write);

  const bool mctr_ok = (state->prv < PRV_M) ? myenable(state->mcounteren) : true;
  const bool hctr_ok = state->v ? myenable(state->hcounteren) : true;
  const bool sctr_ok = (proc->extension_enabled('S') && state->prv < PRV_S) ? myenable(state->scounteren) : true;

  if (!mctr_ok)
    throw trap_illegal_instruction(insn.bits());
  if (!hctr_ok)
      throw trap_virtual_instruction(insn.bits());
  if (!sctr_ok) {
    if (state->v)
      throw trap_virtual_instruction(insn.bits());
    else
      throw trap_illegal_instruction(insn.bits());
  }
}

mevent_csr_t::mevent_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0) {
}

bool mevent_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t mask = (proc->extension_enabled(EXT_SSCOFPMF) ? MHPMEVENT_OF | MHPMEVENT_MINH
    | (proc->extension_enabled_const('U') ? MHPMEVENT_UINH : 0)
    | (proc->extension_enabled_const('S') ? MHPMEVENT_SINH : 0)
    | (proc->extension_enabled('H') ? MHPMEVENT_VUINH | MHPMEVENT_VSINH : 0) : 0)
    | (proc->extension_enabled_const(EXT_ZIHPM) ? MHPMEVENT_EVENT : 0);
  return basic_csr_t::unlogged_write(val & mask);
}

hpmcounter_csr_t::hpmcounter_csr_t(processor_t* const proc, const reg_t addr, csr_t_p mevent):
  csr_t(proc, addr),
  val(0),
  mevent(std::move(mevent)) {
}

reg_t hpmcounter_csr_t::read() const noexcept {
  return val;
}

bool hpmcounter_csr_t::unlogged_write(const reg_t val) noexcept {
  this->val = val;
  return true;
}

void hpmcounter_csr_t::count_event() noexcept {
  const reg_t index = address - CSR_MHPMCOUNTER3 + FIRST_HPMCOUNTER;
  if (state->mcountinhibit->read() & (reg_t(1) << index))
    return;

  const reg_t event = mevent->read();
  const bool sscofpmf = proc->extension_enabled(EXT_SSCOFPMF);
  if (sscofpmf) {
    reg_t inhibit = MHPMEVENT_MINH;
    if (state->prv == PRV_S)
      inhibit = state->v ? MHPMEVENT_VSINH : MHPMEVENT_SINH;
    else if (state->prv == PRV_U)
      inhibit = state->v ? MHPMEVENT_VUINH : MHPMEVENT_UINH;
    if (event & inhibit)
      return;
  }

  const bool overflow = ++val == 0;
  if (overflow && sscofpmf && !(event & MHPMEVENT_OF)) {
    mevent->write(event | MHPMEVENT_OF);
    state->mip->backdoor_write_with_mask(MIP_LCOFIP, MIP_LCOFIP);
  }
}

hypervisor_csr_t::hypervisor_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0) {
}

void hypervisor_csr_t::verify_permissions(insn_t insn, bool write) const {
  basic_csr_t::verify_permissions(insn, write);
  if (!proc->extension_enabled('H'))
    throw trap_illegal_instruction(insn.bits());
}

hideleg_csr_t::hideleg_csr_t(processor_t* const proc, const reg_t addr, csr_t_p mideleg):
  masked_csr_t(proc, addr, MIP_VS_MASK, 0),
  mideleg(std::move(mideleg)) {
}

reg_t hideleg_csr_t::read() const noexcept {
  return masked_csr_t::read() & mideleg->read();
}

hgatp_csr_t::hgatp_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0) {
}

void hgatp_csr_t::verify_permissions(insn_t insn, bool write) const {
  basic_csr_t::verify_permissions(insn, write);
  if (!state->v && get_field(state->mstatus->read(), MSTATUS_TVM))
     require_privilege(PRV_M);
}

bool hgatp_csr_t::unlogged_write(const reg_t val) noexcept {
  proc->get_mmu()->flush_tlb();

  reg_t mask;
  if (proc->get_const_xlen() == 32) {
    mask = HGATP32_PPN |
        HGATP32_MODE |
        (proc->supports_impl(IMPL_MMU_VMID) ? HGATP32_VMID : 0);
  } else {
    mask = (HGATP64_PPN & ((reg_t(1) << (proc->paddr_bits() - PGSHIFT)) - 1)) |
        (proc->supports_impl(IMPL_MMU_VMID) ? HGATP64_VMID : 0);

    if (get_field(val, HGATP64_MODE) == HGATP_MODE_OFF ||
        (proc->get_max_vaddr_bits() >= 39 && get_field(val, HGATP64_MODE) == HGATP_MODE_SV39X4) ||
        (proc->get_max_vaddr_bits() >= 48 && get_field(val, HGATP64_MODE) == HGATP_MODE_SV48X4) ||
        (proc->get_max_vaddr_bits() >= 57 && get_field(val, HGATP64_MODE) == HGATP_MODE_SV57X4))
      mask |= HGATP64_MODE;
  }
  mask &= ~(reg_t)3;
  return basic_csr_t::unlogged_write((read() & ~mask) | (val & mask));
}

tselect_csr_t::tselect_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0) {
}

bool tselect_csr_t::unlogged_write(const reg_t val) noexcept {
  return basic_csr_t::unlogged_write((val < proc->TM.count()) ? val : read());
}

tdata1_csr_t::tdata1_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

reg_t tdata1_csr_t::read() const noexcept {
  return proc->TM.tdata1_read(state->tselect->read());
}

bool tdata1_csr_t::unlogged_write(const reg_t val) noexcept {
  return proc->TM.tdata1_write(state->tselect->read(), val);
}

tdata2_csr_t::tdata2_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

reg_t tdata2_csr_t::read() const noexcept {
  return proc->TM.tdata2_read(state->tselect->read());
}

bool tdata2_csr_t::unlogged_write(const reg_t val) noexcept {
  return proc->TM.tdata2_write(state->tselect->read(), val);
}

tdata3_csr_t::tdata3_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

reg_t tdata3_csr_t::read() const noexcept {
  return proc->TM.tdata3_read(state->tselect->read());
}

bool tdata3_csr_t::unlogged_write(const reg_t val) noexcept {
  return proc->TM.tdata3_write(state->tselect->read(), val);
}

tinfo_csr_t::tinfo_csr_t(processor_t* const proc, const reg_t addr) :
  csr_t(proc, addr) {
}

reg_t tinfo_csr_t::read() const noexcept {
  return proc->TM.tinfo_read(state->tselect->read());
}

debug_mode_csr_t::debug_mode_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, 0) {
}

void debug_mode_csr_t::verify_permissions(insn_t insn, bool write) const {
  basic_csr_t::verify_permissions(insn, write);
  if (!state->debug_mode)
    throw trap_illegal_instruction(insn.bits());
}

dpc_csr_t::dpc_csr_t(processor_t* const proc, const reg_t addr):
  epc_csr_t(proc, addr) {
}

void dpc_csr_t::verify_permissions(insn_t insn, bool write) const {
  epc_csr_t::verify_permissions(insn, write);
  if (!state->debug_mode)
    throw trap_illegal_instruction(insn.bits());
}

dcsr_csr_t::dcsr_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr),
  prv(0),
  step(false),
  ebreakm(false),
  ebreaks(false),
  ebreaku(false),
  ebreakvs(false),
  ebreakvu(false),
  v(false),
  mprven(false),
  cause(0),
  ext_cause(0),
  cetrig(0),
  pelp(elp_t::NO_LP_EXPECTED) {
}

void dcsr_csr_t::verify_permissions(insn_t insn, bool write) const {
  csr_t::verify_permissions(insn, write);
  if (!state->debug_mode)
    throw trap_illegal_instruction(insn.bits());
}

reg_t dcsr_csr_t::read() const noexcept {
  reg_t result = 0;
  result = set_field(result, DCSR_XDEBUGVER, 4);
  result = set_field(result, DCSR_EBREAKM, ebreakm);
  result = set_field(result, DCSR_EBREAKS, ebreaks);
  result = set_field(result, DCSR_EBREAKU, ebreaku);
  result = set_field(result, CSR_DCSR_EBREAKVS, ebreakvs);
  result = set_field(result, CSR_DCSR_EBREAKVU, ebreakvu);
  result = set_field(result, DCSR_STOPCOUNT, 0);
  result = set_field(result, DCSR_STOPTIME, 0);
  result = set_field(result, DCSR_CAUSE, cause);
  result = set_field(result, DCSR_EXTCAUSE, ext_cause);
  if (proc->extension_enabled(EXT_SMDBLTRP))
    result = set_field(result, DCSR_CETRIG, cetrig);
  result = set_field(result, DCSR_STEP, step);
  result = set_field(result, DCSR_PRV, prv);
  result = set_field(result, CSR_DCSR_V, v);
  result = set_field(result, DCSR_MPRVEN, mprven);
  result = set_field(result, DCSR_PELP, pelp);
  return result;
}

bool dcsr_csr_t::unlogged_write(const reg_t val) noexcept {
  prv = get_field(val, DCSR_PRV);
  step = get_field(val, DCSR_STEP);
  // TODO: ndreset and fullreset
  ebreakm = get_field(val, DCSR_EBREAKM);
  ebreaks = proc->extension_enabled('S') ? get_field(val, DCSR_EBREAKS) : false;
  ebreaku = proc->extension_enabled('U') ? get_field(val, DCSR_EBREAKU) : false;
  ebreakvs = proc->extension_enabled('H') ? get_field(val, CSR_DCSR_EBREAKVS) : false;
  ebreakvu = proc->extension_enabled('H') ? get_field(val, CSR_DCSR_EBREAKVU) : false;
  v = proc->extension_enabled('H') ? get_field(val, CSR_DCSR_V) : false;
  mprven = get_field(val, CSR_DCSR_MPRVEN);
  pelp = proc->extension_enabled(EXT_ZICFILP) ?
         static_cast<elp_t>(get_field(val, DCSR_PELP)) : elp_t::NO_LP_EXPECTED;
  cetrig = proc->extension_enabled(EXT_SMDBLTRP) ? get_field(val, DCSR_CETRIG) : false;
  return true;
}

void dcsr_csr_t::update_fields(const uint8_t cause, uint8_t ext_cause, const reg_t prv,
                               const bool v, const elp_t pelp) noexcept {
  this->cause = cause;
  this->ext_cause = ext_cause;
  this->prv = prv;
  this->v = v;
  this->pelp = pelp;
  log_write();
}

float_csr_t::float_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  masked_csr_t(proc, addr, mask, init) {
}

void float_csr_t::verify_permissions(insn_t insn, bool write) const {
  masked_csr_t::verify_permissions(insn, write);

  if (!((proc->extension_enabled('F') && STATE.sstatus->enabled(SSTATUS_FS))
        || proc->extension_enabled(EXT_ZFINX)))
    throw trap_illegal_instruction(insn.bits());

  if (proc->extension_enabled(EXT_SMSTATEEN) && proc->extension_enabled(EXT_ZFINX)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_FCSR))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_FCSR))
      throw trap_virtual_instruction(insn.bits());

    if ((proc->extension_enabled('S') && state->prv < PRV_S) && !(state->sstateen[0]->read() & SSTATEEN0_FCSR)) {
      if (state->v)
        throw trap_virtual_instruction(insn.bits());
      else
        throw trap_illegal_instruction(insn.bits());
    }
  }
}

bool float_csr_t::unlogged_write(const reg_t val) noexcept {
  if (!proc->extension_enabled(EXT_ZFINX))
    dirty_fp_state;
  return masked_csr_t::unlogged_write(val);
}

composite_csr_t::composite_csr_t(processor_t* const proc, const reg_t addr, csr_t_p upper_csr, csr_t_p lower_csr, const unsigned upper_lsb):
  csr_t(proc, addr),
  upper_csr(std::move(upper_csr)),
  lower_csr(std::move(lower_csr)),
  upper_lsb(upper_lsb) {
}

void composite_csr_t::verify_permissions(insn_t insn, bool write) const {
  // It is reasonable to assume that either underlying CSR will have
  // the same permissions as this composite.
  upper_csr->verify_permissions(insn, write);
}

reg_t composite_csr_t::read() const noexcept {
  return (upper_csr->read() << upper_lsb) | lower_csr->read();
}

bool composite_csr_t::unlogged_write(const reg_t val) noexcept {
  upper_csr->write(val >> upper_lsb);
  lower_csr->write(val);
  return false;  // logging is done only by the underlying CSRs
}

seed_csr_t::seed_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

void seed_csr_t::verify_permissions(insn_t insn, bool write) const {
  /* Read-only access disallowed due to wipe-on-read side effect */
  /* XXX mseccfg.sseed and mseccfg.useed should be verified. */
  if (!proc->extension_enabled(EXT_ZKR) || !write)
    throw trap_illegal_instruction(insn.bits());
  csr_t::verify_permissions(insn, write);

  if (state->v) {
    if (state->mseccfg->get_sseed() && write)
      throw trap_virtual_instruction(insn.bits());
    else
      throw trap_illegal_instruction(insn.bits());
  } else if ((state->prv == PRV_U && !state->mseccfg->get_useed()) ||
             (state->prv == PRV_S && !state->mseccfg->get_sseed())) {
      throw trap_illegal_instruction(insn.bits());
  }
}

reg_t seed_csr_t::read() const noexcept {
  return proc->es.get_seed();
}

bool seed_csr_t::unlogged_write(const reg_t val) noexcept {
  proc->es.set_seed(val);
  return true;
}

vector_csr_t::vector_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  basic_csr_t(proc, addr, init),
  mask(mask) {
}

void vector_csr_t::verify_permissions(insn_t insn, bool write) const {
  require(proc->any_vector_extensions() && STATE.sstatus->enabled(SSTATUS_VS));
  basic_csr_t::verify_permissions(insn, write);
}

void vector_csr_t::write_raw(const reg_t val) noexcept {
  const bool success = basic_csr_t::unlogged_write(val);
  if (success)
    log_write();
}

bool vector_csr_t::unlogged_write(const reg_t val) noexcept {
  if (mask == 0) return false;
  STATE.sstatus->dirty(SSTATUS_VS);
  return basic_csr_t::unlogged_write(val & mask);
}

vxsat_csr_t::vxsat_csr_t(processor_t* const proc, const reg_t addr):
  masked_csr_t(proc, addr, /*mask*/ 1, /*init*/ 0) {
}

void vxsat_csr_t::verify_permissions(insn_t insn, bool write) const {
  require(!proc->any_vector_extensions() || STATE.sstatus->enabled(SSTATUS_VS));
  masked_csr_t::verify_permissions(insn, write);
}

bool vxsat_csr_t::unlogged_write(const reg_t val) noexcept {
  if (proc->any_vector_extensions())
    STATE.sstatus->dirty(SSTATUS_VS);
  return masked_csr_t::unlogged_write(val);
}

// implement class hstateen_csr_t
hstateen_csr_t::hstateen_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask,
                               const reg_t init, uint8_t index):
  basic_csr_t(proc, addr, init),
  index(index),
  mask(mask) {
}

reg_t hstateen_csr_t::read() const noexcept {
  // For every bit in an mstateen CSR that is zero (whether read-only zero or set to zero),
  // the same bit appears as read-only zero in the matching hstateen and sstateen CSRs
  return basic_csr_t::read() & state->mstateen[index]->read();
}

bool hstateen_csr_t::unlogged_write(const reg_t val) noexcept {
  // For every bit in an mstateen CSR that is zero (whether read-only zero or set to zero),
  // the same bit appears as read-only zero in the matching hstateen and sstateen CSRs
  const reg_t mask = this->mask & state->mstateen[index]->read();
  return basic_csr_t::unlogged_write((basic_csr_t::read() & ~mask) | (val & mask));
}

void hstateen_csr_t::verify_permissions(insn_t insn, bool write) const {
  if ((state->prv < PRV_M) && !(state->mstateen[index]->read() & MSTATEEN_HSTATEEN))
    throw trap_illegal_instruction(insn.bits());
  basic_csr_t::verify_permissions(insn, write);
}

// implement class sstateen_csr_t
sstateen_csr_t::sstateen_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask,
                               const reg_t init, uint8_t index):
  hstateen_csr_t(proc, addr, mask, init, index) {
}

reg_t sstateen_csr_t::read() const noexcept {
  // For every bit in an mstateen CSR that is zero (whether read-only zero or set to zero),
  // the same bit appears as read-only zero in the matching hstateen and sstateen CSRs
  // For every bit in an hstateen CSR that is zero (whether read-only zero or set to zero),
  // the same bit appears as read-only zero in sstateen when accessed in VS-mode
  if (state->v)
    return hstateen_csr_t::read() & state->hstateen[index]->read();
  else
    return hstateen_csr_t::read();
}

bool sstateen_csr_t::unlogged_write(const reg_t val) noexcept {
  // For every bit in an mstateen CSR that is zero (whether read-only zero or set to zero),
  // the same bit appears as read-only zero in the matching hstateen and sstateen CSRs
  // For every bit in an hstateen CSR that is zero (whether read-only zero or set to zero),
  // the same bit appears as read-only zero in sstateen when accessed in VS-mode
  if (state->v)
    return hstateen_csr_t::unlogged_write(val & state->hstateen[index]->read());
  else
    return hstateen_csr_t::unlogged_write(val);
}

void sstateen_csr_t::verify_permissions(insn_t insn, bool write) const {
  hstateen_csr_t::verify_permissions(insn, write);

  if (state->v && !(state->hstateen[index]->read() & HSTATEEN_SSTATEEN))
      throw trap_virtual_instruction(insn.bits());
}

// implement class senvcfg_csr_t
senvcfg_csr_t::senvcfg_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask,
                             const reg_t init):
  envcfg_csr_t(proc, addr, mask, init) {
}

void senvcfg_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_HENVCFG))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_SENVCFG))
      throw trap_virtual_instruction(insn.bits());
  }

  masked_csr_t::verify_permissions(insn, write);
}

// senvcfg.sse is read_only 0 when menvcfg.sse = 0
reg_t senvcfg_csr_t::read() const noexcept {
  reg_t envcfg = state->v ? state->henvcfg->read() : state->menvcfg->read();
  return masked_csr_t::read() & ~(envcfg & MENVCFG_SSE ? 0 : MENVCFG_SSE);
}

bool senvcfg_csr_t::unlogged_write(const reg_t val) noexcept {
  reg_t envcfg = state->v ? state->henvcfg->read() : state->menvcfg->read();
  const reg_t mask = envcfg | ~MENVCFG_SSE;
  return envcfg_csr_t::unlogged_write((masked_csr_t::read() & ~mask) | (val & mask));
}

void henvcfg_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_HENVCFG))
      throw trap_illegal_instruction(insn.bits());
  }

  masked_csr_t::verify_permissions(insn, write);
}

bool henvcfg_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t mask = menvcfg->read() | ~(MENVCFG_PBMTE | MENVCFG_STCE | MENVCFG_ADUE | MENVCFG_DTE | MENVCFG_SSE);
  return envcfg_csr_t::unlogged_write((masked_csr_t::read() & ~mask) | (val & mask));
}

time_sync_csr_t::time_sync_csr_t(processor_t* const proc, const reg_t addr, const reg_t init):
  basic_csr_t(proc, addr, init) {
}

bool time_sync_csr_t::unlogged_write(const reg_t val) noexcept {
  bool ret = basic_csr_t::unlogged_write(val);
  state->time->sync();
  return ret;
}

stimecmp_csr_t::stimecmp_csr_t(processor_t* const proc, const reg_t addr, const reg_t UNUSED imask):
  time_sync_csr_t(proc, addr, 0) {
}

void stimecmp_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (!(state->menvcfg->read() & MENVCFG_STCE)) {
    // access to (v)stimecmp with MENVCFG.STCE = 0
    if (state->prv < PRV_M)
      throw trap_illegal_instruction(insn.bits());
  }

  state->time_proxy->verify_permissions(insn, false);

  if (state->v && !(state->henvcfg->read() & HENVCFG_STCE)) {
    // access to vstimecmp with MENVCFG.STCE = 1 and HENVCFG.STCE = 0 when V = 1
    throw trap_virtual_instruction(insn.bits());
  }

  basic_csr_t::verify_permissions(insn, write);

  if (proc->extension_enabled_const(EXT_SSAIA) && proc->extension_enabled('H')) {
    if ((state->csrmap[CSR_HVICTL]->read() & HVICTL_VTI) && state->v && write)
      throw trap_virtual_instruction(insn.bits());
  }
}

virtualized_with_special_permission_csr_t::virtualized_with_special_permission_csr_t(processor_t* const proc, csr_t_p orig, csr_t_p virt):
  virtualized_csr_t(proc, orig, virt) {
}

void virtualized_with_special_permission_csr_t::verify_permissions(insn_t insn, bool write) const {
  orig_csr->verify_permissions(insn, write);
}

scountovf_csr_t::scountovf_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

void scountovf_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (!proc->extension_enabled(EXT_SSCOFPMF))
    throw trap_illegal_instruction(insn.bits());

  if (proc->extension_enabled('H') &&
     (proc->extension_enabled_const(EXT_SMCDELEG) || proc->extension_enabled(EXT_SSCCFG))
  ) {
    if (state->v && (state->menvcfg->read() & MENVCFG_CDE) && !write) {
      throw trap_virtual_instruction(insn.bits());
    }
  }
  csr_t::verify_permissions(insn, write);
}

reg_t scountovf_csr_t::read() const noexcept {
  reg_t val = 0;
  for (reg_t i = 0; i < N_HPMCOUNTERS; ++i) {
    bool of = state->mevent[i]->read() & MHPMEVENT_OF;
    val |= reg_t(of) << (i + FIRST_HPMCOUNTER);
  }

  /* In M-mode, scountovf bit X is always readable. */
  /* In S/HS-mode, scountovf bit X is readable when mcounteren bit X is set, */
  /* and otherwise reads as zero. Similarly, in VS mode, scountovf bit X is readable */
  /* when mcounteren bit X and hcounteren bit X are both set, and otherwise reads as zero. */
  if (state->prv < PRV_M)
    val &= state->mcounteren->read();
  if (state->v)
    val &= state->hcounteren->read();
  return val;
}

bool scountovf_csr_t::unlogged_write(const reg_t UNUSED val) noexcept {
  /* this function is unused */
  return false;
}

// implement class jvt_csr_t
jvt_csr_t::jvt_csr_t(processor_t* const proc, const reg_t addr, const reg_t init):
  masked_csr_t(proc, addr, JVT_BASE, init) {
}

void jvt_csr_t::verify_permissions(insn_t insn, bool write) const {
  masked_csr_t::verify_permissions(insn, write);

  if (!proc->extension_enabled(EXT_ZCMT))
    throw trap_illegal_instruction(insn.bits());

  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & SSTATEEN0_JVT))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & SSTATEEN0_JVT))
      throw trap_virtual_instruction(insn.bits());

    if ((proc->extension_enabled('S') && state->prv < PRV_S) && !(state->sstateen[0]->read() & SSTATEEN0_JVT)) {
      if (state->v)
        throw trap_virtual_instruction(insn.bits());
      else
        throw trap_illegal_instruction(insn.bits());
    }
  }
}

virtualized_indirect_csr_t::virtualized_indirect_csr_t(processor_t* const proc, csr_t_p orig, csr_t_p virt):
  virtualized_csr_t(proc, orig, virt) {
}

void virtualized_indirect_csr_t::verify_permissions(insn_t insn, bool write) const {
  virtualized_csr_t::verify_permissions(insn, write);
  if (state->v)
    virt_csr->verify_permissions(insn, write);
  else
    orig_csr->verify_permissions(insn, write);
}

sscsrind_reg_csr_t::sscsrind_reg_csr_t(processor_t* const proc, const reg_t addr, csr_t_p iselect) :
  csr_t(proc, addr),
  iselect(std::move(iselect)) {
}

void sscsrind_reg_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (csr_priv == PRV_M && state->prv < PRV_M)
    throw trap_illegal_instruction(insn.bits());

  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_CSRIND))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_CSRIND))
      throw trap_virtual_instruction(insn.bits());
  }

  if (state->v && state->prv == PRV_U) {
     throw trap_virtual_instruction(insn.bits());
  }

  // Don't call base verify_permission for VS registers remapped to S-mode
  if (insn.csr() == address)
    csr_t::verify_permissions(insn, write);

  if (proc->extension_enabled(EXT_SMCDELEG)) {
    auto iselect_val = iselect->read();
    if (iselect_val >= SISELECT_SMCDELEG_START && iselect_val <= SISELECT_SMCDELEG_END) {
      if (address >= CSR_VSIREG && address <= CSR_VSIREG6) {
        if (!state->v) {
          // An attempt to access any vsireg* from M or S mode raises an illegal instruction exception.
          throw trap_illegal_instruction(insn.bits());
        } else {
          if (state->prv == PRV_S) {
            // An attempt from VS-mode to access any vsireg raises an illegal instruction
            // exception if menvcfg.CDE = 0, or a virtual instruction exception if menvcfg.CDE = 1
            if ((state->menvcfg->read() & MENVCFG_CDE) != MENVCFG_CDE) {
              throw trap_illegal_instruction(insn.bits());
            } else {
              throw trap_virtual_instruction(insn.bits());
            }
          } else {
            throw trap_virtual_instruction(insn.bits());
          }
        }
      }
      if (address >= CSR_SIREG && address <= CSR_SIREG6) {
        // attempts to access any sireg* when menvcfg.CDE = 0;
        if ((state->menvcfg->read() & MENVCFG_CDE) != MENVCFG_CDE) {
          if (!state->v) {
            throw trap_illegal_instruction(insn.bits());
          } else {
            if (state->prv == PRV_S) {
              // An attempt from VS-mode to access any sireg* causes illegal instruction exception if menvcfg.CDE = 0
              throw trap_illegal_instruction(insn.bits());
            } else {
              throw trap_virtual_instruction(insn.bits());
            }
          }
        } else {
          // menvcfg.CDE = 1;
          if (state->v) {
            // An attempt from VS-mode to access any sireg* causes a virtual instruction exception if menvcfg.CDE = 1
            throw trap_virtual_instruction(insn.bits());
          }
          // counter selected by siselect is not delegated to S-mode (the corresponding bit in mcounteren = 0).
          auto iselect_addr = iselect->read();
          if (iselect_addr >= SISELECT_SMCDELEG_START && iselect_addr <= SISELECT_SMCDELEG_END) {
            reg_t counter_id_offset = iselect_addr - SISELECT_SMCDELEG_START;
            if (!(state->mcounteren->read() & (1U << counter_id_offset))) {
              if (!state->v) {
                throw trap_illegal_instruction(insn.bits());
              } else {
                throw trap_virtual_instruction(insn.bits());
              }
            }
          }
        }
      }
    }
  }

  csr_t_p proxy_csr = get_reg();
  if (proxy_csr == nullptr) {
    // An attempt from VS-mode to access any inaccessible sireg* causes virtual instruction exception when AIA is enabled
    if (proc->extension_enabled_const(EXT_SMAIA)) {
      if (state->prv == PRV_S && state->v) {
        throw trap_virtual_instruction(insn.bits());
      } else {
        throw trap_illegal_instruction(insn.bits());
      }
    } else {
      throw trap_illegal_instruction(insn.bits());
    }
  }
  proxy_csr->verify_permissions(insn, write);
}


reg_t sscsrind_reg_csr_t::read() const noexcept {
  csr_t_p target_csr = get_reg();
  if (target_csr != nullptr) {
    return target_csr->read();
  }
  return 0;
}

bool sscsrind_reg_csr_t::unlogged_write(const reg_t val) noexcept {
  csr_t_p proxy_csr = get_reg();
  if (proxy_csr != nullptr) {
    proxy_csr->write(val);
  }
  return false;
}

// Returns the actual CSR that maps to value in *siselect or nullptr if no mapping exists
csr_t_p sscsrind_reg_csr_t::get_reg() const noexcept {
  auto proxy = ireg_proxy;
  auto isel = iselect->read();
  auto it = proxy.find(isel);
  return it != proxy.end() ? it->second : nullptr;
}

void sscsrind_reg_csr_t::add_ireg_proxy(const reg_t iselect_value, csr_t_p csr) {
  ireg_proxy[iselect_value] = csr;
}

smcntrpmf_csr_t::smcntrpmf_csr_t(processor_t* const proc, const reg_t addr) : basic_csr_t(proc, addr, 0) {
}

reg_t smcntrpmf_csr_t::read_prev() const noexcept {
  reg_t val = prev_val.value_or(read());
  return val;
}

void smcntrpmf_csr_t::reset_prev() noexcept {
  prev_val.reset();
}

bool smcntrpmf_csr_t::unlogged_write(const reg_t val) noexcept {
  prev_val = read();

  const reg_t mask = !proc->extension_enabled_const(EXT_SMCNTRPMF) ? 0 :
    MHPMEVENT_MINH |
    (proc->extension_enabled_const('S') ? MHPMEVENT_SINH : 0) |
    (proc->extension_enabled_const('U') ? MHPMEVENT_UINH : 0) |
    (proc->extension_enabled('H') ? MHPMEVENT_VSINH | MHPMEVENT_VUINH : 0);

  return basic_csr_t::unlogged_write(val & mask);
}

srmcfg_csr_t::srmcfg_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  masked_csr_t(proc, addr, mask, init) {
}

void srmcfg_csr_t::verify_permissions(insn_t insn, bool write UNUSED) const {
  if (!proc->extension_enabled(EXT_SSQOSID))
    throw trap_illegal_instruction(insn.bits());

  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_PRIV114))
      throw trap_illegal_instruction(insn.bits());
  }

  if (state->v)
    throw trap_virtual_instruction(insn.bits());

  masked_csr_t::verify_permissions(insn, write);
}

trigger_masked_csr_t::trigger_masked_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  masked_csr_t(proc, addr, mask, init) {
}

bool trigger_masked_csr_t::unlogged_write(const reg_t val) noexcept {
  proc->get_mmu()->flush_icache_for_triggers();
  return masked_csr_t::unlogged_write(val);
}

context_csr_t::context_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  trigger_masked_csr_t(proc, addr, mask, init) {
}

void context_csr_t::verify_permissions(insn_t insn, bool write UNUSED) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_HCONTEXT))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_SCONTEXT))
      throw trap_virtual_instruction(insn.bits());
  }

  masked_csr_t::verify_permissions(insn, write);
}

hvip_csr_t::hvip_csr_t(processor_t* const proc, const reg_t addr, const reg_t init):
  basic_csr_t(proc, addr, init) {
}

reg_t hvip_csr_t::read() const noexcept {
  return basic_csr_t::read() | (state->mip->read() & MIP_VSSIP); // hvip.VSSIP is an alias of mip.VSSIP
}

bool hvip_csr_t::unlogged_write(const reg_t val) noexcept {
  state->mip->write_with_mask(MIP_VSSIP, val); // hvip.VSSIP is an alias of mip.VSSIP
  return basic_csr_t::unlogged_write(val & (MIP_VSEIP | MIP_VSTIP));
}

ssp_csr_t::ssp_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  masked_csr_t(proc, addr, mask, init) {
}

void ssp_csr_t::verify_permissions(insn_t insn, bool write) const {
  masked_csr_t::verify_permissions(insn, write);
  auto p = proc;
  require_envcfg(SSE);
}

mtval2_csr_t::mtval2_csr_t(processor_t* const proc, const reg_t addr):
  hypervisor_csr_t(proc, addr) {
}

void mtval2_csr_t::verify_permissions(insn_t insn, bool write) const {
  basic_csr_t::verify_permissions(insn, write);
  if (!proc->extension_enabled('H') && !proc->extension_enabled(EXT_SSDBLTRP))
    throw trap_illegal_instruction(insn.bits());
}

hstatus_csr_t::hstatus_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, set_field((reg_t)0, HSTATUS_VSXL, xlen_to_uxl(proc->get_const_xlen()))) {
}

bool hstatus_csr_t::unlogged_write(const reg_t val) noexcept {
  const reg_t mask = (proc->extension_enabled(EXT_SVUKTE) ? HSTATUS_HUKTE  : 0)
    | HSTATUS_VTSR | HSTATUS_VTW
    | (proc->has_mmu() ? HSTATUS_VTVM : 0)
    | (proc->extension_enabled(EXT_SSNPM) ? HSTATUS_HUPMM : 0)
    | (proc->extension_enabled_const(EXT_SSAIA) ? HSTATUS_VGEIN : 0)
    | HSTATUS_HU | HSTATUS_SPVP | HSTATUS_SPV | HSTATUS_GVA;

  const reg_t pmm_reserved = 1; // Reserved value of mseccfg.PMM
  reg_t pmm = get_field(val, HSTATUS_HUPMM);
  const reg_t adjusted_val = set_field(val, HSTATUS_HUPMM, pmm != pmm_reserved ? pmm : 0);

  reg_t new_hstatus = (read() & ~mask) | (adjusted_val & mask);
  if (get_field(new_hstatus, HSTATUS_HUPMM) != get_field(read(), HSTATUS_HUPMM))
    proc->get_mmu()->flush_tlb();

  // VGEIN is WLRL
  if (proc->extension_enabled_const(EXT_SSAIA)) {
    reg_t old_vgein = get_field(read(), HSTATUS_VGEIN);
    reg_t new_vgein = get_field((reg_t)val, HSTATUS_VGEIN);
    if (new_vgein && !proc->imsic->vgein_valid(new_vgein)) {
      new_vgein = old_vgein;
    }
    new_hstatus = set_field(new_hstatus, HSTATUS_VGEIN, new_vgein);
    // update_mip() needs the new VGEIN, so hstatus must be updated first
    bool ret =  basic_csr_t::unlogged_write(new_hstatus);
    // if vgein = 0, no guest interrupt file drives VSEIP (HS controls it through hvip);
    // otherwise the selected IMSIC guest file controls it
    if (new_vgein != old_vgein) {
      if (new_vgein)
        proc->imsic->vs[new_vgein]->update_mip();
      else
        state->mip->backdoor_write_with_mask(MIP_VSEIP, 0);
    }
    return ret;
  }
  return basic_csr_t::unlogged_write(new_hstatus);
}

scntinhibit_csr_t::scntinhibit_csr_t(processor_t* const proc, const reg_t addr, csr_t_p mcountinhibit):
  basic_csr_t(proc, addr, mcountinhibit->read()) {
}

void scntinhibit_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (insn.csr() == address) {
    csr_t::verify_permissions(insn, write);
  }

  if ((state->menvcfg->read() & MENVCFG_CDE) != MENVCFG_CDE) {
    throw trap_illegal_instruction(insn.bits());
  }
}

bool scntinhibit_csr_t::unlogged_write(const reg_t val) noexcept {
  state->mcountinhibit->write(state->mcounteren->read() & val);
  return true;
}

reg_t scntinhibit_csr_t::read() const noexcept {
  return state->mcounteren->read() & state->mcountinhibit->read();
}

mtopi_csr_t::mtopi_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

reg_t mtopi_csr_t::read() const noexcept {
  reg_t enabled_interrupts = state->mip->read() & state->mie->read() & ~state->mideleg->read();
  if (!enabled_interrupts)
    return 0; // no enabled pending interrupt to M-mode

  reg_t selected_interrupt = proc->select_an_interrupt_with_default_priority(enabled_interrupts);
  reg_t identity = ctz(selected_interrupt);
  return set_field((reg_t)1, MTOPI_IID, identity); // IPRIO always 1 if iprio array is RO0
}

bool mtopi_csr_t::unlogged_write(const reg_t UNUSED val) noexcept {
  return false;
}

mvip_csr_t::mvip_csr_t(processor_t* const proc, const reg_t addr, const reg_t init):
  basic_csr_t(proc, addr, init) {
}

reg_t mvip_csr_t::read() const noexcept {
  const reg_t val = basic_csr_t::read();
  const reg_t mvien = state->mvien->read();
  const reg_t mip = state->mip->read();
  const reg_t menvcfg = state->menvcfg->read();
  return 0
    | (val & MIP_SEIP)
    | ((menvcfg & MENVCFG_STCE) ? 0 : (mip & MIP_STIP))
    | (((mvien & MIP_SSIP) ? val : mip) & MIP_SSIP)
    ;
}

bool mvip_csr_t::unlogged_write(const reg_t val) noexcept {
  if (!(state->menvcfg->read() & MENVCFG_STCE))
    state->mip->write_with_mask(MIP_STIP, val); // mvip.STIP is an alias of mip.STIP when mip.STIP is writable
  if (!(state->mvien->read() & MIP_SSIP))
    state->mip->write_with_mask(MIP_SSIP, val); // mvip.SSIP is an alias of mip.SSIP when mvien.SSIP=0

  const reg_t new_val = (val & MIP_SEIP) | (((state->mvien->read() & MIP_SSIP) ? val : basic_csr_t::read()) & MIP_SSIP);
  return basic_csr_t::unlogged_write(new_val);
}

void mvip_csr_t::write_with_mask(const reg_t mask, const reg_t val) noexcept {
  basic_csr_t::unlogged_write((basic_csr_t::read() & ~mask) | (val & mask));
  log_write();
}

nonvirtual_stopi_csr_t::nonvirtual_stopi_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

void nonvirtual_stopi_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_AIA))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_AIA))
      throw trap_virtual_instruction(insn.bits());
  }

  csr_t::verify_permissions(insn, write);
}

reg_t nonvirtual_stopi_csr_t::read() const noexcept {
  reg_t enabled_interrupts = state->nonvirtual_sip->read() & state->nonvirtual_sie->read();
  // include hypervisor interrupts for HS stopi
  enabled_interrupts |= state->hip->read() & state->hie->read();
  // mask out delegated interrupts
  enabled_interrupts &= ~state->hideleg->read();
  if (!enabled_interrupts)
    return 0; // no enabled pending interrupt to S-mode

  reg_t selected_interrupt = proc->select_an_interrupt_with_default_priority(enabled_interrupts);
  reg_t identity = ctz(selected_interrupt);
  return set_field((reg_t)1, MTOPI_IID, identity); // IPRIO always 1 if iprio array is RO0
}

bool nonvirtual_stopi_csr_t::unlogged_write(const reg_t UNUSED val) noexcept {
  return false;
}

inaccessible_csr_t::inaccessible_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

void inaccessible_csr_t::verify_permissions(insn_t insn, bool UNUSED write) const {
  if (state->v)
    throw trap_virtual_instruction(insn.bits());
  else
    throw trap_illegal_instruction(insn.bits());
}

vstopi_csr_t::vstopi_csr_t(processor_t* const proc, const reg_t addr):
  csr_t(proc, addr) {
}

void vstopi_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_AIA))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_AIA))
      throw trap_virtual_instruction(insn.bits());
  }

  csr_t::verify_permissions(insn, write);
}

reg_t vstopi_csr_t::read() const noexcept {
  reg_t hvictl = state->hvictl->read();
  bool vti = hvictl & HVICTL_VTI;
  reg_t iid = get_field(hvictl, HVICTL_IID);
  bool dpr = hvictl & HVICTL_DPR;
  bool ipriom = hvictl & HVICTL_IPRIOM;
  reg_t iprio = get_field(hvictl, HVICTL_IPRIO);

  reg_t enabled_interrupts = state->mip->read() & state->mie->read() & state->hideleg->read();
  enabled_interrupts >>= 1; // VSSIP -> SSIP, etc
  reg_t vgein = get_field(state->hstatus->read(), HSTATUS_VGEIN);
  reg_t virtual_sei_priority = (vgein == 0 && iid == IRQ_S_EXT && iprio != 0) ? iprio : 255; // vstopi.IPRIO is 255 for priority number 256

  reg_t identity, priority;
  if (vti) {
    if (!(enabled_interrupts & MIP_SEIP) && iid == IRQ_S_EXT)
      return 0;

    identity = ((enabled_interrupts & MIP_SEIP) && (iid == IRQ_S_EXT || dpr)) ? IRQ_S_EXT : iid;
    priority = (identity == IRQ_S_EXT) ? virtual_sei_priority : ((iprio != 0 || !dpr) ? iprio : 255);
  } else {
    if (!enabled_interrupts)
      return 0; // no enabled pending interrupt to VS-mode

    reg_t selected_interrupt = proc->select_an_interrupt_with_default_priority(enabled_interrupts);
    identity = ctz(selected_interrupt);
    priority = (identity == IRQ_S_EXT) ? virtual_sei_priority : 255; // vstopi.IPRIO is 255 for interrupt with default priority lower than VSEI
  }
  return set_field((reg_t)(ipriom ? priority : 1), MTOPI_IID, identity);
}

bool vstopi_csr_t::unlogged_write(const reg_t UNUSED val) noexcept {
  return false;
}

siselect_csr_t::siselect_csr_t(processor_t* const proc, const reg_t addr, const reg_t init):
  basic_csr_t(proc, addr, init) {
}

void siselect_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_CSRIND))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_CSRIND))
      throw trap_virtual_instruction(insn.bits());
  }

  basic_csr_t::verify_permissions(insn, write);
}

aia_csr_t::aia_csr_t(processor_t* const proc, const reg_t addr, const reg_t mask, const reg_t init):
  masked_csr_t(proc, addr, mask, init) {
}

void aia_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_AIA))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_AIA))
      throw trap_virtual_instruction(insn.bits());
  }

  basic_csr_t::verify_permissions(insn, write);
}

hgeip_csr_t::hgeip_csr_t(processor_t* const proc, const reg_t addr) : csr_t(proc, addr) {
}

reg_t hgeip_csr_t::read() const noexcept {
  // scan through all VGEINs
  reg_t v = 0;
  for (auto &i: proc->imsic->vs) {
    if (i.second->delivery() && i.second->topei())
      v |= reg_t(1) << i.first;
  }
  return v;
}

bool hgeip_csr_t::unlogged_write(const reg_t UNUSED val) noexcept {
  // read-only register
  return false;
}

hgeie_csr_t::hgeie_csr_t(processor_t* const proc, const reg_t addr, const reg_t geilen) : masked_csr_t(proc, addr, ((reg_t(1) << geilen) - 1) << 1, 0) {
}

bool hgeie_csr_t::unlogged_write(const reg_t val) noexcept {
  bool sgeip = val & proc->get_state()->hgeip->read();
  // update mip.SGEIP if the hypervisor traps guest SEIP to itself
  state->mip->backdoor_write_with_mask(MIP_SGEIP, sgeip ? MIP_SGEIP : 0);
  return masked_csr_t::unlogged_write(val);
}

aia_ireg_proxy_csr_t::aia_ireg_proxy_csr_t(processor_t* const proc, const reg_t addr, csr_t_p iselect) : csr_t(proc, addr), iselect(std::move(iselect)), vs(false), ireg_map(nullptr) {
  switch (address) {
    case CSR_MIREG: case CSR_SIREG:
      ireg_map = proc->imsic->register_iprio(proc, address);
      break;
    case CSR_VSIREG:
      // Virtualized ireg (vsireg) does not have a ireg_map because it changes based on hstatus.vgein
      vs = true;
      break;
    default:
      // Unexpected *ireg address
      assert(false);
  }
}

csr_t_p aia_ireg_proxy_csr_t::get_reg() const noexcept {
  reg_t reg = iselect->read();
  if (vs) {
    // vsireg - look up by vgein
    reg_t vgein = get_field(state->hstatus->read(), HSTATUS_VGEIN);
    return vgein ? proc->imsic->get_vs_reg(vgein, reg) : nullptr;
  }
  // !vsireg
  return ireg_map->count(reg) ? (*ireg_map)[reg] : nullptr;
}

reg_t aia_ireg_proxy_csr_t::read() const noexcept {
  csr_t_p reg = get_reg();
  return reg ? reg->read() : 0;
}

void aia_ireg_proxy_csr_t::verify_permissions(insn_t insn, bool write) const {
  reg_t isel = iselect->read();
  // skip verfy_permissions chaining on a VS reg because the address is remapped
  if (!vs) {
    // If the hart has an IMSIC, then when bit 9 of mvien is one, attempts from S-mode to explicitly
    // access the supervisor-level interrupt file raise an illegal instruction exception.
    if (state->prv < PRV_M && (state->mvien->read() & MIP_SEIP) && isel >= SISELECT_IMSIC && isel <= SISELECT_IMSIC_TOP)
      throw trap_illegal_instruction(insn.bits());
    csr_t::verify_permissions(insn, write);
  }
  if (get_reg() == nullptr) {
    if (state->v)
      throw trap_virtual_instruction(insn.bits());
    else
      throw trap_illegal_instruction(insn.bits());
  }
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    // if iselect is iprio and mSTATEEN_AIA not set
    if (state->prv < PRV_M && isel >= SISELECT_IPRIO && isel <= SISELECT_IPRIO_TOP && !(state->mstateen[0]->read() & MSTATEEN0_AIA))
      throw trap_illegal_instruction(insn.bits());
    // if iselect >= IMSIC and xSTATEEN_IMSIC not set
    if (state->prv < PRV_M && isel >= SISELECT_IMSIC && isel <= SISELECT_IMSIC_TOP && !(state->mstateen[0]->read() & MSTATEEN0_IMSIC))
      throw trap_illegal_instruction(insn.bits());
    if (state->v && isel >= VSISELECT_IMSIC && isel <= VSISELECT_IMSIC_TOP && !(state->hstateen[0]->read() & HSTATEEN0_IMSIC))
      throw trap_virtual_instruction(insn.bits());
  }
  // if VS & invalid VGEIN
  if (vs && !get_reg()) {
    if (state->v)
      throw trap_virtual_instruction(insn.bits());
    else
      throw trap_illegal_instruction(insn.bits());
  }
}

bool aia_ireg_proxy_csr_t::unlogged_write(const reg_t val) noexcept {
  csr_t_p reg = get_reg();
  if (!reg)
    return false;
  reg->write(val);
  return true;
}

csrmap_t_p aia_ireg_proxy_csr_t::get_regmap(reg_t vgein) {
  if (!vs)
    return ireg_map;
  return proc->imsic->get_vs_regmap(vgein ? vgein : get_field(state->hstatus->read(), HSTATUS_VGEIN));
}

topei_csr_t::topei_csr_t(processor_t* const proc, const reg_t addr, imsic_file_t_p const imsic) : csr_t(proc, addr), imsic(imsic) {
}

imsic_file_t_p topei_csr_t::get_imsic() const noexcept {
  // non-virtualized registers have pointers to IMSIC
  if (imsic)
    return imsic;

  // Virtualized IMSIC depends on hstatus.vgein
  reg_t vgein = get_field(state->hstatus->read(), HSTATUS_VGEIN);
  if (!vgein || !proc->imsic->vgein_valid(vgein))
    return nullptr;
  return proc->imsic->vs[vgein];
}

reg_t topei_csr_t::read() const noexcept {
  imsic_file_t_p p = get_imsic();
  if (!p)
    return 0;

  reg_t iid = p->topei();
  reg_t v = 0;
  v = set_field(v, IMSIC_TOPI_IPRIO, iid);
  v = set_field(v, IMSIC_TOPI_IID, iid);
  return v;
}

bool topei_csr_t::unlogged_write(const reg_t UNUSED val) noexcept {
  imsic_file_t_p p = get_imsic();
  if (!p)
    return false;
  p->claimei(p->topei());
  return true;
}

// Whether hstatus.VGEIN names an implemented guest interrupt file.
static bool hstatus_vgein_valid(const state_t* state, const processor_t* proc) {
  reg_t vgein = get_field(state->hstatus->read(), HSTATUS_VGEIN);
  return vgein && proc->imsic->vgein_valid(vgein);
}

void nonvirtual_stopei_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_IMSIC))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_IMSIC))
      throw trap_virtual_instruction(insn.bits());
  }

  // If the hart has an IMSIC, then when bit 9 of mvien is one, attempts from S-mode to explicitly
  // access the supervisor-level interrupt file raise an illegal instruction exception.
  // From VS-mode, stopei is really vstopei, a guest interrupt file, which mvien does not affect.
  if (state->prv < PRV_M && !state->v && (state->mvien->read() & MIP_SEIP))
    throw trap_illegal_instruction(insn.bits());

  csr_t::verify_permissions(insn, write);

  // From VS-mode, stopei is really vstopei, so VGEIN must be valid
  if (state->v && !hstatus_vgein_valid(state, proc))
    throw trap_virtual_instruction(insn.bits());
}

void vstopei_csr_t::verify_permissions(insn_t insn, bool write) const {
  if (proc->extension_enabled(EXT_SMSTATEEN)) {
    if ((state->prv < PRV_M) && !(state->mstateen[0]->read() & MSTATEEN0_IMSIC))
      throw trap_illegal_instruction(insn.bits());

    if (state->v && !(state->hstateen[0]->read() & HSTATEEN0_IMSIC))
      throw trap_virtual_instruction(insn.bits());
  }

  csr_t::verify_permissions(insn, write);

  // VGEIN must be valid
  if (!hstatus_vgein_valid(state, proc)) {
    if (state->v)
      throw trap_virtual_instruction(insn.bits());
    else
      throw trap_illegal_instruction(insn.bits());
  }
}

// RISC-V Worlds (World-ID) CSRs

mwid_csr_t::mwid_csr_t(processor_t* const proc, const reg_t addr):
  basic_csr_t(proc, addr, (proc->get_cfg().pmwid & proc->wid_field_mask()) |
                          (proc->get_cfg().pmwid_locked ? proc->mwid_lock_bit() : 0)) {
}

bool mwid_csr_t::is_locked() const noexcept {
  return read() & proc->mwid_lock_bit();
}

reg_t mwid_csr_t::get_wid() const noexcept {
  return read() & proc->wid_field_mask();
}

bool mwid_csr_t::unlogged_write(const reg_t val) noexcept {
  // "Once the mwid CSR is locked (by setting L to 1), any attempt to
  // write to the CSR is ignored."
  if (is_locked())
    return false;
  // The WID field is WARL and the remaining bits are reserved
  // (read-only zero); the lock bit is sticky.
  const reg_t new_val = (val & proc->wid_field_mask()) | (val & proc->mwid_lock_bit());
  // The WID of M-mode may have changed, so cached translations (which
  // have already passed the WID authorization check) must be dropped.
  proc->get_mmu()->flush_tlb();
  return basic_csr_t::unlogged_write(new_val);
}

lower_wid_csr_t::lower_wid_csr_t(processor_t* const proc, const reg_t addr):
  masked_csr_t(proc, addr, proc->wid_field_mask(), 0) {
}

bool lower_wid_csr_t::unlogged_write(const reg_t val) noexcept {
  // "A simple implementation can flush address-translation caches on
  // any mlwid write."  Flushing is also required to re-run the WID
  // authorization check on the next access from a lower privilege mode.
  proc->get_mmu()->flush_tlb();
  return masked_csr_t::unlogged_write(val);
}

slwid_csr_t::slwid_csr_t(processor_t* const proc, const reg_t addr):
  lower_wid_csr_t(proc, addr) {
}

void slwid_csr_t::verify_permissions(insn_t insn, bool write) const {
  lower_wid_csr_t::verify_permissions(insn, write);
  // "If mwiddeleg is zero, the Sswid extension is disabled, in which case
  // any accesses to the slwid CSR raise an illegal instruction exception."
  if (state->mwiddeleg->read() == 0)
    throw trap_illegal_instruction(insn.bits());
  // "The Sswid extension is not available to a guest OS."
  if (state->v)
    throw trap_virtual_instruction(insn.bits());
}

mlwidlist_csr_t::mlwidlist_csr_t(processor_t* const proc, const reg_t addr):
  masked_csr_t(proc, addr, proc->pmlwidlist(), proc->pmlwidlist()) {
}

bool mlwidlist_csr_t::unlogged_write(const reg_t val) noexcept {
  // "The mlwidlist CSR is locked (read-only) whenever mwid is locked."
  if (state->mwid->is_locked())
    return false;
  const bool success = masked_csr_t::unlogged_write(val);
  // "if mlwidlist is updated, any WIDs that are de-authorized (set to
  // zero) will be implicitly de-authorized in mwiddeleg also."
  if (success && state->mwiddeleg)
    state->mwiddeleg->write(state->mwiddeleg->read() & read());
  proc->get_mmu()->flush_tlb();
  return success;
}

mwiddeleg_csr_t::mwiddeleg_csr_t(processor_t* const proc, const reg_t addr):
  masked_csr_t(proc, addr, proc->pmwiddeleg() & proc->pmlwidlist(), 0) {
}

bool mwiddeleg_csr_t::unlogged_write(const reg_t val) noexcept {
  // "mwiddeleg is always a subset of mlwidlist (if Smlwidlist is enabled)
  // and pmlwidlist (if implemented by the platform)."  The latter, and the
  // platform-specific set of delegatable WIDs, are handled by the mask.
  const reg_t mlwidlist = state->mlwidlist ? state->mlwidlist->read() : ~reg_t(0);
  // "A simple implementation can flush address-translation caches on any
  // write to mwiddeleg or slwid."
  proc->get_mmu()->flush_tlb();
  return masked_csr_t::unlogged_write(val & mlwidlist);
}
