// See LICENSE for license details.
#ifndef _RISCV_PROCESSOR_H
#define _RISCV_PROCESSOR_H

#include "decode.h"
#include "trap.h"
#include "abstract_device.h"
#include <string>
#include <vector>
#include <unordered_map>
#include <map>
#include <cassert>
#include "debug_rom_defines.h"
#include "entropy_source.h"
#include "csrs.h"
#include "isa_parser.h"
#include "triggers.h"
#include "../fesvr/memif.h"
#include "vector_unit.h"
#include "imsic.h"

#define FIRST_HPMCOUNTER 3
#define N_HPMCOUNTERS 29

#define MHPMEVENT_EVENT 0x00FFFFFFFFFFFFFFULL
#define HPM_EVENT_SLT_X0 1

class processor_t;
class mmu_t;
typedef reg_t (*insn_func_t)(processor_t*, insn_t, reg_t);
class simif_t;
class trap_t;
class extension_t;
class disassembler_t;

reg_t illegal_instruction(processor_t* p, insn_t insn, reg_t pc);

struct insn_desc_t
{
  insn_bits_t match;
  insn_bits_t mask;
  insn_func_t fast_rv32i;
  insn_func_t fast_rv64i;
  insn_func_t fast_rv32e;
  insn_func_t fast_rv64e;
  insn_func_t logged_rv32i;
  insn_func_t logged_rv64i;
  insn_func_t logged_rv32e;
  insn_func_t logged_rv64e;

  insn_func_t func(int xlen, bool rve, bool logged) const
  {
    if (logged)
      if (rve)
        return xlen == 64 ? logged_rv64e : logged_rv32e;
      else
        return xlen == 64 ? logged_rv64i : logged_rv32i;
    else
      if (rve)
        return xlen == 64 ? fast_rv64e : fast_rv32e;
      else
        return xlen == 64 ? fast_rv64i : fast_rv32i;
  }

  static const insn_desc_t illegal_instruction;
};

struct opcode_map_entry_t
{
  insn_bits_t match;
  insn_bits_t mask;
  insn_func_t func;
};

// regnum, data
typedef std::map<reg_t, freg_t> commit_log_reg_t;

// addr, value, size
typedef std::vector<std::tuple<reg_t, uint64_t, uint8_t>> commit_log_mem_t;

// architectural state of a RISC-V hart
struct state_t
{
  void add_ireg_proxy(sscsrind_reg_csr_t_p ireg, aia_ireg_proxy_csr_t_p aia_proxy);
  void reset(processor_t* const proc, reg_t max_isa);
  void add_csr(reg_t addr, const csr_t_p& csr);

  reg_t pc;
  regfile_t<reg_t, NXPR, true> XPR;
  regfile_t<freg_t, NFPR, false> FPR;

  // control and status registers
  std::unordered_map<reg_t, csr_t_p> csrmap;
  reg_t prv;    // TODO: Can this be an enum instead?
  reg_t prev_prv;
  bool prv_changed;
  bool v_changed;
  bool v;
  bool prev_v;
  bool in_wfi;
  misa_csr_t_p misa;
  mstatus_csr_t_p mstatus;
  csr_t_p mstatush;
  csr_t_p mepc;
  csr_t_p mtval;
  csr_t_p mtvec;
  csr_t_p mcause;
  smcntrpmf_csr_t_p minstretcfg;
  smcntrpmf_csr_t_p mcyclecfg;
  wide_counter_csr_t_p minstret;
  wide_counter_csr_t_p mcycle;
  mie_csr_t_p mie;
  mip_csr_t_p mip;
  csr_t_p nonvirtual_sip;
  csr_t_p nonvirtual_sie;
  csr_t_p medeleg;
  csr_t_p mideleg;
  csr_t_p mcounteren;
  csr_t_p mcountinhibit;
  csr_t_p mevent[N_HPMCOUNTERS];
  hpmcounter_csr_t_p mhpmcounter[N_HPMCOUNTERS];  // null without Zihpm
  mnstatus_csr_t_p mnstatus;
  csr_t_p mnepc;
  csr_t_p mncause;
  csr_t_p scounteren;
  csr_t_p sepc;
  csr_t_p stval;
  csr_t_p stvec;
  virtualized_csr_t_p satp;
  csr_t_p scause;
  csr_t_p scountinhibit;

  // When taking a trap into HS-mode, we must access the nonvirtualized HS-mode CSRs directly:
  csr_t_p nonvirtual_stvec;
  csr_t_p nonvirtual_scause;
  csr_t_p nonvirtual_sepc;
  csr_t_p nonvirtual_stval;
  sstatus_proxy_csr_t_p nonvirtual_sstatus;

  csr_t_p mtval2;
  csr_t_p mtinst;
  csr_t_p hstatus;
  csr_t_p hideleg;
  csr_t_p hedeleg;
  csr_t_p hcounteren;
  csr_t_p htval;
  csr_t_p htinst;
  csr_t_p hgatp;
  csr_t_p hgeie;
  csr_t_p hgeip;
  csr_t_p hip;
  csr_t_p hie;
  hvip_csr_t_p hvip;
  sstatus_csr_t_p sstatus;
  vsstatus_csr_t_p vsstatus;
  csr_t_p vstvec;
  csr_t_p vsepc;
  csr_t_p vscause;
  csr_t_p vstval;
  csr_t_p vsatp;

  csr_t_p dpc;
  dcsr_csr_t_p dcsr;
  csr_t_p tselect;
  csr_t_p tdata2;
  csr_t_p tcontrol;
  csr_t_p scontext;
  csr_t_p mcontext;

  csr_t_p jvt;

  bool debug_mode;

  mseccfg_csr_t_p mseccfg;
  csr_t_p mseccfgh;

  static const int max_pmp = 64;
  csr_t_p mpmpdeleg;
  base_pmpaddr_csr_t_p pmpaddr[max_pmp];
  csr_t_p spmpen;

  // RISC-V Worlds (World-ID) CSRs
  mwid_csr_t_p mwid;
  csr_t_p mlwid;
  csr_t_p mlwidlist;
  csr_t_p mwiddeleg;
  csr_t_p slwid;

  float_csr_t_p fflags;
  float_csr_t_p frm;

  csr_t_p vxsat;

  csr_t_p menvcfg;
  csr_t_p senvcfg;
  csr_t_p henvcfg;

  csr_t_p mstateen[4];
  csr_t_p sstateen[4];
  csr_t_p hstateen[4];

  csr_t_p htimedelta;
  time_counter_csr_t_p time;
  csr_t_p time_proxy;

  csr_t_p stimecmp;
  csr_t_p vstimecmp;

  csr_t_p ssp;

  sscsrind_reg_csr_t_p mireg[6];
  sscsrind_reg_csr_t_p vsireg[6];
  sscsrind_reg_csr_t_p nonvirtual_sireg[6];

  csr_t_p mvien;
  mvip_csr_t_p mvip;
  csr_t_p hvictl;
  csr_t_p vstopi;

  bool serialized; // whether timer CSRs are in a well-defined state

  // When true, execute a single instruction and then enter debug mode.  This
  // can only be set by executing dret.
  enum {
      STEP_NONE,
      STEP_STEPPING,
      STEP_STEPPED
  } single_step;

  commit_log_reg_t log_reg_write;
  commit_log_mem_t log_mem_read;
  commit_log_mem_t log_mem_write;
  reg_t last_inst_priv;
  int last_inst_xlen;
  int last_inst_flen;

  elp_t elp;

  bool critical_error;

 private:
  void csr_init(processor_t* const proc, reg_t max_isa);
};

// this class represents one processor in a RISC-V machine.
class processor_t : public abstract_device_t
{
public:
  processor_t(const char* isa_str, const char* priv_str,
              const cfg_t* cfg,
              simif_t* sim, uint32_t id, bool halt_on_reset,
              FILE *log_file, std::ostream& sout_); // because of command line option --log and -s we need both
  ~processor_t() override;

  const isa_parser_t &get_isa() const & { return isa; }
  const cfg_t &get_cfg() const & { return *cfg; }

  void set_debug(bool value);
  void set_histogram(bool value);
  void enable_log_commits();
  bool get_log_commits_enabled() const { return log_commits_enabled; }
  void reset();
  void count_hpm_event(reg_t event); // count event in each mhpmcounter that selects it
  void step(size_t n); // run for n cycles
  void put_csr(int which, reg_t val);
  uint32_t get_id() const { return id; }
  reg_t get_csr(int which, insn_t insn, bool write, bool peek = 0);
  reg_t get_csr(int which) { return get_csr(which, insn_t(0), false, true); }
  reg_t get_csr_for_write(int which);
  mmu_t* get_mmu() { return mmu; }
  state_t* get_state() { return &state; }
  unsigned get_xlen() const { return xlen; }
  unsigned paddr_bits() { return isa.get_max_xlen() == 64 ? 56 : 34; }
  unsigned get_const_xlen() const {
    // Any code that assumes a const xlen should use this method to
    // document that assumption. If Spike ever changes to allow
    // variable xlen, this method should be removed.
    return xlen;
  }
  unsigned get_flen() const {
    return extension_enabled('Q') ? 128 :
           extension_enabled('D') ? 64 :
           extension_enabled('F') ? 32 : 0;
  }
  extension_t* get_extension();
  extension_t* get_extension(const char* name);
  bool any_custom_extensions() const {
    return !custom_extensions.empty();
  }
  bool any_vector_extensions() const {
    return VU.VLEN > 0;
  }
  bool extension_enabled(unsigned char ext) const {
    return extension_enabled(isa_extension_t(ext));
  }
  bool extension_enabled(isa_extension_t ext) const {
    if (ext >= 'A' && ext <= 'Z')
      return state.misa->extension_enabled(ext);
    else
      return extension_enable_table[ext];
  }
  // Is this extension enabled? and abort if this extension can
  // possibly be disabled dynamically. Useful for documenting
  // assumptions about writable misa bits.
  bool extension_enabled_const(unsigned char ext) const {
    return extension_enabled_const(isa_extension_t(ext));
  }
  bool extension_enabled_const(isa_extension_t ext) const {
    if (ext >= 'A' && ext <= 'Z') {
      return state.misa->extension_enabled_const(ext);
    } else {
      assert(!extension_dynamic[ext]);
      extension_assumed_const[ext] = true;
      return extension_enabled(ext);
    }
  }
  void set_extension_enable(unsigned char ext, bool enable) {
    assert(!extension_assumed_const[ext]);
    extension_dynamic[ext] = true;
    extension_enable_table[ext] = enable && isa.extension_enabled(ext);
  }
  void set_impl(uint8_t impl, bool val) { impl_table[impl] = val; }
  bool has_mmu() const { return max_vaddr_bits != 0; }
  unsigned get_max_vaddr_bits() const { return max_vaddr_bits; }
  void set_max_vaddr_bits(unsigned);
  bool supports_impl(uint8_t impl) const {
    return impl_table[impl];
  }
  unsigned ilen() const {
    return ibytes * 8;
  }
  unsigned ialign() const {
    return extension_enabled(EXT_ZCA) ? 16 : 32;
  }
  unsigned insn_length(insn_bits_t b) const {
    const auto length_a16 = INSN_LENGTH(b);
    const auto length = length_a16 + (ialign() == 32 ? (length_a16 & 2) : 0);
    return std::min(ibytes, length);
  }
  reg_t pc_alignment_mask() const {
    return ~(reg_t)(ialign() == 16 ? 0 : 2);
  }
  void set_vxsat() {
    state.vxsat->write(1);
  }
  reg_t throw_instruction_address_misaligned(reg_t pc);
  reg_t legalize_privilege(reg_t);
  void set_privilege(reg_t, bool);
  const char* get_privilege_string() const;
  void update_histogram(reg_t pc);
  const disassembler_t* get_disassembler() { return disassembler; }

  FILE *get_log_file() { return log_file; }

  void register_base_insn(insn_desc_t insn) {
    register_insn(insn, instructions);
  }
  void register_custom_insn(insn_desc_t insn) {
    register_insn(insn, custom_instructions);
  }
  void register_extension(extension_t*);
  void build_opcode_map();

  // MMIO slave interface
  bool load(reg_t addr, size_t len, uint8_t* bytes) override;
  bool store(reg_t addr, size_t len, const uint8_t* bytes) override;
  reg_t size() override;

  // When true, display disassembly of each instruction that's executed.
  bool debug;
  // When true, take the slow simulation path.
  bool slow_path() const;
  bool halted() const { return state.debug_mode; }
  enum {
    HR_NONE,    /* Halt request is inactive. */
    HR_REGULAR, /* Regular halt request/debug interrupt. */
    HR_GROUP    /* Halt requested due to halt group. */
  } halt_request;

  void trigger_updated(const std::vector<triggers::trigger_t *> &triggers);

  void set_pmp_num(reg_t pmp_num);
  void set_pmp_granularity(reg_t pmp_granularity);
  void set_spmp_addr_entry();

  const char* get_symbol(uint64_t addr);

  void clear_waiting_for_interrupt() { state.in_wfi = false; };
  bool is_waiting_for_interrupt() const { return state.in_wfi; };

  void check_if_lpad_required();
  reg_t set_lpad_expected(reg_t pc);

  reg_t select_an_interrupt_with_default_priority(reg_t enabled_interrupts) const;

private:
  const isa_parser_t isa;
  const cfg_t * const cfg;

  simif_t* sim;
  mmu_t* mmu; // main memory is always accessed via the mmu
  std::unordered_map<std::string, extension_t*> custom_extensions;
  disassembler_t* disassembler;
  state_t state;
  uint32_t id;
  unsigned xlen;
  unsigned ibytes;
  unsigned max_vaddr_bits;
  bool histogram_enabled;
  bool log_commits_enabled;
  FILE *log_file;
  std::ostream sout_; // needed for socket command interface -s, also used for -d and -l, but not for --log
  bool halt_on_reset;
  bool check_triggers_icount;
  std::vector<bool> impl_table;

  // Note: does not include single-letter extensions in misa
  std::bitset<NUM_ISA_EXTENSIONS> extension_enable_table;
  std::bitset<NUM_ISA_EXTENSIONS> extension_dynamic;
  mutable std::bitset<NUM_ISA_EXTENSIONS> extension_assumed_const;

  std::vector<opcode_map_entry_t> opcode_map[128];
  std::vector<insn_desc_t> instructions;
  std::vector<insn_desc_t> custom_instructions;
  std::unordered_map<reg_t,uint64_t> pc_histogram;

  void take_pending_interrupt() { take_interrupt(state.mip->read() & state.mie->read()); }
  void take_interrupt(reg_t mask); // take first enabled interrupt in mask
  void take_trap(trap_t& t, reg_t epc); // take an exception
  void take_trigger_action(triggers::action_t action, reg_t breakpoint_tval, reg_t epc, bool virt);
  void disasm(insn_t insn); // disassemble and print an instruction
  void register_insn(insn_desc_t, std::vector<insn_desc_t>& pool);

  void enter_debug_mode(uint8_t cause, uint8_t ext_cause);
  void enter_critical_error_state();

  void debug_output_log(std::stringstream *s); // either output to interactive user or write to log file

  friend class mmu_t;
  friend class clint_t;
  friend class plic_t;
  friend class extension_t;

  void parse_priv_string(const char*);
  void register_base_instructions();
  insn_func_t decode_insn(insn_t insn);

  // Track repeated executions for processor_t::disasm()
  uint64_t last_pc, last_bits, executions;
public:
  entropy_source es; // Crypto ISE Entropy source.

  reg_t n_pmp;
  reg_t lg_pmp_granularity;
  reg_t pmp_tor_mask() { return -(reg_t(1) << (lg_pmp_granularity - PMP_SHIFT)); }

  // RISC-V Worlds (World-ID) support.
  // Bit vector with a bit set for each of the NWorlds WIDs.
  reg_t worlds_mask() const { return cfg->nworlds >= 8 * sizeof(reg_t) ? ~reg_t(0) : (reg_t(1) << cfg->nworlds) - 1; }
  // Mask of the ceil(log2(NWorlds))-bit WID field of mwid/mlwid/slwid.
  reg_t wid_field_mask() const;
  reg_t mwid_lock_bit() const { return reg_t(1) << (isa.get_max_xlen() - 1); }
  reg_t pmwidlist() const { return cfg->pmwidlist & worlds_mask(); }
  reg_t pmlwidlist() const { return cfg->pmlwidlist & worlds_mask(); }
  reg_t pmwiddeleg() const { return cfg->pmwiddeleg & worlds_mask(); }
  // The WID associated with memory accesses made at the given effective
  // privilege mode, and whether that WID is authorized.
  reg_t get_wid(reg_t priv, bool virt) const;
  bool wid_authorized(reg_t priv, bool virt) const;
  // Raise a software-check exception (illegal world fault) if the WID of
  // accesses at the given effective privilege mode is not authorized.
  void check_wid_authorized(reg_t priv, bool virt) const;

  vectorUnit_t VU;
  triggers::module_t TM;

  unsigned geilen;
  imsic_t_p imsic;
};

#endif
