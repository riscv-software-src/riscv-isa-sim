// See LICENSE for license details.

#include "disasm.h"
#include "decode_macros.h"
#include "platform.h"
#include <cassert>
#include <string>
#include <vector>
#include <cstdarg>
#include <sstream>
#include <cstdlib>
// For std::reverse:
#include <algorithm>

#ifdef __GNUC__
# pragma GCC diagnostic ignored "-Wunused-variable"
#endif

// Indicates that the next arg (only) is optional.
// If the result of converting the next arg to a string is ""
// then it will not be printed.
static const arg_t* opt = nullptr;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.i_imm()) + '(' + xpr_name[insn.rs1()] + ')';
  }
} load_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_lbimm()) + '(' + xpr_name[insn.rvc_rs1s()] + ')';
  }
} rvb_b_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_lhimm()) + '(' + xpr_name[insn.rvc_rs1s()] + ')';
  }
} rvb_h_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.s_imm()) + '(' + xpr_name[insn.rs1()] + ')';
  }
} store_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::string("(") + xpr_name[insn.rs1()] + ')';
  }
} base_only_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::string("(") + xpr_name[insn.rs2()] + ')';
  }
} base_rs2_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rd()];
  }
} xrd;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rs1()];
  }
} xrs1;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((uint32_t)insn.rvc_index());
  }
} rvcm_jt_index;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    int rlist = insn.rvc_rlist();
    switch(rlist) {
      case 4: return "{ra}";
      case 5: return "{ra, s0}";
      case 15: return "{ra, s0-s11}";
      default: return "{ra, s0-s" + std::to_string(rlist - 5)+'}';
    }
  }
} rvcm_pushpop_rlist;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return '-' + std::to_string(insn.zcmp_stack_adjustment(32));
  }
} rvcm_push_stack_adj_32;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return '-' + std::to_string(insn.zcmp_stack_adjustment(64));
  }
} rvcm_push_stack_adj_64;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string(insn.zcmp_stack_adjustment(32));
  }
} rvcm_pop_stack_adj_32;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string(insn.zcmp_stack_adjustment(64));
  }
} rvcm_pop_stack_adj_64;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rs2()];
  }
} xrs2;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rs3()];
  }
} xrs3;

// RV32 P-extension register pair arguments (even register number)
struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rd_p()];
  }
} xrd_p;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rs1_p()];
  }
} xrs1_p;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rs2_p()];
  }
} xrs2_p;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return insn.rm() == 7 ? "" : frm_name(insn.rm());  // DYN is left out
  }
} rm;

// The rm of a conversion that is always exact: RNE is the one to use
struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return insn.rm() == 0 ? "" : frm_name(insn.rm());
  }
} rm_exact;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return fpr_name[insn.rd()];
  }
} frd;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return fpr_name[insn.rs1()];
  }
} frs1;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return fpr_name[insn.rs2()];
  }
} frs2;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return fpr_name[insn.rs3()];
  }
} frs3;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    switch (insn.csr())
    {
      #define DECLARE_CSR(name, num) case num: return #name;
      #include "encoding.h"
      #undef DECLARE_CSR
      default:
      {
        char buf[16];
        snprintf(buf, sizeof buf, "unknown_%03" PRIx64, insn.csr());
        return std::string(buf);
      }
    }
  }
} csr;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.i_imm());
  }
} imm;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.shamt());
  }
} shamt;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    std::stringstream s;
    s << std::hex << "0x" << ((uint32_t)insn.u_imm() >> 12);
    return s.str();
  }
} bigimm;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string(insn.rs1());
  }
} zimm5;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string(insn.v_zimm6());
  }
} v_zimm6;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    static const char* table[32] = {
      "-1.0",
      "min",
      "1.52587890625e-05",
      "3.0517578125e-05",
      "0.00390625",
      "0.0078125",
      "0.0625",
      "0.125",
      "0.25",
      "0.3125",
      "0.375",
      "0.4375",
      "0.5",
      "0.625",
      "0.75",
      "0.875",
      "1.0",
      "1.25",
      "1.5",
      "1.75",
      "2.0",
      "2.5",
      "3.0",
      "4.0",
      "8.0",
      "16.0",
      "128.0",
      "256.0",
      "32768.0",
      "65536.0",
      "inf",
      "nan"
    };

    return table[insn.rs1()];
  }
} fli_imm;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    int32_t target = insn.sb_imm();
    std::string s = target >= 0 ? "pc + " : "pc - ";
    s += std::to_string(abs(target));
    return s;
  }
} branch_target;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    std::stringstream s;
    int32_t target = insn.uj_imm();
    char sign = target >= 0 ? '+' : '-';
    s << "pc " << sign << std::hex << " 0x" << abs(target);
    return s.str();
  }
} jump_target;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rvc_rs1()];
  }
} rvc_rs1;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rvc_rs2()];
  }
} rvc_rs2;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return fpr_name[insn.rvc_rs2()];
  }
} rvc_fp_rs2;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rvc_rs1s()];
  }
} rvc_rs1s;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[insn.rvc_rs2s()];
  }
} rvc_rs2s;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[RVC_R1S];
  }
} rvc_r1s;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return xpr_name[RVC_R2S];
  }
} rvc_r2s;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return fpr_name[insn.rvc_rs2s()];
  }
} rvc_fp_rs2s;

struct : public arg_t {
  std::string to_string(insn_t UNUSED insn) const override {
    return xpr_name[X_SP];
  }
} rvc_sp;

struct : public arg_t {
  std::string to_string(insn_t UNUSED insn) const override {
    return xpr_name[X_RA];
  }
} rvc_ra;

struct : public arg_t {
  std::string to_string(insn_t UNUSED insn) const override {
    return xpr_name[X_T0];
  }
} rvc_t0;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_imm());
  }
} rvc_imm;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_addi4spn_imm());
  }
} rvc_addi4spn_imm;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_addi16sp_imm());
  }
} rvc_addi16sp_imm;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_lwsp_imm());
  }
} rvc_lwsp_imm;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)(insn.rvc_imm() & 0x3f));
  }
} rvc_shamt;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    std::stringstream s;
    s << std::hex << "0x" << ((uint32_t)insn.rvc_imm() << 12 >> 12);
    return s.str();
  }
} rvc_uimm;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_lwsp_imm()) + '(' + xpr_name[X_SP] + ')';
  }
} rvc_lwsp_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_ldsp_imm()) + '(' + xpr_name[X_SP] + ')';
  }
} rvc_ldsp_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_swsp_imm()) + '(' + xpr_name[X_SP] + ')';
  }
} rvc_swsp_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_sdsp_imm()) + '(' + xpr_name[X_SP] + ')';
  }
} rvc_sdsp_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_lw_imm()) + '(' + xpr_name[insn.rvc_rs1s()] + ')';
  }
} rvc_lw_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rvc_ld_imm()) + '(' + xpr_name[insn.rvc_rs1s()] + ')';
  }
} rvc_ld_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    int32_t target = insn.rvc_b_imm();
    std::string s = target >= 0 ? "pc + " : "pc - ";
    s += std::to_string(abs(target));
    return s;
  }
} rvc_branch_target;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    int32_t target = insn.rvc_j_imm();
    std::string s = target >= 0 ? "pc + " : "pc - ";
    s += std::to_string(abs(target));
    return s;
  }
} rvc_jump_target;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::string("(") + xpr_name[insn.rs1()] + ')';
  }
} v_address;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return vr_name[insn.rd()];
  }
} vd;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return vr_name[insn.rs1()];
  }
} vs1;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return vr_name[insn.rs2()];
  }
} vs2;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return vr_name[insn.rd()];
  }
} vs3;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return insn.v_vm() ? "" : "v0.t";
  }
} vm;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return vr_name[insn.rs2() & -8];
  }
} bdota_vs2;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    int ci = 8 * (insn.rs2() % 8);
    return std::to_string(ci);
  }
} bdota_ci;

struct : public arg_t {
  std::string to_string(insn_t UNUSED insn) const override {
    return "v0";
  }
} v0;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.v_simm5());
  }
} v_simm5;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    std::stringstream s;
    int sew = insn.v_sew();
    int lmul = insn.v_lmul();
    auto vta = insn.v_vta() == 1 ? "ta" : "tu";
    auto vma = insn.v_vma() == 1 ? "ma" : "mu";
    int newType = (insn.bits() & 0x80000000) ? insn.v_zimm10() : insn.v_zimm11();
    // if bit 31 is set, this is vsetivli and there is a 10-bit vtype, else this is vsetvli and there is an 11-bit vtype
    // If the provided vtype has reserved bits, display the hex version of the vtype instead
    if ((newType >> 9) != 0) {
      s << "0x" << std::hex << newType;
    } else {
      // vtype.altfmt selects the alternate format, e.g. e8alt
      s << "e" << sew << ((newType >> 8) ? "alt" : "");
      if(insn.v_frac_lmul()) {
        std::string lmul_str = "";
        switch(lmul){
          case 3:
            lmul_str = "f2";
            break;
          case 2:
            lmul_str = "f4";
            break;
          case 1:
            lmul_str = "f8";
            break;
          default:
            assert(true && "unsupport fractional LMUL");
        }
        s << ", m" << lmul_str;
      } else {
        s << ", m" << (1 << lmul);
      }
      s << ", " << vta << ", " << vma;
    }

    return s.str();
  }
} v_vtype;

struct : public arg_t {
  std::string to_string(insn_t UNUSED insn) const override {
    return "x0";
  }
} x0;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    std::string s;
    auto iorw = insn.iorw();
    bool has_pre = false;
    static const char type[] = "wroi";
    for (int i = 7; i >= 4; --i) {
      if (iorw & (1ul << i)) {
        s += type[i - 4];
        has_pre = true;
      }
    }

    s += (has_pre ? "," : "");
    for (int i = 3; i >= 0; --i) {
      if (iorw & (1ul << i)) {
        s += type[i];
      }
    }

    return s;
  }
} iorw;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.p_imm8());
  }
} p_imm8;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string(sext(insn.p_imm10csl(), 10));
  }
} p_imm10csl;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int16_t)insn.p_imm10csr() >> 6);
  }
} p_imm10csr;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.shamtd());
  }
} shamtd;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.shamtw());
  }
} shamtw;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.shamth());
  }
} shamth;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.shamtb());
  }
} shamtb;

// PSATI and SATI encode the saturation width minus 1
struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.shamth() + 1);
  }
} satwidthh;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.shamtw() + 1);
  }
} satwidthw;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.shamtd() + 1);
  }
} satwidthd;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.b_imm5());
  }
} b_imm5;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.bs());
  }
} bs;

struct : public arg_t {
  std::string to_string(insn_t insn) const override {
    return std::to_string((int)insn.rcon());
  }
} rcon;

typedef struct {
  reg_t match;
  reg_t mask;
  const char *fmt;
  std::vector<const arg_t*>& arg;
} custom_fmt_t;

std::string disassembler_t::disassemble(insn_t insn) const
{
  const disasm_insn_t* disasm_insn = lookup(insn);
  return disasm_insn ? disasm_insn->to_string(insn) : "unknown";
}

static void NOINLINE add_noarg_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {}));
}

static void NOINLINE add_rtype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &xrs1, &xrs2}));
}

static void NOINLINE add_r1type_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &xrs1}));
}

// RV32 P-extension register pair instruction types
// Type 1: rdp only (widening: result is pair, sources are normal regs)
static void NOINLINE add_rtype_rdp_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd_p, &xrs1, &xrs2}));
}

// Type 1 variant: rdp + rs1 + imm (for widening immediate ops)
// Type 2: rs1p only (narrowing: source is pair, result is normal reg)
static void NOINLINE add_rtype_rs1p_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &xrs1_p, &xrs2}));
}

// Type 3: rdp + rs1p (both pairs, with scalar rs2)
static void NOINLINE add_rtype_rdp_rs1p_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd_p, &xrs1_p, &xrs2}));
}

// Type 3 variant: rdp + rs1p only (for unary doubleword ops)
static void NOINLINE add_r1type_rdp_rs1p_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd_p, &xrs1_p}));
}

// Type 4: rdp + rs1p + rs2p (all three are register pairs)
static void NOINLINE add_rtype_pair_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd_p, &xrs1_p, &xrs2_p}));
}

static void NOINLINE add_itype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &xrs1, &imm}));
}

static void NOINLINE add_itype_shift_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &xrs1, &shamt}));
}

static void NOINLINE add_xload_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &load_address}));
}

static void NOINLINE add_xstore_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrs2, &store_address}));
}

static void NOINLINE add_fload_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&frd, &load_address}));
}

static void NOINLINE add_fstore_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&frs2, &store_address}));
}

static void NOINLINE add_xamo_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  const char *suffix[] = {"", ".rl", ".aq", ".aqrl"};
  char new_name[128];
  uint32_t new_mask = mask | (0x3 << 25);
  uint32_t new_match;

  for (uint32_t idx = 0; idx < sizeof(suffix) / sizeof(suffix[0]); ++idx) {
    snprintf(new_name, sizeof(new_name), "%s%s", name, suffix[idx]);
    new_match = match | (idx << 25);

    d->add_insn(new disasm_insn_t(new_name, new_match, new_mask, {&xrd, &xrs2, &base_only_address}));
  }
}

static void NOINLINE add_xlr_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &base_only_address}));
}

static void NOINLINE add_xlr_aqrl_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  const char *suffix[] = {"", ".rl", ".aq", ".aqrl"};
  char new_name[128];
  uint32_t new_mask = mask | (0x3 << 25);

  for (uint32_t idx = 0; idx < sizeof(suffix) / sizeof(suffix[0]); ++idx) {
    snprintf(new_name, sizeof(new_name), "%s%s", name, suffix[idx]);
    d->add_insn(new disasm_insn_t(new_name, match | (idx << 25), new_mask, {&xrd, &base_only_address}));
  }
}

static void NOINLINE add_zilx_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  // Zilx assembly syntax: mnemonic rd, (rs2), rs1  (rs2 is base, rs1 is index)
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &base_rs2_address, &xrs1}));
}

static void NOINLINE add_xst_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrs2, &base_only_address}));
}

static void NOINLINE add_btype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrs1, &xrs2, &branch_target}));
}

static void NOINLINE add_bimmtype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrs1, &b_imm5, &branch_target}));
}

static void NOINLINE add_b1type_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  const uint32_t mask_rs2 = 0x1fUL << 20;
  d->add_insn(new disasm_insn_t(name, match, mask | mask_rs2, {&xrs1, &branch_target}));
}

static void NOINLINE add_frtype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&frd, &frs1, &frs2}));
}

static void NOINLINE add_f_or_x_rtype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask, bool x)
{
  if (x) add_rtype_insn(d, name, match, mask);
  else add_frtype_insn(d, name, match, mask);
}

static void NOINLINE add_fxtype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &frs1}));
}

static void NOINLINE add_f_or_x_fxtype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask, bool x)
{
  if (x) add_r1type_insn(d, name, match, mask);
  else add_fxtype_insn(d, name, match, mask);
}

// An FP instruction with an rm field, which is printed last unless it is the
// default: DYN, or RNE for a conversion that is always exact. rm values 5 and 6
// are reserved, so match only 0-3, 4 and 7.
static void NOINLINE add_rm_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask, std::vector<const arg_t*> args, const arg_t* rm_arg = &rm)
{
  args.push_back(opt);
  args.push_back(rm_arg);
  d->add_insn(new disasm_insn_t(name, match, mask | 0x4000, args));
  d->add_insn(new disasm_insn_t(name, match | 0x4000, mask | 0x7000, args));
  d->add_insn(new disasm_insn_t(name, match | 0x7000, mask | 0x7000, args));
}

static void NOINLINE add_xftype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&frd, &xrs1}));
}

static void NOINLINE add_f_or_x_xftype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask, bool x)
{
  if (x) add_r1type_insn(d, name, match, mask);
  else add_xftype_insn(d, name, match, mask);
}

static void NOINLINE add_xf2type_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&frd, &xrs1, &xrs2}));
}

static void NOINLINE add_fx2type_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &frs1, &frs2}));
}

static void NOINLINE add_f_or_x_fx2type_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask, bool x)
{
  if (x) add_rtype_insn(d, name, match, mask);
  else add_fx2type_insn(d, name, match, mask);
}

static void NOINLINE add_fxrtype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrd, &frs1, &rm}));
}

static void NOINLINE add_flitype_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&frd, &fli_imm}));
}

static void NOINLINE add_sfence_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&xrs1, &xrs2}));
}

static void NOINLINE add_vector_v_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, opt, &vm}));
}

static void NOINLINE add_vector_vv_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, &vs1, opt, &vm}));
}

static void NOINLINE add_vector_bdota_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &bdota_vs2, &vs1, &bdota_ci, opt, &vm}));
}

static void NOINLINE add_vector_multiplyadd_vv_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs1, &vs2, opt, &vm}));
}

static void NOINLINE add_vector_vx_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, &xrs1, opt, &vm}));
}

static void NOINLINE add_vector_multiplyadd_vx_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &xrs1, &vs2, opt, &vm}));
}

static void NOINLINE add_vector_vf_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, &frs1, opt, &vm}));
}

static void NOINLINE add_vector_multiplyadd_vf_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &frs1, &vs2, opt, &vm}));
}

static void NOINLINE add_vector_vi_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, &v_simm5, opt, &vm}));
}

static void NOINLINE add_vector_viu_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, &zimm5, opt, &vm}));
}

static void NOINLINE add_vector_viu_z6_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, &v_zimm6, opt, &vm}));
}

static void NOINLINE add_vector_vvm_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, &vs1, &v0}));
}

static void NOINLINE add_vector_vxm_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, &xrs1, &v0}));
}

static void NOINLINE add_vector_vim_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  d->add_insn(new disasm_insn_t(name, match, mask, {&vd, &vs2, &v_simm5, &v0}));
}

static void NOINLINE add_unknown_insn(disassembler_t* d, const char* name, uint32_t match, uint32_t mask)
{
  std::string s = name;
  s += " (args unknown)";

  d->add_insn(new disasm_insn_t(s.c_str(), match, mask, {}));
}


static void NOINLINE add_unknown_insns(disassembler_t* d)
{
  // provide a default disassembly for all instructions as a fallback
  #define DECLARE_INSN(code, match, mask) \
   add_unknown_insn(d, #code, match, mask);
  #include "encoding.h"
  #undef DECLARE_INSN
}

#define ext_enabled_strict(x) (isa->extension_enabled(x))
#define ext_enabled(x) (ext_enabled_strict(x) || !strict)
#define xlen_eq(x) (xlen_eq_strict(x) || !strict)
#define xlen_eq_strict(x) (isa->get_max_xlen() == (x))

void disassembler_t::add_instructions(const isa_parser_t* isa, bool strict)
{
  const uint32_t mask_rd = 0x1fUL << 7;
  const uint32_t match_rd_ra = 1UL << 7;
  const uint32_t mask_rs1 = 0x1fUL << 15;
  const uint32_t match_rs1_ra = 1UL << 15;
  const uint32_t mask_rs2 = 0x1fUL << 20;
  const uint32_t mask_imm = 0xfffUL << 20;
  const uint32_t imm_shift = 20;
  const uint32_t mask_rvc_rs2 = 0x1fUL << 2;
  const uint32_t mask_rvc_imm = mask_rvc_rs2 | 0x1000UL;
  const uint32_t mask_nf = 0x7Ul << 29;
  const uint32_t mask_wd = 0x1Ul << 26;
  const uint32_t mask_vm = 0x1Ul << 25;
  const uint32_t mask_vldst = 0x7Ul << 12 | 0x1UL << 28;
  const uint32_t mask_amoop = 0x1fUl << 27;
  const uint32_t mask_width = 0x7Ul << 12;
  const uint32_t mask_shamt_msb = 0x1Ul << 25;
  const uint32_t mask_rvc_shamt_msb = 0x1Ul << 12;

  #define DECLARE_INSN(code, match, mask) \
   const uint32_t match_##code = match; \
   const uint32_t mask_##code = mask;
  #include "encoding.h"
  #undef DECLARE_INSN

  // explicit per-instruction disassembly
  #define DISASM_INSN(name, code, extra, ...) \
    add_insn(new disasm_insn_t(name, match_##code, mask_##code | (extra), __VA_ARGS__));
  #define DEFINE_NOARG(code) add_noarg_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_RTYPE(code) add_rtype_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_R1TYPE(code) add_r1type_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_ITYPE(code) add_itype_insn(this, #code, match_##code, mask_##code);
  // A shift-immediate instruction with a 5-bit shift amount, where instruction
  // bit 25 is reserved. This is the *w instructions, which always shift a
  // 32-bit value, and on RV32 every shift-immediate instruction.
  #define DEFINE_ITYPE_SHIFTW(code) add_itype_shift_insn(this, #code, match_##code, mask_##code | mask_shamt_msb);
  // A shift-immediate instruction whose shift amount is XLEN wide.
  #define DEFINE_ITYPE_SHIFT(code) if (xlen_eq(64)) { add_itype_shift_insn(this, #code, match_##code, mask_##code); } else { DEFINE_ITYPE_SHIFTW(code) }
  // RV32 P-extension register pair macros
  #define DEFINE_RTYPE_RDP(code) add_rtype_rdp_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_ITYPE_RDP(code) add_itype_rdp_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_ITYPE_SHIFT_RDP(code) add_itype_shift_rdp_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_RTYPE_RS1P(code) add_rtype_rs1p_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_ITYPE_RS1P(code) add_itype_rs1p_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_ITYPE_SHIFT_RS1P(code) add_itype_shift_rs1p_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_RTYPE_RDP_RS1P(code) add_rtype_rdp_rs1p_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_R1TYPE_RDP_RS1P(code) add_r1type_rdp_rs1p_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_ITYPE_RDP_RS1P(code) add_itype_rdp_rs1p_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_ITYPE_SHIFT_RDP_RS1P(code) add_itype_shift_rdp_rs1p_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_RTYPE_PAIR(code) add_rtype_pair_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_I0TYPE(name, code) DISASM_INSN(name, code, mask_rs1, {&xrd, &imm})
  #define DEFINE_I1TYPE(name, code) DISASM_INSN(name, code, mask_imm, {&xrd, &xrs1})
  #define DEFINE_I2TYPE(name, code) DISASM_INSN(name, code, mask_rd | mask_imm, {&xrs1})
  #define DEFINE_PREFETCH(code) DISASM_INSN(#code, code, 0, {&store_address})
  #define DEFINE_LTYPE(code) DISASM_INSN(#code, code, 0, {&xrd, &bigimm})
  #define DEFINE_BTYPE(code) add_btype_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_BIMMTYPE(code) add_bimmtype_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_B1TYPE(name, code) add_b1type_insn(this, name, match_##code, mask_##code);
  #define DEFINE_XLOAD(code) add_xload_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_XSTORE(code) add_xstore_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_XAMO(code) add_xamo_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_XLOAD_BASE(code) add_xlr_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_LR_AQRL(code) add_xlr_aqrl_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_XSTORE_BASE(code) add_xst_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_ZILX(code) add_zilx_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_FLOAD(code) add_fload_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_FSTORE(code) add_fstore_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_FRTYPE(code) add_f_or_x_rtype_insn(this, #code, match_##code, mask_##code, ext_enabled_strict(EXT_ZFINX));
  #define DEFINE_FXTYPE(code) add_f_or_x_fxtype_insn(this, #code, match_##code, mask_##code, ext_enabled_strict(EXT_ZFINX));
  #define DEFINE_FX2TYPE(code) add_f_or_x_fx2type_insn(this, #code, match_##code, mask_##code, ext_enabled_strict(EXT_ZFINX));
  // The _RM variants also print the rounding mode, unless it is DYN.
  #define DEFINE_RTYPE_RM(code) add_rm_insn(this, #code, match_##code, mask_##code, {&xrd, &xrs1, &xrs2});
  #define DEFINE_R1TYPE_RM(code) add_rm_insn(this, #code, match_##code, mask_##code, {&xrd, &xrs1});
  #define DEFINE_R3TYPE_RM(code) add_rm_insn(this, #code, match_##code, mask_##code, {&xrd, &xrs1, &xrs2, &xrs3});
  #define DEFINE_F_OR_X_RM(xtype, code, ...) \
    { if (ext_enabled_strict(EXT_ZFINX)) { DEFINE_##xtype##_RM(code) } else { add_rm_insn(this, #code, match_##code, mask_##code, __VA_ARGS__); } }
  #define DEFINE_FRTYPE_RM(code) DEFINE_F_OR_X_RM(RTYPE, code, {&frd, &frs1, &frs2})
  #define DEFINE_FR1TYPE_RM(code) DEFINE_F_OR_X_RM(R1TYPE, code, {&frd, &frs1})
  #define DEFINE_FR3TYPE_RM(code) DEFINE_F_OR_X_RM(R3TYPE, code, {&frd, &frs1, &frs2, &frs3})
  #define DEFINE_FXTYPE_RM(code) DEFINE_F_OR_X_RM(R1TYPE, code, {&xrd, &frs1})
  #define DEFINE_XFTYPE_RM(code) DEFINE_F_OR_X_RM(R1TYPE, code, {&frd, &xrs1})
  // Conversions that are always exact, whatever the rounding mode
  #define DEFINE_R1TYPE_EXACT(code) add_rm_insn(this, #code, match_##code, mask_##code, {&xrd, &xrs1}, &rm_exact);
  #define DEFINE_F_OR_X_EXACT(code, ...) \
    { if (ext_enabled_strict(EXT_ZFINX)) { DEFINE_R1TYPE_EXACT(code) } else { add_rm_insn(this, #code, match_##code, mask_##code, __VA_ARGS__, &rm_exact); } }
  #define DEFINE_FR1TYPE_EXACT(code) DEFINE_F_OR_X_EXACT(code, {&frd, &frs1})
  #define DEFINE_XFTYPE_EXACT(code) DEFINE_F_OR_X_EXACT(code, {&frd, &xrs1})
  #define DEFINE_FXRTYPE(code) add_fxrtype_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_FLITYPE(code) add_flitype_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_XFTYPE(code) add_f_or_x_xftype_insn(this, #code, match_##code, mask_##code, ext_enabled_strict(EXT_ZFINX));
  #define DEFINE_XF2TYPE(code) add_xf2type_insn(this, #code, match_##code, mask_##code);
  #define DEFINE_SFENCE_TYPE(code) add_sfence_insn(this, #code, match_##code, mask_##code);

  add_insn(new disasm_insn_t("unimp", match_csrrw|(CSR_CYCLE<<20), 0xffffffff, {}));
  add_insn(new disasm_insn_t("c.unimp", 0, 0xffff, {}));

  // Following are HINTs, so they must precede their corresponding base-ISA
  // instructions.  We do not condition them on Zicbop/Zihintpause because,
  // definitionally, all implementations provide them.
  DEFINE_PREFETCH(prefetch_r);
  DEFINE_PREFETCH(prefetch_w);
  DEFINE_PREFETCH(prefetch_i);
  DEFINE_NOARG(pause);

  DEFINE_XLOAD(lb)
  DEFINE_XLOAD(lbu)
  DEFINE_XLOAD(lh)
  DEFINE_XLOAD(lhu)
  DEFINE_XLOAD(lw)

  DEFINE_XSTORE(sb)
  DEFINE_XSTORE(sh)
  DEFINE_XSTORE(sw)

  if (xlen_eq_strict(32) && ext_enabled(EXT_ZILSD)) {
    // Zilsd register pairs must start at an even rd (ld) or rs2 (sd).
    DISASM_INSN("ld", ld, 1U << 7, {&xrd, &load_address});
    DISASM_INSN("sd", sd, 1U << 20, {&xrs2, &store_address});
  }

  if (xlen_eq(64)) {
    DEFINE_XLOAD(lwu)
    DEFINE_XLOAD(ld)

    DEFINE_XSTORE(sd)
  }

  if (ext_enabled(EXT_ZAAMO)) {
    DEFINE_XAMO(amoadd_w)
    DEFINE_XAMO(amoswap_w)
    DEFINE_XAMO(amoand_w)
    DEFINE_XAMO(amoor_w)
    DEFINE_XAMO(amoxor_w)
    DEFINE_XAMO(amomin_w)
    DEFINE_XAMO(amomax_w)
    DEFINE_XAMO(amominu_w)
    DEFINE_XAMO(amomaxu_w)

    if (xlen_eq(64)) {
      DEFINE_XAMO(amoadd_d)
      DEFINE_XAMO(amoswap_d)
      DEFINE_XAMO(amoand_d)
      DEFINE_XAMO(amoor_d)
      DEFINE_XAMO(amoxor_d)
      DEFINE_XAMO(amomin_d)
      DEFINE_XAMO(amomax_d)
      DEFINE_XAMO(amominu_d)
      DEFINE_XAMO(amomaxu_d)
    }
  }

  if (ext_enabled(EXT_ZALRSC)) {
    DEFINE_LR_AQRL(lr_w)
    DEFINE_XAMO(sc_w)

    if (xlen_eq(64)) {
      DEFINE_LR_AQRL(lr_d)
      DEFINE_XAMO(sc_d)
    }
  }

  if (ext_enabled(EXT_ZACAS)) {
    DEFINE_XAMO(amocas_w)
    DEFINE_XAMO(amocas_d)

    if (xlen_eq(64))
      DEFINE_XAMO(amocas_q)
  }

  if (ext_enabled(EXT_ZABHA)) {
    DEFINE_XAMO(amoadd_b)
    DEFINE_XAMO(amoswap_b)
    DEFINE_XAMO(amoand_b)
    DEFINE_XAMO(amoor_b)
    DEFINE_XAMO(amoxor_b)
    DEFINE_XAMO(amomin_b)
    DEFINE_XAMO(amomax_b)
    DEFINE_XAMO(amominu_b)
    DEFINE_XAMO(amomaxu_b)
    DEFINE_XAMO(amocas_b)
    DEFINE_XAMO(amoadd_h)
    DEFINE_XAMO(amoswap_h)
    DEFINE_XAMO(amoand_h)
    DEFINE_XAMO(amoor_h)
    DEFINE_XAMO(amoxor_h)
    DEFINE_XAMO(amomin_h)
    DEFINE_XAMO(amomax_h)
    DEFINE_XAMO(amominu_h)
    DEFINE_XAMO(amomaxu_h)
    DEFINE_XAMO(amocas_h)
  }

  if (ext_enabled(EXT_ZAWRS)) {
    DEFINE_NOARG(wrs_sto);
    DEFINE_NOARG(wrs_nto);
  }

  if (ext_enabled(EXT_ZILX)) {
    // `lxb`/`lxbu` are assembler pseudoinstructions for `lxsb`/`lxsbu`; add
    // them first so they win when disassembling the shared encoding.
    add_zilx_insn(this, "lxb", match_lxsb, mask_lxsb);
    add_zilx_insn(this, "lxbu", match_lxsbu, mask_lxsbu);

    // unscaled indexed loads
    DEFINE_ZILX(lxh)
    DEFINE_ZILX(lxw)
    DEFINE_ZILX(lxhu)

    // scaled indexed loads
    DEFINE_ZILX(lxsb)
    DEFINE_ZILX(lxsh)
    DEFINE_ZILX(lxsw)
    DEFINE_ZILX(lxsbu)
    DEFINE_ZILX(lxshu)

    if (xlen_eq(64)) {
      // unscaled indexed loads (RV64-only widths)
      DEFINE_ZILX(lxd)
      DEFINE_ZILX(lxwu)

      // scaled indexed loads (RV64-only widths)
      DEFINE_ZILX(lxsd)
      DEFINE_ZILX(lxswu)

      // scaled indexed loads with zero-extended 32-bit index (RV64-only)
      DEFINE_ZILX(lxsuwb)
      DEFINE_ZILX(lxsuwh)
      DEFINE_ZILX(lxsuww)
      DEFINE_ZILX(lxsuwd)
      DEFINE_ZILX(lxsuwbu)
      DEFINE_ZILX(lxsuwhu)
      DEFINE_ZILX(lxsuwwu)
    }
  }

  if (ext_enabled(EXT_ZICFILP)) {
    // lpad encodes as `auipc x0, label`, so it needs to be added before auipc
    // for higher disassembling priority
    DISASM_INSN("lpad", lpad, 0, {&bigimm});
  }

  add_insn(new disasm_insn_t("j", match_jal, mask_jal | mask_rd, {&jump_target}));
  add_insn(new disasm_insn_t("jal", match_jal | match_rd_ra, mask_jal | mask_rd, {&jump_target}));
  add_insn(new disasm_insn_t("jal", match_jal, mask_jal, {&xrd, &jump_target}));

  DEFINE_B1TYPE("beqz", beq);
  DEFINE_B1TYPE("bnez", bne);
  DEFINE_B1TYPE("bltz", blt);
  DEFINE_B1TYPE("bgez", bge);
  DEFINE_BTYPE(beq)
  DEFINE_BTYPE(bne)
  DEFINE_BTYPE(blt)
  DEFINE_BTYPE(bge)
  DEFINE_BTYPE(bltu)
  DEFINE_BTYPE(bgeu)

  DEFINE_LTYPE(lui);
  DEFINE_LTYPE(auipc);

  add_insn(new disasm_insn_t("ret", match_jalr | match_rs1_ra, mask_jalr | mask_rd | mask_rs1 | mask_imm, {}));
  DEFINE_I2TYPE("jr", jalr);
  add_insn(new disasm_insn_t("jalr", match_jalr | match_rd_ra, mask_jalr | mask_rd | mask_imm, {&xrs1}));
  DEFINE_ITYPE(jalr);

  add_noarg_insn(this, "nop", match_addi, mask_addi | mask_rd | mask_rs1 | mask_imm);
  DEFINE_I0TYPE("li", addi);
  DEFINE_I1TYPE("mv", addi);
  DEFINE_ITYPE(addi);
  DEFINE_ITYPE(slti);
  add_insn(new disasm_insn_t("seqz", match_sltiu | (1 << imm_shift), mask_sltiu | mask_imm, {&xrd, &xrs1}));
  DEFINE_ITYPE(sltiu);
  add_insn(new disasm_insn_t("not", match_xori | mask_imm, mask_xori | mask_imm, {&xrd, &xrs1}));
  DEFINE_ITYPE(xori);

  DEFINE_ITYPE_SHIFT(slli);
  DEFINE_ITYPE_SHIFT(srli);
  DEFINE_ITYPE_SHIFT(srai);

  DEFINE_ITYPE(ori);
  DEFINE_ITYPE(andi);

  if (xlen_eq(64)) {
    DEFINE_I1TYPE("sext.w", addiw);
    DEFINE_ITYPE(addiw);

    DEFINE_ITYPE_SHIFTW(slliw);
    DEFINE_ITYPE_SHIFTW(srliw);
    DEFINE_ITYPE_SHIFTW(sraiw);

    DEFINE_RTYPE(addw);
    DEFINE_RTYPE(subw);
    DEFINE_RTYPE(sllw);
    DEFINE_RTYPE(srlw);
    DEFINE_RTYPE(sraw);
  }

  DEFINE_RTYPE(add);
  DEFINE_RTYPE(sub);
  DEFINE_RTYPE(sll);
  DEFINE_RTYPE(slt);
  add_insn(new disasm_insn_t("snez", match_sltu, mask_sltu | mask_rs1, {&xrd, &xrs2}));
  DEFINE_RTYPE(sltu);
  DEFINE_RTYPE(xor);
  DEFINE_RTYPE(srl);
  DEFINE_RTYPE(sra);
  DEFINE_RTYPE(or);
  DEFINE_RTYPE(and);

  DEFINE_NOARG(ecall);
  DEFINE_NOARG(ebreak);
  DEFINE_NOARG(mret);
  DEFINE_NOARG(dret);
  if (ext_enabled(EXT_SMRNMI))
    DEFINE_NOARG(mnret);
  DEFINE_NOARG(wfi);
  // fence.tso is fm=1000 with pred=succ=rw; rs1 and rd are ignored like fence's
  add_insn(new disasm_insn_t("fence.tso", match_fence | (0x833U << imm_shift), mask_fence | mask_imm, {}));
  add_insn(new disasm_insn_t("fence", match_fence, mask_fence, {&iorw}));
  DEFINE_NOARG(fence_i);

  add_insn(new disasm_insn_t("csrr", match_csrrs, mask_csrrs | mask_rs1, {&xrd, &csr}));
  add_insn(new disasm_insn_t("csrw", match_csrrw, mask_csrrw | mask_rd, {&csr, &xrs1}));
  add_insn(new disasm_insn_t("csrs", match_csrrs, mask_csrrs | mask_rd, {&csr, &xrs1}));
  add_insn(new disasm_insn_t("csrc", match_csrrc, mask_csrrc | mask_rd, {&csr, &xrs1}));
  add_insn(new disasm_insn_t("csrwi", match_csrrwi, mask_csrrwi | mask_rd, {&csr, &zimm5}));
  add_insn(new disasm_insn_t("csrsi", match_csrrsi, mask_csrrsi | mask_rd, {&csr, &zimm5}));
  add_insn(new disasm_insn_t("csrci", match_csrrci, mask_csrrci | mask_rd, {&csr, &zimm5}));
  add_insn(new disasm_insn_t("csrrw", match_csrrw, mask_csrrw, {&xrd, &csr, &xrs1}));
  add_insn(new disasm_insn_t("csrrs", match_csrrs, mask_csrrs, {&xrd, &csr, &xrs1}));
  add_insn(new disasm_insn_t("csrrc", match_csrrc, mask_csrrc, {&xrd, &csr, &xrs1}));
  add_insn(new disasm_insn_t("csrrwi", match_csrrwi, mask_csrrwi, {&xrd, &csr, &zimm5}));
  add_insn(new disasm_insn_t("csrrsi", match_csrrsi, mask_csrrsi, {&xrd, &csr, &zimm5}));
  add_insn(new disasm_insn_t("csrrci", match_csrrci, mask_csrrci, {&xrd, &csr, &zimm5}));

  if (ext_enabled('S')) {
    DEFINE_NOARG(sret);
    DEFINE_SFENCE_TYPE(sfence_vma);
  }

  if (ext_enabled('M')) {
    DEFINE_RTYPE(mul);
    DEFINE_RTYPE(mulh);
    DEFINE_RTYPE(mulhu);
    DEFINE_RTYPE(mulhsu);
    DEFINE_RTYPE(div);
    DEFINE_RTYPE(divu);
    DEFINE_RTYPE(rem);
    DEFINE_RTYPE(remu);

    if (xlen_eq(64)) {
      DEFINE_RTYPE(mulw);
      DEFINE_RTYPE(divw);
      DEFINE_RTYPE(divuw);
      DEFINE_RTYPE(remw);
      DEFINE_RTYPE(remuw);
    }
  }

  if (ext_enabled(EXT_ZBA)) {
    DEFINE_RTYPE(sh1add);
    DEFINE_RTYPE(sh2add);
    DEFINE_RTYPE(sh3add);
    if (xlen_eq(64)) {
      DEFINE_ITYPE_SHIFT(slli_uw);
      add_insn(new disasm_insn_t("zext.w", match_add_uw, mask_add_uw | mask_rs2, {&xrd, &xrs1}));
      DEFINE_RTYPE(add_uw);
      DEFINE_RTYPE(sh1add_uw);
      DEFINE_RTYPE(sh2add_uw);
      DEFINE_RTYPE(sh3add_uw);
    }
  }

  if (ext_enabled(EXT_ZBB)) {
    DEFINE_RTYPE(ror);
    DEFINE_RTYPE(rol);
    DEFINE_ITYPE_SHIFT(rori);
    DEFINE_R1TYPE(ctz);
    DEFINE_R1TYPE(clz);
    DEFINE_R1TYPE(cpop);
    DEFINE_RTYPE(min);
    DEFINE_RTYPE(minu);
    DEFINE_RTYPE(max);
    DEFINE_RTYPE(maxu);
    DEFINE_RTYPE(andn);
    DEFINE_RTYPE(orn);
    DEFINE_RTYPE(xnor);
    DEFINE_R1TYPE(sext_b);
    DEFINE_R1TYPE(sext_h);
    DEFINE_R1TYPE(orc_b);
    add_insn(new disasm_insn_t("zext.h", (isa->get_max_xlen() == 32 ? match_pack : match_packw), mask_pack | mask_rs2, {&xrd, &xrs1}));
    if (xlen_eq(64)) {
      DEFINE_RTYPE(rorw);
      DEFINE_RTYPE(rolw);
      DEFINE_ITYPE_SHIFTW(roriw);
      DEFINE_R1TYPE(ctzw);
      DEFINE_R1TYPE(clzw);
      DEFINE_R1TYPE(cpopw);
    }
  }

  if (ext_enabled(EXT_ZBC)) {
    DEFINE_RTYPE(clmul);
    DEFINE_RTYPE(clmulh);
    DEFINE_RTYPE(clmulr);
  }

  if (ext_enabled(EXT_ZBS)) {
    DEFINE_RTYPE(bclr);
    DEFINE_RTYPE(binv);
    DEFINE_RTYPE(bset);
    DEFINE_RTYPE(bext);
    DEFINE_ITYPE_SHIFT(bclri);
    DEFINE_ITYPE_SHIFT(binvi);
    DEFINE_ITYPE_SHIFT(bseti);
    DEFINE_ITYPE_SHIFT(bexti);
  }

  if (ext_enabled(EXT_ZBKB)) {
    DEFINE_R1TYPE(brev8);
    DEFINE_RTYPE(pack);
    DEFINE_RTYPE(packh);
    if (xlen_eq(64)) {
      DEFINE_RTYPE(packw);
    }
    if (xlen_eq(32)) {
      DEFINE_R1TYPE(zip);
      DEFINE_R1TYPE(unzip);
    }
  }

  if (ext_enabled(EXT_ZBB) || ext_enabled(EXT_ZBKB)) {
    if (xlen_eq(64))
      DEFINE_R1TYPE(rev8);
    if (xlen_eq(32))
      add_insn(new disasm_insn_t("rev8", match_rev8_rv32, mask_rev8_rv32, {&xrd, &xrs1}));
  }

  if (ext_enabled(EXT_ZBKX)) {
    DEFINE_RTYPE(xperm4);
    DEFINE_RTYPE(xperm8);
  }

  if (ext_enabled(EXT_SVINVAL)) {
    DEFINE_NOARG(sfence_w_inval);
    DEFINE_NOARG(sfence_inval_ir);
    DEFINE_SFENCE_TYPE(sinval_vma);
    DEFINE_SFENCE_TYPE(hinval_vvma);
    DEFINE_SFENCE_TYPE(hinval_gvma);
  }

  if (ext_enabled('F')) {
    DEFINE_FLOAD(flw)
    DEFINE_FSTORE(fsw)
    DEFINE_XFTYPE(fmv_w_x);
    DEFINE_FXTYPE(fmv_x_w);
  }

  if (ext_enabled('F') || ext_enabled(EXT_ZFINX)) {
    DEFINE_FRTYPE_RM(fadd_s);
    DEFINE_FRTYPE_RM(fsub_s);
    DEFINE_FRTYPE_RM(fmul_s);
    DEFINE_FRTYPE_RM(fdiv_s);
    DEFINE_FR1TYPE_RM(fsqrt_s);
    DEFINE_FRTYPE(fmin_s);
    DEFINE_FRTYPE(fmax_s);
    DEFINE_FR3TYPE_RM(fmadd_s);
    DEFINE_FR3TYPE_RM(fmsub_s);
    DEFINE_FR3TYPE_RM(fnmadd_s);
    DEFINE_FR3TYPE_RM(fnmsub_s);
    DEFINE_FRTYPE(fsgnj_s);
    DEFINE_FRTYPE(fsgnjn_s);
    DEFINE_FRTYPE(fsgnjx_s);
    DEFINE_FR1TYPE_RM(fcvt_s_d);
    DEFINE_XFTYPE_RM(fcvt_s_w);
    DEFINE_XFTYPE_RM(fcvt_s_wu);
    DEFINE_XFTYPE_RM(fcvt_s_wu);
    DEFINE_FXTYPE_RM(fcvt_w_s);
    DEFINE_FXTYPE_RM(fcvt_wu_s);
    DEFINE_FXTYPE(fclass_s);
    DEFINE_FX2TYPE(feq_s);
    DEFINE_FX2TYPE(flt_s);
    DEFINE_FX2TYPE(fle_s);

    if (xlen_eq(64)) {
      DEFINE_XFTYPE_RM(fcvt_s_l);
      DEFINE_XFTYPE_RM(fcvt_s_lu);
      DEFINE_FXTYPE_RM(fcvt_l_s);
      DEFINE_FXTYPE_RM(fcvt_lu_s);
    }
  }

  if (ext_enabled('D')) {
    DEFINE_FLOAD(fld)
    DEFINE_FSTORE(fsd)

    if (xlen_eq(64)) {
      DEFINE_XFTYPE(fmv_d_x);
      DEFINE_FXTYPE(fmv_x_d);
    }
  }

  if (ext_enabled('D') || ext_enabled(EXT_ZDINX)) {
    DEFINE_FRTYPE_RM(fadd_d);
    DEFINE_FRTYPE_RM(fsub_d);
    DEFINE_FRTYPE_RM(fmul_d);
    DEFINE_FRTYPE_RM(fdiv_d);
    DEFINE_FR1TYPE_RM(fsqrt_d);
    DEFINE_FRTYPE(fmin_d);
    DEFINE_FRTYPE(fmax_d);
    DEFINE_FR3TYPE_RM(fmadd_d);
    DEFINE_FR3TYPE_RM(fmsub_d);
    DEFINE_FR3TYPE_RM(fnmadd_d);
    DEFINE_FR3TYPE_RM(fnmsub_d);
    DEFINE_FRTYPE(fsgnj_d);
    DEFINE_FRTYPE(fsgnjn_d);
    DEFINE_FRTYPE(fsgnjx_d);
    DEFINE_FR1TYPE_EXACT(fcvt_d_s);
    DEFINE_XFTYPE_EXACT(fcvt_d_w);
    DEFINE_XFTYPE_EXACT(fcvt_d_wu);
    DEFINE_XFTYPE_EXACT(fcvt_d_wu);
    DEFINE_FXTYPE_RM(fcvt_w_d);
    DEFINE_FXTYPE_RM(fcvt_wu_d);
    DEFINE_FXTYPE(fclass_d);
    DEFINE_FX2TYPE(feq_d);
    DEFINE_FX2TYPE(flt_d);
    DEFINE_FX2TYPE(fle_d);

    if (xlen_eq(64)) {
      DEFINE_XFTYPE_RM(fcvt_d_l);
      DEFINE_XFTYPE_RM(fcvt_d_lu);
      DEFINE_FXTYPE_RM(fcvt_l_d);
      DEFINE_FXTYPE_RM(fcvt_lu_d);
    }
  }

  if (ext_enabled(EXT_ZFA)) {
    DEFINE_FLITYPE(fli_s);
    DEFINE_FRTYPE(fminm_s);
    DEFINE_FRTYPE(fmaxm_s);
    DEFINE_FR1TYPE_RM(fround_s);
    DEFINE_FR1TYPE_RM(froundnx_s);
    DEFINE_FX2TYPE(fleq_s);
    DEFINE_FX2TYPE(fltq_s);

    if (ext_enabled(EXT_ZFH) || ext_enabled(EXT_ZVFH)) {
      DEFINE_FLITYPE(fli_h);
      DEFINE_FRTYPE(fminm_h);
      DEFINE_FRTYPE(fmaxm_h);
      DEFINE_FR1TYPE_RM(fround_h);
      DEFINE_FR1TYPE_RM(froundnx_h);
      DEFINE_FX2TYPE(fleq_h);
      DEFINE_FX2TYPE(fltq_h);
    }

    if (ext_enabled('D')) {
      DEFINE_FLITYPE(fli_d);
      DEFINE_FRTYPE(fminm_d);
      DEFINE_FRTYPE(fmaxm_d);
      DEFINE_FR1TYPE_RM(fround_d);
      DEFINE_FR1TYPE_RM(froundnx_d);
      DEFINE_FX2TYPE(fleq_d);
      DEFINE_FX2TYPE(fltq_d);
      DEFINE_FXRTYPE(fcvtmod_w_d);

      if (xlen_eq(32)) {
        DEFINE_XF2TYPE(fmvp_d_x);
        DEFINE_FXTYPE(fmvh_x_d);
      }
    }

    if (ext_enabled('Q')) {
      DEFINE_FLITYPE(fli_q);
      DEFINE_FRTYPE(fminm_q);
      DEFINE_FRTYPE(fmaxm_q);
      DEFINE_FR1TYPE_RM(fround_q);
      DEFINE_FR1TYPE_RM(froundnx_q);
      DEFINE_FX2TYPE(fleq_q);
      DEFINE_FX2TYPE(fltq_q);

      if (xlen_eq(64)) {
        DEFINE_XF2TYPE(fmvp_q_x);
        DEFINE_FXTYPE(fmvh_x_q);
      }
    }
  }

  if (ext_enabled(EXT_ZFH)) {
    DEFINE_FRTYPE_RM(fadd_h);
    DEFINE_FRTYPE_RM(fsub_h);
    DEFINE_FRTYPE_RM(fmul_h);
    DEFINE_FRTYPE_RM(fdiv_h);
    DEFINE_FR1TYPE_RM(fsqrt_h);
    DEFINE_FRTYPE(fmin_h);
    DEFINE_FRTYPE(fmax_h);
    DEFINE_FR3TYPE_RM(fmadd_h);
    DEFINE_FR3TYPE_RM(fmsub_h);
    DEFINE_FR3TYPE_RM(fnmadd_h);
    DEFINE_FR3TYPE_RM(fnmsub_h);
    DEFINE_FRTYPE(fsgnj_h);
    DEFINE_FRTYPE(fsgnjn_h);
    DEFINE_FRTYPE(fsgnjx_h);
    DEFINE_XFTYPE_RM(fcvt_h_w);
    DEFINE_XFTYPE_RM(fcvt_h_wu);
    DEFINE_XFTYPE_RM(fcvt_h_wu);
    DEFINE_FXTYPE_RM(fcvt_w_h);
    DEFINE_FXTYPE_RM(fcvt_wu_h);
    DEFINE_FXTYPE(fclass_h);
    DEFINE_FX2TYPE(feq_h);
    DEFINE_FX2TYPE(flt_h);
    DEFINE_FX2TYPE(fle_h);

    if (xlen_eq(64)) {
      DEFINE_XFTYPE_RM(fcvt_h_l);
      DEFINE_XFTYPE_RM(fcvt_h_lu);
      DEFINE_FXTYPE_RM(fcvt_l_h);
      DEFINE_FXTYPE_RM(fcvt_lu_h);
    }
  }

  if (ext_enabled(EXT_ZHINX)) {
    DEFINE_RTYPE_RM(fadd_h);
    DEFINE_RTYPE_RM(fsub_h);
    DEFINE_RTYPE_RM(fmul_h);
    DEFINE_RTYPE_RM(fdiv_h);
    DEFINE_R1TYPE_RM(fsqrt_h);
    DEFINE_RTYPE(fmin_h);
    DEFINE_RTYPE(fmax_h);
    DEFINE_R3TYPE_RM(fmadd_h);
    DEFINE_R3TYPE_RM(fmsub_h);
    DEFINE_R3TYPE_RM(fnmadd_h);
    DEFINE_R3TYPE_RM(fnmsub_h);
    DEFINE_RTYPE(fsgnj_h);
    DEFINE_RTYPE(fsgnjn_h);
    DEFINE_RTYPE(fsgnjx_h);
    DEFINE_R1TYPE_RM(fcvt_h_w);
    DEFINE_R1TYPE_RM(fcvt_h_wu);
    DEFINE_R1TYPE_RM(fcvt_h_wu);
    DEFINE_R1TYPE_RM(fcvt_w_h);
    DEFINE_R1TYPE_RM(fcvt_wu_h);
    DEFINE_R1TYPE(fclass_h);
    DEFINE_RTYPE(feq_h);
    DEFINE_RTYPE(flt_h);
    DEFINE_RTYPE(fle_h);

    if (xlen_eq(64)) {
      DEFINE_R1TYPE_RM(fcvt_h_l);
      DEFINE_R1TYPE_RM(fcvt_h_lu);
      DEFINE_R1TYPE_RM(fcvt_l_h);
      DEFINE_R1TYPE_RM(fcvt_lu_h);
    }
  }

  if (ext_enabled(EXT_ZFHMIN)) {
    DEFINE_FR1TYPE_RM(fcvt_h_s);
    DEFINE_FR1TYPE_RM(fcvt_h_d);
    if (ext_enabled('Q'))
      DEFINE_FR1TYPE_RM(fcvt_h_q);
    DEFINE_FR1TYPE_EXACT(fcvt_s_h);
    DEFINE_FR1TYPE_EXACT(fcvt_d_h);
    if (ext_enabled('Q'))
      DEFINE_FR1TYPE_EXACT(fcvt_q_h);
  }

  if (ext_enabled(EXT_INTERNAL_ZFH_MOVE)) {
    DEFINE_FLOAD(flh)
    DEFINE_FSTORE(fsh)
    DEFINE_XFTYPE(fmv_h_x);
    DEFINE_FXTYPE(fmv_x_h);
  }

  if (ext_enabled(EXT_ZHINXMIN)) {
    DEFINE_R1TYPE_RM(fcvt_h_s);
    DEFINE_R1TYPE_RM(fcvt_h_d);
    //DEFINE_R1TYPE(fcvt_h_q);
    DEFINE_R1TYPE_EXACT(fcvt_s_h);
    DEFINE_R1TYPE_EXACT(fcvt_d_h);
    //DEFINE_R1TYPE_EXACT(fcvt_q_h);
  }

  if (ext_enabled(EXT_ZIBI)) {
     DEFINE_BIMMTYPE(beqi)
     DEFINE_BIMMTYPE(bnei)
  }

  if (ext_enabled('Q')) {
    DEFINE_FLOAD(flq)
    DEFINE_FSTORE(fsq)
    DEFINE_FRTYPE_RM(fadd_q);
    DEFINE_FRTYPE_RM(fsub_q);
    DEFINE_FRTYPE_RM(fmul_q);
    DEFINE_FRTYPE_RM(fdiv_q);
    DEFINE_FR1TYPE_RM(fsqrt_q);
    DEFINE_FRTYPE(fmin_q);
    DEFINE_FRTYPE(fmax_q);
    DEFINE_FR3TYPE_RM(fmadd_q);
    DEFINE_FR3TYPE_RM(fmsub_q);
    DEFINE_FR3TYPE_RM(fnmadd_q);
    DEFINE_FR3TYPE_RM(fnmsub_q);
    DEFINE_FRTYPE(fsgnj_q);
    DEFINE_FRTYPE(fsgnjn_q);
    DEFINE_FRTYPE(fsgnjx_q);
    DEFINE_FR1TYPE_RM(fcvt_s_q);
    DEFINE_FR1TYPE_RM(fcvt_d_q);
    DEFINE_FR1TYPE_EXACT(fcvt_q_s);
    DEFINE_FR1TYPE_EXACT(fcvt_q_d);
    DEFINE_XFTYPE_EXACT(fcvt_q_w);
    DEFINE_XFTYPE_EXACT(fcvt_q_wu);
    DEFINE_XFTYPE_EXACT(fcvt_q_wu);
    DEFINE_FXTYPE_RM(fcvt_w_q);
    DEFINE_FXTYPE_RM(fcvt_wu_q);
    DEFINE_FXTYPE(fclass_q);
    DEFINE_FX2TYPE(feq_q);
    DEFINE_FX2TYPE(flt_q);
    DEFINE_FX2TYPE(fle_q);

    if (xlen_eq(64)) {
      DEFINE_XFTYPE_EXACT(fcvt_q_l);
      DEFINE_XFTYPE_EXACT(fcvt_q_lu);
      DEFINE_FXTYPE_RM(fcvt_l_q);
      DEFINE_FXTYPE_RM(fcvt_lu_q);
    }
  }

  if (ext_enabled(EXT_ZFBFMIN)) {
    DEFINE_FR1TYPE_RM(fcvt_bf16_s);
    DEFINE_FR1TYPE_EXACT(fcvt_s_bf16);
  }

  // ext-h
  if (ext_enabled('H')) {
    DEFINE_XLOAD_BASE(hlv_b)
    DEFINE_XLOAD_BASE(hlv_bu)
    DEFINE_XLOAD_BASE(hlv_h)
    DEFINE_XLOAD_BASE(hlv_hu)
    DEFINE_XLOAD_BASE(hlv_w)
    if (xlen_eq(64)) {
        DEFINE_XLOAD_BASE(hlv_wu)
        DEFINE_XLOAD_BASE(hlv_d)
    }

    DEFINE_XLOAD_BASE(hlvx_hu)
    DEFINE_XLOAD_BASE(hlvx_wu)

    DEFINE_XSTORE_BASE(hsv_b)
    DEFINE_XSTORE_BASE(hsv_h)
    DEFINE_XSTORE_BASE(hsv_w)
    if (xlen_eq(64)) {
        DEFINE_XSTORE_BASE(hsv_d)
    }

    DEFINE_SFENCE_TYPE(hfence_gvma);
    DEFINE_SFENCE_TYPE(hfence_vvma);
  }

  // ext-c
  if (ext_enabled(EXT_ZCA)) {
    DISASM_INSN("c.ebreak", c_add, mask_rd | mask_rvc_rs2, {});
    add_insn(new disasm_insn_t("c.ret", match_c_jr | match_rd_ra, mask_c_jr | mask_rd | mask_rvc_imm, {}));
    DISASM_INSN("c.jr", c_jr, mask_rvc_imm, {&rvc_rs1});
    DISASM_INSN("c.jalr", c_jalr, mask_rvc_imm, {&rvc_rs1});
    DISASM_INSN("c.nop", c_addi, mask_rd | mask_rvc_imm, {});
    DISASM_INSN("c.addi16sp", c_addi16sp, mask_rd, {&rvc_sp, &rvc_addi16sp_imm});
    DISASM_INSN("c.addi4spn", c_addi4spn, 0, {&rvc_rs2s, &rvc_sp, &rvc_addi4spn_imm});
    DISASM_INSN("c.li", c_li, 0, {&xrd, &rvc_imm});
    DISASM_INSN("c.lui", c_lui, 0, {&xrd, &rvc_uimm});
    DISASM_INSN("c.addi", c_addi, 0, {&xrd, &rvc_imm});
    // On RV32 the shift amount is 5 bits, so bit 12 is reserved.
    const uint32_t rvc_shamt_msb = xlen_eq(64) ? 0 : mask_rvc_shamt_msb;
    DISASM_INSN("c.slli", c_slli, rvc_shamt_msb, {&rvc_rs1, &rvc_shamt});
    DISASM_INSN("c.srli", c_srli, rvc_shamt_msb, {&rvc_rs1s, &rvc_shamt});
    DISASM_INSN("c.srai", c_srai, rvc_shamt_msb, {&rvc_rs1s, &rvc_shamt});
    DISASM_INSN("c.andi", c_andi, 0, {&rvc_rs1s, &rvc_imm});
    DISASM_INSN("c.mv", c_mv, 0, {&xrd, &rvc_rs2});
    DISASM_INSN("c.add", c_add, 0, {&xrd, &rvc_rs2});
    DISASM_INSN("c.sub", c_sub, 0, {&rvc_rs1s, &rvc_rs2s});
    DISASM_INSN("c.and", c_and, 0, {&rvc_rs1s, &rvc_rs2s});
    DISASM_INSN("c.or", c_or, 0, {&rvc_rs1s, &rvc_rs2s});
    DISASM_INSN("c.xor", c_xor, 0, {&rvc_rs1s, &rvc_rs2s});
    DISASM_INSN("c.lwsp", c_lwsp, 0, {&xrd, &rvc_lwsp_address});
    DISASM_INSN("c.swsp", c_swsp, 0, {&rvc_rs2, &rvc_swsp_address});
    DISASM_INSN("c.lw", c_lw, 0, {&rvc_rs2s, &rvc_lw_address});
    DISASM_INSN("c.sw", c_sw, 0, {&rvc_rs2s, &rvc_lw_address});
    DISASM_INSN("c.beqz", c_beqz, 0, {&rvc_rs1s, &rvc_branch_target});
    DISASM_INSN("c.bnez", c_bnez, 0, {&rvc_rs1s, &rvc_branch_target});
    DISASM_INSN("c.j", c_j, 0, {&rvc_jump_target});
    if (xlen_eq_strict(32)) {
      DISASM_INSN("c.jal", c_jal, 0, {&rvc_jump_target});
    } else {
      DISASM_INSN("c.addiw", c_addiw, 0, {&xrd, &rvc_imm});
    }

    if (xlen_eq(64)) {
      DISASM_INSN("c.addw", c_addw, 0, {&rvc_rs1s, &rvc_rs2s});
      DISASM_INSN("c.subw", c_subw, 0, {&rvc_rs1s, &rvc_rs2s});
    }

    if (xlen_eq_strict(64) || ext_enabled_strict(EXT_ZCLSD)) {
      DISASM_INSN("c.ld", c_ld, 0, {&rvc_rs2s, &rvc_ld_address});
      DISASM_INSN("c.ldsp", c_ldsp, 0, {&xrd, &rvc_ldsp_address});
      DISASM_INSN("c.sd", c_sd, 0, {&rvc_rs2s, &rvc_ld_address});
      DISASM_INSN("c.sdsp", c_sdsp, 0, {&rvc_rs2, &rvc_sdsp_address});
    }
  }

  if (ext_enabled(EXT_ZCD)) {
    DISASM_INSN("c.fld", c_fld, 0, {&rvc_fp_rs2s, &rvc_ld_address});
    DISASM_INSN("c.fldsp", c_fldsp, 0, {&frd, &rvc_ldsp_address});
    DISASM_INSN("c.fsd", c_fsd, 0, {&rvc_fp_rs2s, &rvc_ld_address});
    DISASM_INSN("c.fsdsp", c_fsdsp, 0, {&rvc_fp_rs2, &rvc_sdsp_address});
  }

  if (ext_enabled(EXT_ZCF)) {
    DISASM_INSN("c.flw", c_flw, 0, {&rvc_fp_rs2s, &rvc_lw_address});
    DISASM_INSN("c.flwsp", c_flwsp, 0, {&frd, &rvc_lwsp_address});
    DISASM_INSN("c.fsw", c_fsw, 0, {&rvc_fp_rs2s, &rvc_lw_address});
    DISASM_INSN("c.fswsp", c_fswsp, 0, {&rvc_fp_rs2, &rvc_swsp_address});
  }

  if (ext_enabled(EXT_ZCB)) {
    DISASM_INSN("c.zext.b", c_zext_b, 0, {&rvc_rs1s});
    DISASM_INSN("c.sext.b", c_sext_b, 0, {&rvc_rs1s});
    DISASM_INSN("c.zext.h", c_zext_h, 0, {&rvc_rs1s});
    DISASM_INSN("c.sext.h", c_sext_h, 0, {&rvc_rs1s});
    if (xlen_eq(64)) {
      DISASM_INSN("c.zext.w", c_zext_w, 0, {&rvc_rs1s});
    }
    DISASM_INSN("c.not", c_not, 0, {&rvc_rs1s});
    DISASM_INSN("c.mul", c_mul, 0, {&rvc_rs1s, &rvc_rs2s});
    DISASM_INSN("c.lbu", c_lbu, 0, {&rvc_rs2s, &rvb_b_address});
    DISASM_INSN("c.lhu", c_lhu, 0, {&rvc_rs2s, &rvb_h_address});
    DISASM_INSN("c.lh", c_lh, 0, {&rvc_rs2s, &rvb_h_address});
    DISASM_INSN("c.sb", c_sb, 0, {&rvc_rs2s, &rvb_b_address});
    DISASM_INSN("c.sh", c_sh, 0, {&rvc_rs2s, &rvb_h_address});
  }

  if (ext_enabled(EXT_ZCMP)) {
    // RV32E and RV64E have no s2-s11.
    const bool has_s2 = !(strict && isa->extension_enabled('E'));
    // rlist (bits 7:4) values 0-3 are reserved, as is 7-15 (s2 and up) with E.
    #define DISASM_ZCMP_PUSHPOP(name, code, ...) \
      add_insn(new disasm_insn_t(name, match_##code | 0x40, mask_##code | 0xe0, __VA_ARGS__)); \
      add_insn(new disasm_insn_t(name, match_##code | 0x60, mask_##code | 0xf0, __VA_ARGS__)); \
      if (has_s2) { \
        add_insn(new disasm_insn_t(name, match_##code | 0x70, mask_##code | 0xf0, __VA_ARGS__)); \
        add_insn(new disasm_insn_t(name, match_##code | 0x80, mask_##code | 0x80, __VA_ARGS__)); \
      }
    if (xlen_eq_strict(32)) {
      DISASM_ZCMP_PUSHPOP("cm.push", cm_push, {&rvcm_pushpop_rlist, &rvcm_push_stack_adj_32});
      DISASM_ZCMP_PUSHPOP("cm.pop", cm_pop, {&rvcm_pushpop_rlist, &rvcm_pop_stack_adj_32});
      DISASM_ZCMP_PUSHPOP("cm.popret", cm_popret, {&rvcm_pushpop_rlist, &rvcm_pop_stack_adj_32});
      DISASM_ZCMP_PUSHPOP("cm.popretz", cm_popretz, {&rvcm_pushpop_rlist, &rvcm_pop_stack_adj_32});
    } else {
      DISASM_ZCMP_PUSHPOP("cm.push", cm_push, {&rvcm_pushpop_rlist, &rvcm_push_stack_adj_64});
      DISASM_ZCMP_PUSHPOP("cm.pop", cm_pop, {&rvcm_pushpop_rlist, &rvcm_pop_stack_adj_64});
      DISASM_ZCMP_PUSHPOP("cm.popret", cm_popret, {&rvcm_pushpop_rlist, &rvcm_pop_stack_adj_64});
      DISASM_ZCMP_PUSHPOP("cm.popretz", cm_popretz, {&rvcm_pushpop_rlist, &rvcm_pop_stack_adj_64});
    }

    // r1s' is bits 9:7 and r2s' bits 4:2; with E both must be s0 or s1.
    DISASM_INSN("cm.mva01s", cm_mva01s, has_s2 ? 0 : 0x318, {&rvc_r1s, &rvc_r2s});
    // cm.mvsa01 with r1s' == r2s' is reserved: match a bit in which they differ.
    for (unsigned bit = 0; bit < (has_s2 ? 3 : 1); bit++) {
      const uint32_t r1 = 0x80 << bit, r2 = 0x4 << bit, mask = r1 | r2 | (has_s2 ? 0 : 0x318);
      add_insn(new disasm_insn_t("cm.mvsa01", match_cm_mvsa01 | r1, mask_cm_mvsa01 | mask, {&rvc_r1s, &rvc_r2s}));
      add_insn(new disasm_insn_t("cm.mvsa01", match_cm_mvsa01 | r2, mask_cm_mvsa01 | mask, {&rvc_r1s, &rvc_r2s}));
    }
  }

  if (ext_enabled(EXT_ZCMT)) {
    DISASM_INSN("cm.jt", cm_jalt, 0x380, {&rvcm_jt_index});
    DISASM_INSN("cm.jalt", cm_jalt, 0, {&rvcm_jt_index});
  }

  if (isa->has_any_vector() || !strict) {
    DISASM_INSN("vsetivli", vsetivli, 0, {&xrd, &zimm5, &v_vtype});
    DISASM_INSN("vsetvli", vsetvli, 0, {&xrd, &xrs1, &v_vtype});
    DEFINE_RTYPE(vsetvl);

    std::vector<const arg_t *> v_ld_unit = {&vd, &v_address, opt, &vm};
    std::vector<const arg_t *> v_st_unit = {&vs3, &v_address, opt, &vm};
    std::vector<const arg_t *> v_ld_stride = {&vd, &v_address, &xrs2, opt, &vm};
    std::vector<const arg_t *> v_st_stride = {&vs3, &v_address, &xrs2, opt, &vm};
    std::vector<const arg_t *> v_ld_index = {&vd, &v_address, &vs2, opt, &vm};
    std::vector<const arg_t *> v_st_index = {&vs3, &v_address, &vs2, opt, &vm};

    add_insn(new disasm_insn_t("vlm.v",  match_vlm_v,     mask_vlm_v, v_ld_unit));
    add_insn(new disasm_insn_t("vsm.v",  match_vsm_v,     mask_vsm_v, v_st_unit));

    // handle vector segment load/store
    for (size_t elt = 0; elt <= 7; ++elt) {
      const custom_fmt_t template_insn[] = {
        {match_vle8_v,   mask_vle8_v,   "vl%se%d.v",   v_ld_unit},
        {match_vse8_v,   mask_vse8_v,   "vs%se%d.v",   v_st_unit},

        {match_vluxei8_v, mask_vluxei8_v, "vlux%sei%d.v", v_ld_index},
        {match_vsuxei8_v, mask_vsuxei8_v, "vsux%sei%d.v", v_st_index},

        {match_vlse8_v,  mask_vlse8_v,  "vls%se%d.v",  v_ld_stride},
        {match_vsse8_v,  mask_vsse8_v,  "vss%se%d.v",  v_st_stride},

        {match_vloxei8_v, mask_vloxei8_v, "vlox%sei%d.v", v_ld_index},
        {match_vsoxei8_v, mask_vsoxei8_v, "vsox%sei%d.v", v_st_index},

        {match_vle8ff_v, mask_vle8ff_v, "vl%se%dff.v", v_ld_unit}
      };

      reg_t elt_map[] = {0x00000000, 0x00005000, 0x00006000, 0x00007000,
                         0x10000000, 0x10005000, 0x10006000, 0x10007000};

      for (unsigned nf = 0; nf <= 7; ++nf) {
        const auto seg_str = nf ? "seg" + std::to_string(nf + 1) : "";

        for (auto item : template_insn) {
          const reg_t match_nf = nf << 29;
          char buf[128];
          snprintf(buf, sizeof(buf), item.fmt, seg_str.c_str(), 8 << elt);
          add_insn(new disasm_insn_t(
            buf,
            ((item.match | match_nf) & ~mask_vldst) | elt_map[elt],
            item.mask | mask_nf,
            item.arg
            ));
        }
      }

      const custom_fmt_t template_insn2[] = {
        {match_vl1re8_v,   mask_vl1re8_v,   "vl%dre%d.v",   v_ld_unit},
      };

      for (reg_t i = 0, nf = 7; i < 4; i++, nf >>= 1) {
        for (auto item : template_insn2) {
          const reg_t match_nf = nf << 29;
          char buf[128];
          snprintf(buf, sizeof(buf), item.fmt, nf + 1, 8 << elt);
          add_insn(new disasm_insn_t(
            buf,
            item.match | match_nf | elt_map[elt],
            item.mask | mask_nf,
            item.arg
          ));
        }
      }
    }

    #define DISASM_ST_WHOLE_INSN(name, nf) \
      add_insn(new disasm_insn_t(#name, match_vs1r_v | (nf << 29), \
                                        mask_vs1r_v | mask_nf, \
                                        {&vs3, &v_address}));
    DISASM_ST_WHOLE_INSN(vs1r.v, 0);
    DISASM_ST_WHOLE_INSN(vs2r.v, 1);
    DISASM_ST_WHOLE_INSN(vs4r.v, 3);
    DISASM_ST_WHOLE_INSN(vs8r.v, 7);

    #undef DISASM_ST_WHOLE_INSN

    #define DEFINE_VECTOR_V(code) add_vector_v_insn(this, #code, match_##code, mask_##code)
    #define DEFINE_VECTOR_VV(code) add_vector_vv_insn(this, #code, match_##code, mask_##code)
    #define DEFINE_VECTOR_MULTIPLYADD_VV(code) add_vector_multiplyadd_vv_insn(this, #code, match_##code, mask_##code)
    #define DEFINE_VECTOR_VX(code) add_vector_vx_insn(this, #code, match_##code, mask_##code)
    #define DEFINE_VECTOR_MULTIPLYADD_VX(code) add_vector_multiplyadd_vx_insn(this, #code, match_##code, mask_##code)
    #define DEFINE_VECTOR_VF(code) add_vector_vf_insn(this, #code, match_##code, mask_##code)
    #define DEFINE_VECTOR_MULTIPLYADD_VF(code) add_vector_multiplyadd_vf_insn(this, #code, match_##code, mask_##code)
    #define DEFINE_VECTOR_VI(code) add_vector_vi_insn(this, #code, match_##code, mask_##code)
    #define DEFINE_VECTOR_VIU(code) add_vector_viu_insn(this, #code, match_##code, mask_##code)
    #define DEFINE_VECTOR_BDOTA(code) add_vector_bdota_insn(this, #code, match_##code, mask_##code)

    #define DISASM_OPIV_VXI_INSN(name, sign, suf) \
      DEFINE_VECTOR_VV(name##_##suf##v); \
      DEFINE_VECTOR_VX(name##_##suf##x); \
      if (sign) \
        DEFINE_VECTOR_VI(name##_##suf##i); \
      else \
        DEFINE_VECTOR_VIU(name##_##suf##i)

    #define DISASM_OPIV_VX__INSN(name, sign) \
      DEFINE_VECTOR_VV(name##_vv); \
      DEFINE_VECTOR_VX(name##_vx)

    #define DISASM_OPIV_MULTIPLYADD_VX__INSN(name, sign) \
      DEFINE_VECTOR_MULTIPLYADD_VV(name##_vv); \
      DEFINE_VECTOR_MULTIPLYADD_VX(name##_vx)

    #define DISASM_OPIV__XI_INSN(name, sign) \
      DEFINE_VECTOR_VX(name##_vx); \
      if (sign) \
        DEFINE_VECTOR_VI(name##_vi); \
      else \
        DEFINE_VECTOR_VIU(name##_vi)

    #define DISASM_OPIV_V___INSN(name, sign) DEFINE_VECTOR_VV(name##_vv)

    #define DISASM_OPIV_S___INSN(name, sign) DEFINE_VECTOR_VV(name##_vs)

    #define DISASM_OPIV_W___INSN(name, sign) \
      DEFINE_VECTOR_VV(name##_wv); \
      DEFINE_VECTOR_VX(name##_wx)

    #define DISASM_OPIV_M___INSN(name, sign) DEFINE_VECTOR_VV(name##_mm)

    #define DISASM_OPIV__X__INSN(name, sign) DEFINE_VECTOR_VX(name##_vx)

    #define DISASM_OPIV_MULTIPLYADD__X__INSN(name, sign) DEFINE_VECTOR_MULTIPLYADD_VX(name##_vx)

    #define DEFINE_VECTOR_VVM(name) \
      add_vector_vvm_insn(this, #name, match_##name, mask_##name | mask_vm)

    #define DEFINE_VECTOR_VXM(name) \
      add_vector_vxm_insn(this, #name, match_##name, mask_##name | mask_vm)

    #define DEFINE_VECTOR_VIM(name) \
      add_vector_vim_insn(this, #name, match_##name, mask_##name | mask_vm)

    #define DISASM_OPIV_VXIM_INSN(name) \
      DEFINE_VECTOR_VVM(name##_vvm); \
      DEFINE_VECTOR_VXM(name##_vxm); \
      DEFINE_VECTOR_VIM(name##_vim)

    #define DISASM_OPIV_VX_M_INSN(name) \
      DEFINE_VECTOR_VVM(name##_vvm); \
      DEFINE_VECTOR_VXM(name##_vxm)

    //OPFVV/OPFVF
    //0b00_0000
    DISASM_OPIV_VXI_INSN(vadd,         1, v);
    DISASM_OPIV_VX__INSN(vsub,         1);
    DISASM_OPIV__XI_INSN(vrsub,        1);
    DISASM_OPIV_VX__INSN(vminu,        0);
    DISASM_OPIV_VX__INSN(vmin,         1);
    DISASM_OPIV_VX__INSN(vmaxu,        1);
    DISASM_OPIV_VX__INSN(vmax,         0);
    DISASM_OPIV_VXI_INSN(vand,         1, v);
    DISASM_OPIV_VXI_INSN(vor,          1, v);
    DISASM_OPIV_VXI_INSN(vxor,         1, v);
    DISASM_OPIV_VXI_INSN(vrgather,     0, v);
    DISASM_OPIV_V___INSN(vrgatherei16, 0);
    DISASM_OPIV__XI_INSN(vslideup,     0);
    DISASM_OPIV__XI_INSN(vslidedown,   0);

    //0b01_0000
    DISASM_OPIV_VXIM_INSN(vadc);
    DISASM_OPIV_VX_M_INSN(vsbc);
    DISASM_OPIV_VXIM_INSN(vmadc);
    DISASM_OPIV_VXI_INSN(vmadc, 1, v);
    DISASM_OPIV_VX_M_INSN(vmsbc);
    DISASM_OPIV_VX__INSN(vmsbc, 1);
    DISASM_OPIV_VXIM_INSN(vmerge);
    DISASM_INSN("vmv.v.i", vmv_v_i, 0, {&vd, &v_simm5});
    DISASM_INSN("vmv.v.v", vmv_v_v, 0, {&vd, &vs1});
    DISASM_INSN("vmv.v.x", vmv_v_x, 0, {&vd, &xrs1});
    DISASM_OPIV_VXI_INSN(vmseq,     1, v);
    DISASM_OPIV_VXI_INSN(vmsne,     1, v);
    DISASM_OPIV_VX__INSN(vmsltu,    0);
    DISASM_OPIV_VX__INSN(vmslt,     1);
    DISASM_OPIV_VXI_INSN(vmsleu,    1, v);
    DISASM_OPIV_VXI_INSN(vmsle,     1, v);
    DISASM_OPIV__XI_INSN(vmsgtu,    1);
    DISASM_OPIV__XI_INSN(vmsgt,     1);

    //0b10_0000
    DISASM_OPIV_VXI_INSN(vsaddu,    1, v);
    DISASM_OPIV_VXI_INSN(vsadd,     1, v);
    DISASM_OPIV_VX__INSN(vssubu,    0);
    DISASM_OPIV_VX__INSN(vssub,     1);
    DISASM_OPIV_VXI_INSN(vsll,      0, v);
    DISASM_INSN("vmv1r.v", vmv1r_v, 0, {&vd, &vs2});
    DISASM_INSN("vmv2r.v", vmv2r_v, 0, {&vd, &vs2});
    DISASM_INSN("vmv4r.v", vmv4r_v, 0, {&vd, &vs2});
    DISASM_INSN("vmv8r.v", vmv8r_v, 0, {&vd, &vs2});
    DISASM_OPIV_VX__INSN(vsmul,     1);
    DISASM_OPIV_VXI_INSN(vsrl,      0, v);
    DISASM_OPIV_VXI_INSN(vsra,      0, v);
    DISASM_OPIV_VXI_INSN(vssrl,     0, v);
    DISASM_OPIV_VXI_INSN(vssra,     0, v);
    DISASM_OPIV_VXI_INSN(vnsrl,     0, w);
    DISASM_OPIV_VXI_INSN(vnsra,     0, w);
    DISASM_OPIV_VXI_INSN(vnclipu,   0, w);
    DISASM_OPIV_VXI_INSN(vnclip,    0, w);

    //0b11_0000
    DISASM_OPIV_S___INSN(vwredsumu, 0);
    DISASM_OPIV_S___INSN(vwredsum,  1);

    //OPMVV/OPMVX
    //0b00_0000
    DISASM_OPIV_VX__INSN(vaaddu,    0);
    DISASM_OPIV_VX__INSN(vaadd,     0);
    DISASM_OPIV_VX__INSN(vasubu,    0);
    DISASM_OPIV_VX__INSN(vasub,     0);

    DISASM_OPIV_S___INSN(vredsum,   1);
    DISASM_OPIV_S___INSN(vredand,   1);
    DISASM_OPIV_S___INSN(vredor,    1);
    DISASM_OPIV_S___INSN(vredxor,   1);
    DISASM_OPIV_S___INSN(vredminu,  0);
    DISASM_OPIV_S___INSN(vredmin,   1);
    DISASM_OPIV_S___INSN(vredmaxu,  0);
    DISASM_OPIV_S___INSN(vredmax,   1);
    DISASM_OPIV__X__INSN(vslide1up,  1);
    DISASM_OPIV__X__INSN(vslide1down,1);

    //0b01_0000
    //VWXUNARY0
    DISASM_INSN("vmv.x.s", vmv_x_s, 0, {&xrd, &vs2});
    DISASM_INSN("vcpop.m", vcpop_m, 0, {&xrd, &vs2, opt, &vm});
    DISASM_INSN("vfirst.m", vfirst_m, 0, {&xrd, &vs2, opt, &vm});

    //VRXUNARY0
    DISASM_INSN("vmv.s.x", vmv_s_x, 0, {&vd, &xrs1});

    //VXUNARY0
    DEFINE_VECTOR_V(vzext_vf2);
    DEFINE_VECTOR_V(vsext_vf2);
    DEFINE_VECTOR_V(vzext_vf4);
    DEFINE_VECTOR_V(vsext_vf4);
    DEFINE_VECTOR_V(vzext_vf8);
    DEFINE_VECTOR_V(vsext_vf8);

    //VMUNARY0
    DEFINE_VECTOR_V(vmsbf_m);
    DEFINE_VECTOR_V(vmsof_m);
    DEFINE_VECTOR_V(vmsif_m);
    DEFINE_VECTOR_V(viota_m);
    DISASM_INSN("vid.v", vid_v, 0, {&vd, opt, &vm});

    DISASM_INSN("vid.v", vid_v, 0, {&vd, opt, &vm});

    DISASM_INSN("vcompress.vm", vcompress_vm, 0, {&vd, &vs2, &vs1});

    DISASM_OPIV_M___INSN(vmandn,    1);
    DISASM_OPIV_M___INSN(vmand,     1);
    DISASM_OPIV_M___INSN(vmor,      1);
    DISASM_OPIV_M___INSN(vmxor,     1);
    DISASM_OPIV_M___INSN(vmorn,     1);
    DISASM_OPIV_M___INSN(vmnand,    1);
    DISASM_OPIV_M___INSN(vmnor,     1);
    DISASM_OPIV_M___INSN(vmxnor,    1);

    //0b10_0000
    DISASM_OPIV_VX__INSN(vdivu,     0);
    DISASM_OPIV_VX__INSN(vdiv,      1);
    DISASM_OPIV_VX__INSN(vremu,     0);
    DISASM_OPIV_VX__INSN(vrem,      1);
    DISASM_OPIV_VX__INSN(vmulhu,    0);
    DISASM_OPIV_VX__INSN(vmul,      1);
    DISASM_OPIV_VX__INSN(vmulhsu,   0);
    DISASM_OPIV_VX__INSN(vmulh,     1);
    DISASM_OPIV_MULTIPLYADD_VX__INSN(vmadd,     1);
    DISASM_OPIV_MULTIPLYADD_VX__INSN(vnmsub,    1);
    DISASM_OPIV_MULTIPLYADD_VX__INSN(vmacc,     1);
    DISASM_OPIV_MULTIPLYADD_VX__INSN(vnmsac,    1);

    //0b11_0000
    DISASM_OPIV_VX__INSN(vwaddu,    0);
    DISASM_OPIV_VX__INSN(vwadd,     1);
    DISASM_OPIV_VX__INSN(vwsubu,    0);
    DISASM_OPIV_VX__INSN(vwsub,     1);
    DISASM_OPIV_W___INSN(vwaddu,    0);
    DISASM_OPIV_W___INSN(vwadd,     1);
    DISASM_OPIV_W___INSN(vwsubu,    0);
    DISASM_OPIV_W___INSN(vwsub,     1);
    DISASM_OPIV_VX__INSN(vwmulu,    0);
    DISASM_OPIV_VX__INSN(vwmulsu,   0);
    DISASM_OPIV_VX__INSN(vwmul,     1);
    DISASM_OPIV_MULTIPLYADD_VX__INSN(vwmaccu,   0);
    DISASM_OPIV_MULTIPLYADD_VX__INSN(vwmacc,    1);
    DISASM_OPIV_MULTIPLYADD__X__INSN(vwmaccus,  1);
    DISASM_OPIV_MULTIPLYADD_VX__INSN(vwmaccsu,  0);

    if (ext_enabled(EXT_ZVDOT4A)) {
      DISASM_OPIV_VX__INSN(vdot4a,   0);
      DISASM_OPIV_VX__INSN(vdot4au,  0);
      DISASM_OPIV_VX__INSN(vdot4asu, 0);
      DISASM_OPIV__X__INSN(vdot4aus, 0);
    }

    if (ext_enabled(EXT_ZVQWBDOTA8I) || ext_enabled(EXT_ZVQWBDOTA16I)) {
      DEFINE_VECTOR_BDOTA(vqwbdotau_vv);
      DEFINE_VECTOR_BDOTA(vqwbdotas_vv);
    }

    if (ext_enabled(EXT_ZVFQWBDOTA8F)) {
      DEFINE_VECTOR_BDOTA(vfqwbdota_vv);
      DEFINE_VECTOR_BDOTA(vfqwbdota_alt_vv);
    }

    if (ext_enabled(EXT_ZVFWBDOTA16BF)) {
      DEFINE_VECTOR_BDOTA(vfwbdota_vv);
    }

    if (ext_enabled(EXT_ZVFBDOTA32F)) {
      DEFINE_VECTOR_BDOTA(vfbdota_vv);
    }

    if (ext_enabled(EXT_ZVQWDOTA8I) || ext_enabled(EXT_ZVQWDOTA16I)) {
      DEFINE_VECTOR_VV(vqwdotau_vv);
      DEFINE_VECTOR_VV(vqwdotas_vv);
    }

    if (ext_enabled(EXT_ZVFQWDOTA8F)) {
      DEFINE_VECTOR_VV(vfqwdota_vv);
      DEFINE_VECTOR_VV(vfqwdota_alt_vv);
    }

    if (ext_enabled(EXT_ZVFWDOTA16BF)) {
      DEFINE_VECTOR_VV(vfwdota_vv);
    }

    #undef DISASM_OPIV_VXI_INSN
    #undef DISASM_OPIV_VX__INSN
    #undef DISASM_OPIV__XI_INSN
    #undef DISASM_OPIV_V___INSN
    #undef DISASM_OPIV_S___INSN
    #undef DISASM_OPIV_W___INSN
    #undef DISASM_OPIV_M___INSN
    #undef DISASM_OPIV__X__INSN
    #undef DISASM_OPIV_VXIM_INSN
    #undef DISASM_OPIV_VX_M_INSN

    #define DISASM_OPIV_VF_INSN(name) \
      DEFINE_VECTOR_VV(name##_vv); \
      DEFINE_VECTOR_VF(name##_vf)

    #define DISASM_OPIV_MULTIPLYADD_VF_INSN(name) \
      DEFINE_VECTOR_MULTIPLYADD_VV(name##_vv); \
      DEFINE_VECTOR_MULTIPLYADD_VF(name##_vf)

    #define DISASM_OPIV_WF_INSN(name) \
      DEFINE_VECTOR_VV(name##_wv); \
      DEFINE_VECTOR_VF(name##_wf)

    #define DISASM_OPIV_S__INSN(name) \
      DEFINE_VECTOR_VV(name##_vs)

    #define DISASM_OPIV__F_INSN(name) \
      DEFINE_VECTOR_VF(name##_vf)

    #define DISASM_VFUNARY0_INSN(name, suf) \
      DEFINE_VECTOR_V(name##cvt_rtz_xu_f_##suf); \
      DEFINE_VECTOR_V(name##cvt_rtz_x_f_##suf); \
      DEFINE_VECTOR_V(name##cvt_xu_f_##suf); \
      DEFINE_VECTOR_V(name##cvt_x_f_##suf); \
      DEFINE_VECTOR_V(name##cvt_f_xu_##suf); \
      DEFINE_VECTOR_V(name##cvt_f_x_##suf)

    //OPFVV/OPFVF
    //0b00_0000
    DISASM_OPIV_VF_INSN(vfadd);
    DISASM_OPIV_S__INSN(vfredusum);
    DISASM_OPIV_VF_INSN(vfsub);
    DISASM_OPIV_S__INSN(vfredosum);
    DISASM_OPIV_VF_INSN(vfmin);
    DISASM_OPIV_S__INSN(vfredmin);
    DISASM_OPIV_VF_INSN(vfmax);
    DISASM_OPIV_S__INSN(vfredmax);
    DISASM_OPIV_VF_INSN(vfsgnj);
    DISASM_OPIV_VF_INSN(vfsgnjn);
    DISASM_OPIV_VF_INSN(vfsgnjx);
    DISASM_INSN("vfmv.f.s", vfmv_f_s, 0, {&frd, &vs2});
    DISASM_INSN("vfmv.s.f", vfmv_s_f, mask_vfmv_s_f, {&vd, &frs1});
    DISASM_OPIV__F_INSN(vfslide1up);
    DISASM_OPIV__F_INSN(vfslide1down);

    //0b01_0000
    DISASM_INSN("vfmerge.vfm", vfmerge_vfm, 0, {&vd, &vs2, &frs1, &v0});
    DISASM_INSN("vfmv.v.f", vfmv_v_f, 0, {&vd, &frs1});
    DISASM_OPIV_VF_INSN(vmfeq);
    DISASM_OPIV_VF_INSN(vmfle);
    DISASM_OPIV_VF_INSN(vmflt);
    DISASM_OPIV_VF_INSN(vmfne);
    DISASM_OPIV__F_INSN(vmfgt);
    DISASM_OPIV__F_INSN(vmfge);

    //0b10_0000
    DISASM_OPIV_VF_INSN(vfdiv);
    DISASM_OPIV__F_INSN(vfrdiv);

    //vfunary0
    DISASM_VFUNARY0_INSN(vf,  v);
    DISASM_VFUNARY0_INSN(vfw, v);
    DEFINE_VECTOR_V(vfwcvt_f_f_v);

    DISASM_VFUNARY0_INSN(vfn, w);
    DEFINE_VECTOR_V(vfncvt_f_f_w);
    DEFINE_VECTOR_V(vfncvt_rod_f_f_w);

    //vfunary1
    DEFINE_VECTOR_V(vfsqrt_v);
    DEFINE_VECTOR_V(vfrsqrt7_v);
    DEFINE_VECTOR_V(vfrec7_v);
    DEFINE_VECTOR_V(vfclass_v);

    DISASM_OPIV_VF_INSN(vfmul);
    DISASM_OPIV__F_INSN(vfrsub);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfmadd);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfnmadd);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfmsub);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfnmsub);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfmacc);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfnmacc);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfmsac);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfnmsac);

    //0b11_0000
    DISASM_OPIV_VF_INSN(vfwadd);
    DISASM_OPIV_S__INSN(vfwredusum);
    DISASM_OPIV_VF_INSN(vfwsub);
    DISASM_OPIV_S__INSN(vfwredosum);
    DISASM_OPIV_WF_INSN(vfwadd);
    DISASM_OPIV_WF_INSN(vfwsub);
    DISASM_OPIV_VF_INSN(vfwmul);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfwmacc);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfwnmacc);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfwmsac);
    DISASM_OPIV_MULTIPLYADD_VF_INSN(vfwnmsac);

    #undef DISASM_OPIV_VF_INSN
    #undef DISASM_OPIV__F_INSN
    #undef DISASM_OPIV_S__INSN
    #undef DISASM_OPIV_W__INSN
    #undef DISASM_VFUNARY0_INSN
  }

  if (ext_enabled(EXT_ZVFOFP4MIN)) {
    DEFINE_VECTOR_V(vfext_vf2);
  }

  if (ext_enabled(EXT_ZVFOFP8MIN)) {
    DEFINE_VECTOR_V(vfncvt_f_f_q);
    DEFINE_VECTOR_V(vfncvt_sat_f_f_q);
    DEFINE_VECTOR_V(vfncvtbf16_sat_f_f_w);
  }

  if (ext_enabled(EXT_ZVFBFMIN)) {
    DEFINE_VECTOR_V(vfncvtbf16_f_f_w);
    DEFINE_VECTOR_V(vfwcvtbf16_f_f_v);
  }

  if (ext_enabled(EXT_ZVFBFWMA)) {
    DEFINE_VECTOR_MULTIPLYADD_VV(vfwmaccbf16_vv);
    DEFINE_VECTOR_MULTIPLYADD_VF(vfwmaccbf16_vf);
  }

  if (ext_enabled(EXT_ZMMUL)) {
    DEFINE_RTYPE(mul);
    DEFINE_RTYPE(mulh);
    DEFINE_RTYPE(mulhu);
    DEFINE_RTYPE(mulhsu);

    if (xlen_eq(64))
      DEFINE_RTYPE(mulw);
  }

  if (ext_enabled(EXT_ZICBOM)) {
    DISASM_INSN("cbo.clean", cbo_clean, 0, {&base_only_address});
    DISASM_INSN("cbo.flush", cbo_flush, 0, {&base_only_address});
    DISASM_INSN("cbo.inval", cbo_inval, 0, {&base_only_address});
  }

  if (ext_enabled(EXT_ZICBOZ)) {
    DISASM_INSN("cbo.zero", cbo_zero, 0, {&base_only_address});
  }

  if (ext_enabled(EXT_ZICOND)) {
    DEFINE_RTYPE(czero_eqz);
    DEFINE_RTYPE(czero_nez);
  }

  if (ext_enabled(EXT_ZIMOP)) {
    #define DISASM_MOP_R(name, rs1, rd) \
      add_insn(new disasm_insn_t(#name, match_##name | (rs1 << 15) | (rd << 7), \
                                        0xFFFFFFFF, {&xrd, &xrs1}));

    #define DISASM_MOP_RR(name, rs1, rd, rs2) \
      add_insn(new disasm_insn_t(#name, match_##name | (rs1 << 15) | (rd << 7) | (rs2 << 20), \
                                        0xFFFFFFFF, {&xrd, &xrs1, &xrs2}));
    DEFINE_R1TYPE(mop_r_0);
    DEFINE_R1TYPE(mop_r_1);
    DEFINE_R1TYPE(mop_r_2);
    DEFINE_R1TYPE(mop_r_3);
    DEFINE_R1TYPE(mop_r_4);
    DEFINE_R1TYPE(mop_r_5);
    DEFINE_R1TYPE(mop_r_6);
    DEFINE_R1TYPE(mop_r_7);
    DEFINE_R1TYPE(mop_r_8);
    DEFINE_R1TYPE(mop_r_9);
    DEFINE_R1TYPE(mop_r_10);
    DEFINE_R1TYPE(mop_r_11);
    DEFINE_R1TYPE(mop_r_12);
    DEFINE_R1TYPE(mop_r_13);
    DEFINE_R1TYPE(mop_r_14);
    DEFINE_R1TYPE(mop_r_15);
    DEFINE_R1TYPE(mop_r_16);
    DEFINE_R1TYPE(mop_r_17);
    DEFINE_R1TYPE(mop_r_18);
    DEFINE_R1TYPE(mop_r_19);
    DEFINE_R1TYPE(mop_r_20);
    DEFINE_R1TYPE(mop_r_21);
    DEFINE_R1TYPE(mop_r_22);
    DEFINE_R1TYPE(mop_r_23);
    DEFINE_R1TYPE(mop_r_24);
    DEFINE_R1TYPE(mop_r_25);
    DEFINE_R1TYPE(mop_r_26);
    DEFINE_R1TYPE(mop_r_27);
    if (!ext_enabled_strict(EXT_ZICFISS)) {
      DEFINE_R1TYPE(mop_r_28);
    } else {
      // Add code points of mop_r_28 not used by Zicfiss
      for (unsigned rd_val = 0; rd_val <= 31; ++rd_val)
        for (unsigned rs1_val = 0; rs1_val <= 31; ++rs1_val)
          if ((rd_val != 0 && rs1_val !=0) || (rd_val == 0 && !(rs1_val == 1 || rs1_val == 5)))
            DISASM_MOP_R(mop_r_28, rs1_val, rd_val);
    }
    DEFINE_R1TYPE(mop_r_29);
    DEFINE_R1TYPE(mop_r_30);
    DEFINE_R1TYPE(mop_r_31);
    DEFINE_RTYPE(mop_rr_0);
    DEFINE_RTYPE(mop_rr_1);
    DEFINE_RTYPE(mop_rr_2);
    DEFINE_RTYPE(mop_rr_3);
    DEFINE_RTYPE(mop_rr_4);
    DEFINE_RTYPE(mop_rr_5);
    DEFINE_RTYPE(mop_rr_6);
    if (!ext_enabled_strict(EXT_ZICFISS)) {
      DEFINE_RTYPE(mop_rr_7);
    } else {
      // Add code points of mop_rr_7 not used by Zicfiss
      for (unsigned rd_val = 0; rd_val <= 31; ++rd_val)
        for (unsigned rs1_val = 0; rs1_val <= 31; ++rs1_val)
          for (unsigned rs2_val = 0; rs2_val <= 31; ++rs2_val)
            if ((rs2_val != 1 && rs2_val != 5) || rd_val != 0 || rs1_val != 0)
              DISASM_MOP_RR(mop_rr_7, rs1_val, rd_val, rs2_val);
    }
  }

  if (ext_enabled(EXT_ZCMOP)) {
    if (!ext_enabled_strict(EXT_ZICFISS))
      DISASM_INSN("c.mop.1", c_mop_1, 0, {});
    DISASM_INSN("c.mop.3", c_mop_3, 0, {});
    if (!ext_enabled_strict(EXT_ZICFISS))
      DISASM_INSN("c.mop.5", c_mop_5, 0, {});
    DISASM_INSN("c.mop.7", c_mop_7, 0, {});
    DISASM_INSN("c.mop.9", c_mop_9, 0, {});
    DISASM_INSN("c.mop.11", c_mop_11, 0, {});
    DISASM_INSN("c.mop.13", c_mop_13, 0, {});
    DISASM_INSN("c.mop.15", c_mop_15, 0, {});
  }

  if ((ext_enabled(EXT_ZKND) || ext_enabled(EXT_ZKNE)) && xlen_eq(64)) {
    DISASM_INSN("aes64ks1i", aes64ks1i, 0, {&xrd, &xrs1, &rcon});
    DEFINE_RTYPE(aes64ks2);
  }

  if (ext_enabled(EXT_ZKND)) {
    if (xlen_eq(64)) {
      DEFINE_RTYPE(aes64ds);
      DEFINE_RTYPE(aes64dsm);
      DEFINE_R1TYPE(aes64im);
    }

    if (xlen_eq(32)) {
      DISASM_INSN("aes32dsi", aes32dsi, 0, {&xrd, &xrs1, &xrs2, &bs});
      DISASM_INSN("aes32dsmi", aes32dsmi, 0, {&xrd, &xrs1, &xrs2, &bs});
    }
  }

  if (ext_enabled(EXT_ZKNE)) {
    if (xlen_eq(64)) {
      DEFINE_RTYPE(aes64es);
      DEFINE_RTYPE(aes64esm);
    }

    if (xlen_eq(32)) {
      DISASM_INSN("aes32esi", aes32esi, 0, {&xrd, &xrs1, &xrs2, &bs});
      DISASM_INSN("aes32esmi", aes32esmi, 0, {&xrd, &xrs1, &xrs2, &bs});
    }
  }

  if (ext_enabled(EXT_ZKNH)) {
    DEFINE_R1TYPE(sha256sig0);
    DEFINE_R1TYPE(sha256sig1);
    DEFINE_R1TYPE(sha256sum0);
    DEFINE_R1TYPE(sha256sum1);

    if (xlen_eq(64)) {
      DEFINE_R1TYPE(sha512sig0);
      DEFINE_R1TYPE(sha512sig1);
      DEFINE_R1TYPE(sha512sum0);
      DEFINE_R1TYPE(sha512sum1);
    }

    if (xlen_eq(32)) {
      DEFINE_RTYPE(sha512sig0h);
      DEFINE_RTYPE(sha512sig0l);
      DEFINE_RTYPE(sha512sig1h);
      DEFINE_RTYPE(sha512sig1l);
      DEFINE_RTYPE(sha512sum0r);
      DEFINE_RTYPE(sha512sum1r);
    }
  }

  if (ext_enabled(EXT_ZKSED)) {
    DISASM_INSN("sm4ed", sm4ed, 0, {&xrd, &xrs1, &xrs2, &bs});
    DISASM_INSN("sm4ks", sm4ks, 0, {&xrd, &xrs1, &xrs2, &bs});
  }

  if (ext_enabled(EXT_ZKSH)) {
    DEFINE_R1TYPE(sm3p0);
    DEFINE_R1TYPE(sm3p1);
  }

  if (ext_enabled(EXT_ZVABD)) {
    DEFINE_VECTOR_VV(vabd_vv);
    DEFINE_VECTOR_VX(vabd_vx);
    DEFINE_VECTOR_VV(vabdu_vv);
    DEFINE_VECTOR_VX(vabdu_vx);
    DEFINE_VECTOR_VV(vwabda_vv);
    DEFINE_VECTOR_VX(vwabda_vx);
    DEFINE_VECTOR_VV(vwabdau_vv);
    DEFINE_VECTOR_VX(vwabdau_vx);
  }

  if (ext_enabled(EXT_ZVZIP)) {
    DEFINE_VECTOR_VV(vzip_vv);
    DEFINE_VECTOR_V(vunzipe_v);
    DEFINE_VECTOR_V(vunzipo_v);
    DEFINE_VECTOR_VV(vpaire_vv);
    DEFINE_VECTOR_VV(vpairo_vv);
  }

#define DEFINE_VECTOR_VIU_ZIMM6(code) \
  add_vector_viu_z6_insn(this, #code, match_##code, mask_##code)
#define DISASM_VECTOR_VV_VX(name) \
  DEFINE_VECTOR_VV(name##_vv); \
  DEFINE_VECTOR_VX(name##_vx)
#define DISASM_VECTOR_VV_VX_VIU(name) \
  DEFINE_VECTOR_VV(name##_vv); \
  DEFINE_VECTOR_VX(name##_vx); \
  DEFINE_VECTOR_VIU(name##_vi)
#define DISASM_VECTOR_VV_VX_VIU_ZIMM6(name) \
  DEFINE_VECTOR_VV(name##_vv); \
  DEFINE_VECTOR_VX(name##_vx); \
  DEFINE_VECTOR_VIU_ZIMM6(name##_vi)

  if (ext_enabled(EXT_ZVKB)) {
    DISASM_VECTOR_VV_VX(vandn);
    DEFINE_VECTOR_V(vbrev8_v);
    DEFINE_VECTOR_V(vrev8_v);
    DISASM_VECTOR_VV_VX(vrol);
    DISASM_VECTOR_VV_VX_VIU_ZIMM6(vror);
  }

  if (ext_enabled(EXT_ZVBB)) {
    DEFINE_VECTOR_V(vbrev_v);
    DEFINE_VECTOR_V(vclz_v);
    DEFINE_VECTOR_V(vctz_v);
    DEFINE_VECTOR_V(vcpop_v);
    DISASM_VECTOR_VV_VX_VIU(vwsll);
  }

#undef DEFINE_VECTOR_VIU_ZIMM6
#undef DISASM_VECTOR_VV_VX
#undef DISASM_VECTOR_VV_VX_VIU
#undef DISASM_VECTOR_VV_VX_VIU_ZIMM6

  if (ext_enabled(EXT_ZVBC)) {
#define DISASM_VECTOR_VV_VX(name) \
    DEFINE_VECTOR_VV(name##_vv); \
    DEFINE_VECTOR_VX(name##_vx)

    DISASM_VECTOR_VV_VX(vclmul);
    DISASM_VECTOR_VV_VX(vclmulh);

#undef DISASM_VECTOR_VV_VX
  }

  if (ext_enabled(EXT_ZVKG)) {
    // Despite its suffix, the vgmul.vv instruction
    // is really ".v", with the form "vgmul.vv vd, vs2".
    DEFINE_VECTOR_V(vgmul_vv);
    DEFINE_VECTOR_VV(vghsh_vv);
  }

  if (ext_enabled(EXT_ZVKNED)) {
    // Despite their suffixes, the vaes*.{vv,vs} instructions
    // are really ".v", with the form "<op>.{vv,vs} vd, vs2".
#define DISASM_VECTOR_VV_VS(name) \
    DEFINE_VECTOR_V(name##_vv); \
    DEFINE_VECTOR_V(name##_vs)

    DISASM_VECTOR_VV_VS(vaesdm);
    DISASM_VECTOR_VV_VS(vaesdf);
    DISASM_VECTOR_VV_VS(vaesem);
    DISASM_VECTOR_VV_VS(vaesef);

    DEFINE_VECTOR_V(vaesz_vs);
    DEFINE_VECTOR_VIU(vaeskf1_vi);
    DEFINE_VECTOR_VIU(vaeskf2_vi);
#undef DISASM_VECTOR_VV_VS
  }

  if (ext_enabled(EXT_ZVKNHA) || ext_enabled(EXT_ZVKNHB)) {
    DEFINE_VECTOR_VV(vsha2ms_vv);
    DEFINE_VECTOR_VV(vsha2ch_vv);
    DEFINE_VECTOR_VV(vsha2cl_vv);
  }

  if (ext_enabled(EXT_ZVKSED)) {
    DEFINE_VECTOR_VIU(vsm4k_vi);
    // Despite their suffixes, the vsm4r.{vv,vs} instructions
    // are really ".v", with the form "vsm4r.{vv,vs} vd, vs2".
    DEFINE_VECTOR_V(vsm4r_vv);
    DEFINE_VECTOR_V(vsm4r_vs);
  }

  if (ext_enabled(EXT_ZVKSH)) {
    DEFINE_VECTOR_VIU(vsm3c_vi);
    DEFINE_VECTOR_VV(vsm3me_vv);
  }

  if (ext_enabled(EXT_ZALASR)) {
    // A load-acquire/store-release with both aq and rl set is <name>.aqrl.
    #define DEFINE_ZALASR(name, code, ...) \
      add_insn(new disasm_insn_t(name ".aqrl", match_##code | (0x3 << 25), mask_##code | (0x3 << 25), __VA_ARGS__)); \
      DISASM_INSN(#code, code, 0, __VA_ARGS__)
    DEFINE_ZALASR("lb", lb_aq, {&xrd, &base_only_address});
    DEFINE_ZALASR("lh", lh_aq, {&xrd, &base_only_address});
    DEFINE_ZALASR("lw", lw_aq, {&xrd, &base_only_address});
    DEFINE_ZALASR("sb", sb_rl, {&xrs2, &base_only_address});
    DEFINE_ZALASR("sh", sh_rl, {&xrs2, &base_only_address});
    DEFINE_ZALASR("sw", sw_rl, {&xrs2, &base_only_address});
    if (xlen_eq(64)) {
      DEFINE_ZALASR("ld", ld_aq, {&xrd, &base_only_address});
      DEFINE_ZALASR("sd", sd_rl, {&xrs2, &base_only_address});
    }
    #undef DEFINE_ZALASR
  }

  if (ext_enabled(EXT_ZICFISS)) {
    DISASM_INSN("sspush", sspush_x1, 0, {&xrs2});
    DISASM_INSN("sspush", sspush_x5, 0, {&xrs2});
    DISASM_INSN("sspopchk", sspopchk_x1, 0, {&xrs1});
    DISASM_INSN("sspopchk", sspopchk_x5, 0, {&xrs1});
    DISASM_INSN("ssrdp", ssrdp, 0, {&xrd});
    DEFINE_XAMO(ssamoswap_w);

    if (xlen_eq(64))
      DEFINE_XAMO(ssamoswap_d)

    if (ext_enabled(EXT_ZCA)) {
      DISASM_INSN("c.sspush", c_sspush_x1, 0, {&rvc_ra});
      DISASM_INSN("c.sspopchk", c_sspopchk_x5, 0, {&rvc_t0});
    }
  }

  // P-extension (Packed SIMD) instructions
  if (ext_enabled('P')) {
    // R-type instructions (rd, rs1, rs2) - RV32 only (share opcode with RV64 packed-word)
    if (xlen_eq(32)) {
      DEFINE_RTYPE(aadd);
      DEFINE_RTYPE(aaddu);
      DEFINE_RTYPE(asub);
      DEFINE_RTYPE(asubu);
      DEFINE_RTYPE(mseq);
      DEFINE_RTYPE(mslt);
      DEFINE_RTYPE(msltu);
    }
    // RV32/RV64 common instructions
    DEFINE_RTYPE_PAIR(addd);
    DEFINE_RTYPE_PAIR(subd);
    DEFINE_RTYPE(merge);
    DEFINE_RTYPE(mvm);
    DEFINE_RTYPE(mvmn);
    // Type 2: rs1p - Narrowing instructions (rd normal, rs1p is pair, rs2 normal/scalar)
    DEFINE_RTYPE_RS1P(nclip);
    DEFINE_RTYPE_RS1P(nclipr);
    DEFINE_RTYPE_RS1P(nclipu);
    DEFINE_RTYPE_RS1P(nclipru);
    DEFINE_RTYPE_RS1P(nsra);
    DEFINE_RTYPE_RS1P(nsrar);
    DEFINE_RTYPE_RS1P(nsrl);
    // RV32-only instructions (share opcode with RV64 packed-word)
    if (xlen_eq(32)) {
      DEFINE_RTYPE(sadd);
      DEFINE_RTYPE(saddu);
      DEFINE_RTYPE(ssub);
      DEFINE_RTYPE(ssubu);
      DEFINE_RTYPE(ssh1sadd);
      DEFINE_RTYPE(ssha);
      DEFINE_RTYPE(sshar);
      DEFINE_RTYPE(sshl);
      DEFINE_RTYPE(sshlr);
    }
    DEFINE_RTYPE_PAIR(sha);
    DEFINE_RTYPE_PAIR(shar);
    DEFINE_RTYPE(slx);
    DEFINE_RTYPE(srx);
    // Type 1: rdp - Widening instructions (rdp is pair, rs1/rs2 normal)
    DEFINE_RTYPE_RDP(wadd);
    DEFINE_RTYPE_RDP(wadda);
    DEFINE_RTYPE_RDP(waddu);
    DEFINE_RTYPE_RDP(waddau);
    DEFINE_RTYPE_RDP(wsub);
    DEFINE_RTYPE_RDP(wsuba);
    DEFINE_RTYPE_RDP(wsubu);
    DEFINE_RTYPE_RDP(wsubau);
    DEFINE_RTYPE_RDP(wsll);
    DEFINE_RTYPE_RDP(wsla);
    DEFINE_RTYPE_RDP(wmul);
    DEFINE_RTYPE_RDP(wmulu);
    DEFINE_RTYPE_RDP(wmulsu);
    DEFINE_RTYPE_RDP(wmacc);
    DEFINE_RTYPE_RDP(wmaccu);
    DEFINE_RTYPE_RDP(wmaccsu);

    // R-type mac/mul instructions with element selection (RV32 only - share opcode with RV64 packed-word)
    if (xlen_eq(32)) {
      DEFINE_RTYPE(macc_h00);
      DEFINE_RTYPE(macc_h01);
      DEFINE_RTYPE(macc_h11);
      DEFINE_RTYPE(maccu_h00);
      DEFINE_RTYPE(maccu_h01);
      DEFINE_RTYPE(maccu_h11);
      DEFINE_RTYPE(maccsu_h00);
      DEFINE_RTYPE(maccsu_h11);
      DEFINE_RTYPE(mul_h00);
      DEFINE_RTYPE(mul_h01);
      DEFINE_RTYPE(mul_h11);
      DEFINE_RTYPE(mulu_h00);
      DEFINE_RTYPE(mulu_h01);
      DEFINE_RTYPE(mulu_h11);
      DEFINE_RTYPE(mulsu_h00);
      DEFINE_RTYPE(mulsu_h11);
      DEFINE_RTYPE(mulh_h0);
      DEFINE_RTYPE(mulh_h1);
      DEFINE_RTYPE(mulhsu_h0);
      DEFINE_RTYPE(mulhsu_h1);
      DEFINE_RTYPE(mulhr);
      DEFINE_RTYPE(mulhru);
      DEFINE_RTYPE(mulhrsu);
      DEFINE_RTYPE(mulq);
      DEFINE_RTYPE(mulqr);
      DEFINE_RTYPE(mhacc);
      DEFINE_RTYPE(mhaccu);
      DEFINE_RTYPE(mhaccsu);
      DEFINE_RTYPE(mhacc_h0);
      DEFINE_RTYPE(mhacc_h1);
      DEFINE_RTYPE(mhaccsu_h0);
      DEFINE_RTYPE(mhaccsu_h1);
      DEFINE_RTYPE(mhracc);
      DEFINE_RTYPE(mhraccu);
      DEFINE_RTYPE(mhraccsu);
      DEFINE_RTYPE(mqacc_h00);
      DEFINE_RTYPE(mqacc_h01);
      DEFINE_RTYPE(mqacc_h11);
      DEFINE_RTYPE(mqracc_h00);
      DEFINE_RTYPE(mqracc_h01);
      DEFINE_RTYPE(mqracc_h11);
    }

    // R1-type instructions (rd, rs1) - unary ops
    DEFINE_R1TYPE(abs);
    DEFINE_R1TYPE(cls);
    if (xlen_eq(64)) {
      DEFINE_R1TYPE(rev);
      DEFINE_R1TYPE(rev16);
    } else {
      add_insn(new disasm_insn_t("rev", match_rev_rv32, mask_rev_rv32, {&xrd, &xrs1}));
    }

    // I-type shift instructions (rd, rs1, shamt)
    DISASM_INSN("nclipi", nclipi, 0, {&xrd, &xrs1, &shamtd});
    DISASM_INSN("nclipiu", nclipiu, 0, {&xrd, &xrs1, &shamtd});
    DISASM_INSN("nclipri", nclipri, 0, {&xrd, &xrs1, &shamtd});
    DISASM_INSN("nclipriu", nclipriu, 0, {&xrd, &xrs1, &shamtd});
    DISASM_INSN("nsrai", nsrai, 0, {&xrd, &xrs1, &shamtd});
    DISASM_INSN("nsrari", nsrari, 0, {&xrd, &xrs1, &shamtd});
    DISASM_INSN("nsrli", nsrli, 0, {&xrd, &xrs1, &shamtd});
    // sslai shares opcode with psslai_w on RV64
    if (xlen_eq(32)) {
      DISASM_INSN("sslai", sslai, 0, {&xrd, &xrs1, &shamtw});
    }
    DISASM_INSN("wslli", wslli, 0, {&xrd, &xrs1, &shamt});
    DISASM_INSN("wslai", wslai, 0, {&xrd, &xrs1, &shamt});
    if (xlen_eq(64)) {
      DISASM_INSN("sati", sati, 0, {&xrd, &xrs1, &satwidthd});
      DISASM_INSN("usati", usati, 0, {&xrd, &xrs1, &shamt});
      DISASM_INSN("srari", srari, 0, {&xrd, &xrs1, &shamt});
    } else {
      DISASM_INSN("sati", sati_rv32, 0, {&xrd, &xrs1, &satwidthw});
      DISASM_INSN("usati", usati_rv32, 0, {&xrd, &xrs1, &shamtw});
      DISASM_INSN("srari", srari_rv32, 0, {&xrd, &xrs1, &shamtw});
    }

    // Packed R-type instructions (rd, rs1, rs2) - RV32/RV64 common
    DEFINE_RTYPE(paadd_b);
    DEFINE_RTYPE(paadd_h);
    // Type 4: rdp + rs1p + rs2p - Doubleword pair-to-pair ops
    DEFINE_RTYPE_PAIR(paadd_db);
    DEFINE_RTYPE_PAIR(paadd_dh);
    DEFINE_RTYPE_PAIR(paadd_dw);
    DEFINE_RTYPE(paaddu_b);
    DEFINE_RTYPE(paaddu_h);
    DEFINE_RTYPE_PAIR(paaddu_db);
    DEFINE_RTYPE_PAIR(paaddu_dh);
    DEFINE_RTYPE_PAIR(paaddu_dw);
    DEFINE_RTYPE(paas_hx);
    DEFINE_RTYPE_PAIR(paas_dhx);
    DEFINE_RTYPE(pabd_b);
    DEFINE_RTYPE(pabd_h);
    DEFINE_RTYPE_PAIR(pabd_db);
    DEFINE_RTYPE_PAIR(pabd_dh);
    DEFINE_RTYPE(pabdu_b);
    DEFINE_RTYPE(pabdu_h);
    DEFINE_RTYPE_PAIR(pabdu_db);
    DEFINE_RTYPE_PAIR(pabdu_dh);
    DEFINE_RTYPE(pabdsumu_b);
    DEFINE_RTYPE(pabdsumau_b);
    DEFINE_RTYPE(padd_b);
    DEFINE_RTYPE(padd_h);
    DEFINE_RTYPE(padd_bs);
    DEFINE_RTYPE(padd_hs);
    DEFINE_RTYPE_PAIR(padd_db);
    DEFINE_RTYPE_PAIR(padd_dh);
    DEFINE_RTYPE_PAIR(padd_dw);
    // Type 3: rdp + rs1p - Doubleword with scalar rs2
    DEFINE_RTYPE_RDP_RS1P(padd_dbs);
    DEFINE_RTYPE_RDP_RS1P(padd_dhs);
    DEFINE_RTYPE_RDP_RS1P(padd_dws);
    DEFINE_RTYPE(pasub_b);
    DEFINE_RTYPE(pasub_h);
    DEFINE_RTYPE_PAIR(pasub_db);
    DEFINE_RTYPE_PAIR(pasub_dh);
    DEFINE_RTYPE_PAIR(pasub_dw);
    DEFINE_RTYPE(pasubu_b);
    DEFINE_RTYPE(pasubu_h);
    DEFINE_RTYPE_PAIR(pasubu_db);
    DEFINE_RTYPE_PAIR(pasubu_dh);
    DEFINE_RTYPE_PAIR(pasubu_dw);
    DEFINE_RTYPE(pasa_hx);
    DEFINE_RTYPE_PAIR(pasa_dhx);
    DEFINE_RTYPE(pas_hx);
    DEFINE_RTYPE_PAIR(pas_dhx);
    DEFINE_RTYPE(psadd_b);
    DEFINE_RTYPE(psadd_h);
    DEFINE_RTYPE_PAIR(psadd_db);
    DEFINE_RTYPE_PAIR(psadd_dh);
    DEFINE_RTYPE_PAIR(psadd_dw);
    DEFINE_RTYPE(psaddu_b);
    DEFINE_RTYPE(psaddu_h);
    DEFINE_RTYPE_PAIR(psaddu_db);
    DEFINE_RTYPE_PAIR(psaddu_dh);
    DEFINE_RTYPE_PAIR(psaddu_dw);
    DEFINE_RTYPE(psub_b);
    DEFINE_RTYPE(psub_h);
    DEFINE_RTYPE_PAIR(psub_db);
    DEFINE_RTYPE_PAIR(psub_dh);
    DEFINE_RTYPE_PAIR(psub_dw);
    DEFINE_RTYPE(pssub_b);
    DEFINE_RTYPE(pssub_h);
    DEFINE_RTYPE_PAIR(pssub_db);
    DEFINE_RTYPE_PAIR(pssub_dh);
    DEFINE_RTYPE_PAIR(pssub_dw);
    DEFINE_RTYPE(pssubu_b);
    DEFINE_RTYPE(pssubu_h);
    DEFINE_RTYPE_PAIR(pssubu_db);
    DEFINE_RTYPE_PAIR(pssubu_dh);
    DEFINE_RTYPE_PAIR(pssubu_dw);
    DEFINE_RTYPE(psa_hx);
    DEFINE_RTYPE_PAIR(psa_dhx);
    DEFINE_RTYPE(psas_hx);
    DEFINE_RTYPE_PAIR(psas_dhx);
    DEFINE_RTYPE(pssa_hx);
    DEFINE_RTYPE_PAIR(pssa_dhx);
    DEFINE_RTYPE(pmax_b);
    DEFINE_RTYPE(pmax_h);
    DEFINE_RTYPE_PAIR(pmax_db);
    DEFINE_RTYPE_PAIR(pmax_dh);
    DEFINE_RTYPE_PAIR(pmax_dw);
    DEFINE_RTYPE(pmaxu_b);
    DEFINE_RTYPE(pmaxu_h);
    DEFINE_RTYPE_PAIR(pmaxu_db);
    DEFINE_RTYPE_PAIR(pmaxu_dh);
    DEFINE_RTYPE_PAIR(pmaxu_dw);
    DEFINE_RTYPE(pmin_b);
    DEFINE_RTYPE(pmin_h);
    DEFINE_RTYPE_PAIR(pmin_db);
    DEFINE_RTYPE_PAIR(pmin_dh);
    DEFINE_RTYPE_PAIR(pmin_dw);
    DEFINE_RTYPE(pminu_b);
    DEFINE_RTYPE(pminu_h);
    DEFINE_RTYPE_PAIR(pminu_db);
    DEFINE_RTYPE_PAIR(pminu_dh);
    DEFINE_RTYPE_PAIR(pminu_dw);
    DEFINE_RTYPE(pmseq_b);
    DEFINE_RTYPE(pmseq_h);
    DEFINE_RTYPE_PAIR(pmseq_db);
    DEFINE_RTYPE_PAIR(pmseq_dh);
    DEFINE_RTYPE_PAIR(pmseq_dw);
    DEFINE_RTYPE(pmslt_b);
    DEFINE_RTYPE(pmslt_h);
    DEFINE_RTYPE_PAIR(pmslt_db);
    DEFINE_RTYPE_PAIR(pmslt_dh);
    DEFINE_RTYPE_PAIR(pmslt_dw);
    DEFINE_RTYPE(pmsltu_b);
    DEFINE_RTYPE(pmsltu_h);
    DEFINE_RTYPE_PAIR(pmsltu_db);
    DEFINE_RTYPE_PAIR(pmsltu_dh);
    DEFINE_RTYPE_PAIR(pmsltu_dw);
    DEFINE_RTYPE(psll_bs);
    DEFINE_RTYPE(psll_hs);
    // Type 3: rdp + rs1p - Doubleword shift with scalar rs2
    DEFINE_RTYPE_RDP_RS1P(psll_dbs);
    DEFINE_RTYPE_RDP_RS1P(psll_dhs);
    DEFINE_RTYPE_RDP_RS1P(psll_dws);
    DEFINE_RTYPE(psra_bs);
    DEFINE_RTYPE(psra_hs);
    DEFINE_RTYPE_RDP_RS1P(psra_dbs);
    DEFINE_RTYPE_RDP_RS1P(psra_dhs);
    DEFINE_RTYPE_RDP_RS1P(psra_dws);
    DEFINE_RTYPE(psrl_bs);
    DEFINE_RTYPE(psrl_hs);
    DEFINE_RTYPE_RDP_RS1P(psrl_dbs);
    DEFINE_RTYPE_RDP_RS1P(psrl_dhs);
    DEFINE_RTYPE_RDP_RS1P(psrl_dws);
    DEFINE_RTYPE(pssha_hs);
    DEFINE_RTYPE_RDP_RS1P(pssha_dhs);
    DEFINE_RTYPE_RDP_RS1P(pssha_dws);
    DEFINE_RTYPE(psshar_hs);
    DEFINE_RTYPE_RDP_RS1P(psshar_dhs);
    DEFINE_RTYPE_RDP_RS1P(psshar_dws);
    DEFINE_RTYPE(psshl_hs);
    DEFINE_RTYPE_RDP_RS1P(psshl_dhs);
    DEFINE_RTYPE_RDP_RS1P(psshl_dws);
    DEFINE_RTYPE(psshlr_hs);
    DEFINE_RTYPE_RDP_RS1P(psshlr_dhs);
    DEFINE_RTYPE_RDP_RS1P(psshlr_dws);
    DEFINE_RTYPE(psh1add_h);
    DEFINE_RTYPE_PAIR(psh1add_dh);
    DEFINE_RTYPE_PAIR(psh1add_dw);
    DEFINE_RTYPE(pssh1sadd_h);
    DEFINE_RTYPE_PAIR(pssh1sadd_dh);
    DEFINE_RTYPE_PAIR(pssh1sadd_dw);
    // Type 2: rs1p - Narrowing with scalar rs2
    DEFINE_RTYPE_RS1P(pnclip_bs);
    DEFINE_RTYPE_RS1P(pnclip_hs);
    DEFINE_RTYPE_RS1P(pnclipr_bs);
    DEFINE_RTYPE_RS1P(pnclipr_hs);
    DEFINE_RTYPE_RS1P(pnclipu_bs);
    DEFINE_RTYPE_RS1P(pnclipu_hs);
    DEFINE_RTYPE_RS1P(pnclipru_bs);
    DEFINE_RTYPE_RS1P(pnclipru_hs);
    DEFINE_RTYPE_RS1P(pnsra_bs);
    DEFINE_RTYPE_RS1P(pnsra_hs);
    DEFINE_RTYPE_RS1P(pnsrar_bs);
    DEFINE_RTYPE_RS1P(pnsrar_hs);
    DEFINE_RTYPE_RS1P(pnsrl_bs);
    DEFINE_RTYPE_RS1P(pnsrl_hs);
    // Type 1: rdp - Widening with scalar rs2
    DEFINE_RTYPE_RDP(pwsll_bs);
    DEFINE_RTYPE_RDP(pwsll_hs);
    DEFINE_RTYPE_RDP(pwsla_bs);
    DEFINE_RTYPE_RDP(pwsla_hs);
    DEFINE_RTYPE(ppaire_b);
    DEFINE_RTYPE(ppaire_h);
    DEFINE_RTYPE_PAIR(ppaire_db);
    DEFINE_RTYPE_PAIR(ppaire_dh);
    DEFINE_RTYPE(ppaireo_b);
    DEFINE_RTYPE(ppaireo_h);
    DEFINE_RTYPE_PAIR(ppaireo_db);
    DEFINE_RTYPE_PAIR(ppaireo_dh);
    DEFINE_RTYPE(ppairo_b);
    DEFINE_RTYPE(ppairo_h);
    DEFINE_RTYPE_PAIR(ppairo_db);
    DEFINE_RTYPE_PAIR(ppairo_dh);
    DEFINE_RTYPE(ppairoe_b);
    DEFINE_RTYPE(ppairoe_h);
    DEFINE_RTYPE_PAIR(ppairoe_db);
    DEFINE_RTYPE_PAIR(ppairoe_dh);
    DEFINE_RTYPE(predsum_bs);
    DEFINE_RTYPE(predsum_hs);
    // Type 2: rs1p - Reduction sum (rd normal, rs1p is pair)
    DEFINE_RTYPE_RS1P(predsum_dbs);
    DEFINE_RTYPE_RS1P(predsum_dhs);
    DEFINE_RTYPE(predsumu_bs);
    DEFINE_RTYPE(predsumu_hs);
    DEFINE_RTYPE_RS1P(predsumu_dbs);
    DEFINE_RTYPE_RS1P(predsumu_dhs);

    // Packed R1-type instructions (rd, rs1) - unary
    DEFINE_R1TYPE(psabs_b);
    DEFINE_R1TYPE(psabs_h);
    // Type 3: rdp + rs1p - Doubleword unary ops
    DEFINE_R1TYPE_RDP_RS1P(psabs_db);
    DEFINE_R1TYPE_RDP_RS1P(psabs_dh);
    DEFINE_R1TYPE(psext_h_b);
    DEFINE_R1TYPE_RDP_RS1P(psext_dh_b);
    DEFINE_R1TYPE_RDP_RS1P(psext_dw_b);
    DEFINE_R1TYPE_RDP_RS1P(psext_dw_h);

    // Packed I-type with shamt
    DISASM_INSN("pslli.b", pslli_b, 0, {&xrd, &xrs1, &shamtb});
    DISASM_INSN("pslli.h", pslli_h, 0, {&xrd, &xrs1, &shamth});
    // Type 3: rdp + rs1p - Doubleword immediate shift
    DISASM_INSN("pslli.db", pslli_db, 0, {&xrd_p, &xrs1_p, &shamtb});
    DISASM_INSN("pslli.dh", pslli_dh, 0, {&xrd_p, &xrs1_p, &shamth});
    DISASM_INSN("pslli.dw", pslli_dw, 0, {&xrd_p, &xrs1_p, &shamtw});
    DISASM_INSN("psrai.b", psrai_b, 0, {&xrd, &xrs1, &shamtb});
    DISASM_INSN("psrai.h", psrai_h, 0, {&xrd, &xrs1, &shamth});
    DISASM_INSN("psrai.db", psrai_db, 0, {&xrd_p, &xrs1_p, &shamtb});
    DISASM_INSN("psrai.dh", psrai_dh, 0, {&xrd_p, &xrs1_p, &shamth});
    DISASM_INSN("psrai.dw", psrai_dw, 0, {&xrd_p, &xrs1_p, &shamtw});
    DISASM_INSN("psrli.b", psrli_b, 0, {&xrd, &xrs1, &shamtb});
    DISASM_INSN("psrli.h", psrli_h, 0, {&xrd, &xrs1, &shamth});
    DISASM_INSN("psrli.db", psrli_db, 0, {&xrd_p, &xrs1_p, &shamtb});
    DISASM_INSN("psrli.dh", psrli_dh, 0, {&xrd_p, &xrs1_p, &shamth});
    DISASM_INSN("psrli.dw", psrli_dw, 0, {&xrd_p, &xrs1_p, &shamtw});
    DISASM_INSN("psrari.h", psrari_h, 0, {&xrd, &xrs1, &shamth});
    DISASM_INSN("psrari.dh", psrari_dh, 0, {&xrd_p, &xrs1_p, &shamth});
    DISASM_INSN("psrari.dw", psrari_dw, 0, {&xrd_p, &xrs1_p, &shamtw});
    DISASM_INSN("psati.h", psati_h, 0, {&xrd, &xrs1, &satwidthh});
    DISASM_INSN("psati.dh", psati_dh, 0, {&xrd_p, &xrs1_p, &satwidthh});
    DISASM_INSN("psati.dw", psati_dw, 0, {&xrd_p, &xrs1_p, &satwidthw});
    DISASM_INSN("pusati.h", pusati_h, 0, {&xrd, &xrs1, &shamth});
    DISASM_INSN("pusati.dh", pusati_dh, 0, {&xrd_p, &xrs1_p, &shamth});
    DISASM_INSN("pusati.dw", pusati_dw, 0, {&xrd_p, &xrs1_p, &shamtw});
    DISASM_INSN("psslai.h", psslai_h, 0, {&xrd, &xrs1, &shamth});
    DISASM_INSN("psslai.dh", psslai_dh, 0, {&xrd_p, &xrs1_p, &shamth});
    DISASM_INSN("psslai.dw", psslai_dw, 0, {&xrd_p, &xrs1_p, &shamtw});
    // Type 2: rs1p - Narrowing immediate (rd normal, rs1p is pair)
    DISASM_INSN("pnclipi.b", pnclipi_b, 0, {&xrd, &xrs1_p, &shamth});
    DISASM_INSN("pnclipi.h", pnclipi_h, 0, {&xrd, &xrs1_p, &shamtw});
    DISASM_INSN("pnclipiu.b", pnclipiu_b, 0, {&xrd, &xrs1_p, &shamth});
    DISASM_INSN("pnclipiu.h", pnclipiu_h, 0, {&xrd, &xrs1_p, &shamtw});
    DISASM_INSN("pnclipri.b", pnclipri_b, 0, {&xrd, &xrs1_p, &shamth});
    DISASM_INSN("pnclipri.h", pnclipri_h, 0, {&xrd, &xrs1_p, &shamtw});
    DISASM_INSN("pnclipriu.b", pnclipriu_b, 0, {&xrd, &xrs1_p, &shamth});
    DISASM_INSN("pnclipriu.h", pnclipriu_h, 0, {&xrd, &xrs1_p, &shamtw});
    DISASM_INSN("pnsrai.b", pnsrai_b, 0, {&xrd, &xrs1_p, &shamth});
    DISASM_INSN("pnsrai.h", pnsrai_h, 0, {&xrd, &xrs1_p, &shamtw});
    DISASM_INSN("pnsrari.b", pnsrari_b, 0, {&xrd, &xrs1_p, &shamth});
    DISASM_INSN("pnsrari.h", pnsrari_h, 0, {&xrd, &xrs1_p, &shamtw});
    DISASM_INSN("pnsrli.b", pnsrli_b, 0, {&xrd, &xrs1_p, &shamth});
    DISASM_INSN("pnsrli.h", pnsrli_h, 0, {&xrd, &xrs1_p, &shamtw});
    // Type 1: rdp - Widening immediate (rdp is pair, rs1 normal)
    DISASM_INSN("pwslli.b", pwslli_b, 0, {&xrd_p, &xrs1, &shamth});
    DISASM_INSN("pwslli.h", pwslli_h, 0, {&xrd_p, &xrs1, &shamtw});
    DISASM_INSN("pwslai.b", pwslai_b, 0, {&xrd_p, &xrs1, &shamth});
    DISASM_INSN("pwslai.h", pwslai_h, 0, {&xrd_p, &xrs1, &shamtw});

    // Packed load-immediate instructions (rd, imm) - Type 1: rdp for _db, _dh
    DISASM_INSN("pli.b", pli_b, 0, {&xrd, &p_imm8});
    DISASM_INSN("pli.h", pli_h, 0, {&xrd, &p_imm10csl});
    DISASM_INSN("pli.db", pli_db, 0, {&xrd_p, &p_imm8});
    DISASM_INSN("pli.dh", pli_dh, 0, {&xrd_p, &p_imm10csl});
    DISASM_INSN("plui.h", plui_h, 0, {&xrd, &p_imm10csr});
    DISASM_INSN("plui.dh", plui_dh, 0, {&xrd_p, &p_imm10csr});

    // Packed multiply/mac instructions
    DEFINE_RTYPE(pmul_h_b00);
    DEFINE_RTYPE(pmul_h_b01);
    DEFINE_RTYPE(pmul_h_b11);
    DEFINE_RTYPE(pmulu_h_b00);
    DEFINE_RTYPE(pmulu_h_b01);
    DEFINE_RTYPE(pmulu_h_b11);
    DEFINE_RTYPE(pmulsu_h_b00);
    DEFINE_RTYPE(pmulsu_h_b11);
    DEFINE_RTYPE(pmulh_h);
    DEFINE_RTYPE(pmulhu_h);
    DEFINE_RTYPE(pmulhsu_h);
    DEFINE_RTYPE(pmulh_h_b0);
    DEFINE_RTYPE(pmulh_h_b1);
    DEFINE_RTYPE(pmulhsu_h_b0);
    DEFINE_RTYPE(pmulhsu_h_b1);
    DEFINE_RTYPE(pmulhr_h);
    DEFINE_RTYPE(pmulhru_h);
    DEFINE_RTYPE(pmulhrsu_h);
    DEFINE_RTYPE(pmulq_h);
    DEFINE_RTYPE(pmulqr_h);
    DEFINE_RTYPE(pmhacc_h);
    DEFINE_RTYPE(pmhaccu_h);
    DEFINE_RTYPE(pmhaccsu_h);
    DEFINE_RTYPE(pmhacc_h_b0);
    DEFINE_RTYPE(pmhacc_h_b1);
    DEFINE_RTYPE(pmhaccsu_h_b0);
    DEFINE_RTYPE(pmhaccsu_h_b1);
    DEFINE_RTYPE(pmhracc_h);
    DEFINE_RTYPE(pmhraccu_h);
    DEFINE_RTYPE(pmhraccsu_h);
    DEFINE_RTYPE(pmq2add_h);
    DEFINE_RTYPE(pmq2adda_h);
    DEFINE_RTYPE(pmqr2add_h);
    DEFINE_RTYPE(pmqr2adda_h);

    // Packed widening instructions - Type 1: rdp (pair result, normal sources)
    DEFINE_RTYPE_RDP(pwadd_b);
    DEFINE_RTYPE_RDP(pwadd_h);
    DEFINE_RTYPE_RDP(pwaddu_b);
    DEFINE_RTYPE_RDP(pwaddu_h);
    DEFINE_RTYPE_RDP(pwadda_b);
    DEFINE_RTYPE_RDP(pwadda_h);
    DEFINE_RTYPE_RDP(pwaddau_b);
    DEFINE_RTYPE_RDP(pwaddau_h);
    DEFINE_RTYPE_RDP(pwsub_b);
    DEFINE_RTYPE_RDP(pwsub_h);
    DEFINE_RTYPE_RDP(pwsubu_b);
    DEFINE_RTYPE_RDP(pwsubu_h);
    DEFINE_RTYPE_RDP(pwsuba_b);
    DEFINE_RTYPE_RDP(pwsuba_h);
    DEFINE_RTYPE_RDP(pwsubau_b);
    DEFINE_RTYPE_RDP(pwsubau_h);
    DEFINE_RTYPE_RDP(pwmul_b);
    DEFINE_RTYPE_RDP(pwmul_h);
    DEFINE_RTYPE_RDP(pwmulu_b);
    DEFINE_RTYPE_RDP(pwmulu_h);
    DEFINE_RTYPE_RDP(pwmulsu_b);
    DEFINE_RTYPE_RDP(pwmulsu_h);
    DEFINE_RTYPE_RDP(pwmacc_h);
    DEFINE_RTYPE_RDP(pwmaccu_h);
    DEFINE_RTYPE_RDP(pwmaccsu_h);

    // Packed multi-add instructions
    DEFINE_RTYPE(pm2add_h);
    DEFINE_RTYPE(pm2add_hx);
    DEFINE_RTYPE(pm2addu_h);
    DEFINE_RTYPE(pm2addsu_h);
    DEFINE_RTYPE(pm2adda_h);
    DEFINE_RTYPE(pm2adda_hx);
    DEFINE_RTYPE(pm2addau_h);
    DEFINE_RTYPE(pm2addasu_h);
    DEFINE_RTYPE(pm2sub_h);
    DEFINE_RTYPE(pm2sub_hx);
    DEFINE_RTYPE(pm2suba_h);
    DEFINE_RTYPE(pm2suba_hx);
    DEFINE_RTYPE(pm2sadd_h);
    DEFINE_RTYPE(pm2sadd_hx);
    // pm2wadd produces widened result - Type 1: rdp
    DEFINE_RTYPE_RDP(pm2wadd_h);
    DEFINE_RTYPE_RDP(pm2wadd_hx);
    DEFINE_RTYPE_RDP(pm2waddu_h);
    DEFINE_RTYPE_RDP(pm2waddsu_h);
    DEFINE_RTYPE_RDP(pm2wadda_h);
    DEFINE_RTYPE_RDP(pm2wadda_hx);
    DEFINE_RTYPE_RDP(pm2waddau_h);
    DEFINE_RTYPE_RDP(pm2waddasu_h);
    DEFINE_RTYPE_RDP(pm2wsub_h);
    DEFINE_RTYPE_RDP(pm2wsub_hx);
    DEFINE_RTYPE_RDP(pm2wsuba_h);
    DEFINE_RTYPE_RDP(pm2wsuba_hx);
    DEFINE_RTYPE(pm4add_b);
    DEFINE_RTYPE(pm4addu_b);
    DEFINE_RTYPE(pm4addsu_b);
    DEFINE_RTYPE(pm4adda_b);
    DEFINE_RTYPE(pm4addau_b);
    DEFINE_RTYPE(pm4addasu_b);

    // Zip/Unzip instructions
    DEFINE_RTYPE(zip8p);
    DEFINE_RTYPE(zip8hp);
    DEFINE_RTYPE(unzip8p);
    DEFINE_RTYPE(unzip8hp);
    DEFINE_RTYPE(unzip16p);
    DEFINE_RTYPE(unzip16hp);
    // Type 1: rdp - Widening zip (pair result)
    DEFINE_RTYPE_RDP(wzip8p);
    DEFINE_RTYPE_RDP(wzip16p);

    // mqwacc instructions - Type 1: rdp (widened 64-bit result)
    DEFINE_RTYPE_RDP(mqwacc);
    DEFINE_RTYPE_RDP(mqrwacc);
    DEFINE_RTYPE_RDP(pmqwacc_h);
    DEFINE_RTYPE_RDP(pmqrwacc_h);

    // RV64 P-extension instructions (word-sized operations)
    // These share opcodes with RV32 scalar instructions
    if (xlen_eq(64)) {
      // R1-type unary instructions
      DEFINE_R1TYPE(absw);
      DEFINE_R1TYPE(clsw);

      // R-type scalar MAC/MUL instructions (word-sized)
      DEFINE_RTYPE(macc_w00);
      DEFINE_RTYPE(macc_w01);
      DEFINE_RTYPE(macc_w11);
      DEFINE_RTYPE(maccu_w00);
      DEFINE_RTYPE(maccu_w01);
      DEFINE_RTYPE(maccu_w11);
      DEFINE_RTYPE(maccsu_w00);
      DEFINE_RTYPE(maccsu_w11);
      DEFINE_RTYPE(mul_w00);
      DEFINE_RTYPE(mul_w01);
      DEFINE_RTYPE(mul_w11);
      DEFINE_RTYPE(mulu_w00);
      DEFINE_RTYPE(mulu_w01);
      DEFINE_RTYPE(mulu_w11);
      DEFINE_RTYPE(mulsu_w00);
      DEFINE_RTYPE(mulsu_w11);
      DEFINE_RTYPE(mqacc_w00);
      DEFINE_RTYPE(mqacc_w01);
      DEFINE_RTYPE(mqacc_w11);
      DEFINE_RTYPE(mqracc_w00);
      DEFINE_RTYPE(mqracc_w01);
      DEFINE_RTYPE(mqracc_w11);

      // R-type packed word-sized instructions (share opcode with RV32 scalar)
      DEFINE_RTYPE(paadd_w);
      DEFINE_RTYPE(paaddu_w);
      DEFINE_RTYPE(paas_wx);
      DEFINE_RTYPE(padd_w);
      DEFINE_RTYPE(padd_ws);
      DEFINE_RTYPE(pasa_wx);
      DEFINE_RTYPE(pasub_w);
      DEFINE_RTYPE(pasubu_w);
      DEFINE_RTYPE(pas_wx);
      DEFINE_RTYPE(pmax_w);
      DEFINE_RTYPE(pmaxu_w);
      DEFINE_RTYPE(pmin_w);
      DEFINE_RTYPE(pminu_w);
      DEFINE_RTYPE(pmseq_w);
      DEFINE_RTYPE(pmslt_w);
      DEFINE_RTYPE(pmsltu_w);
      DEFINE_RTYPE(psadd_w);
      DEFINE_RTYPE(psaddu_w);
      DEFINE_RTYPE(psa_wx);
      DEFINE_RTYPE(psas_wx);
      DEFINE_RTYPE(pssa_wx);
      DEFINE_RTYPE(pssub_w);
      DEFINE_RTYPE(pssubu_w);
      DEFINE_RTYPE(psub_w);
      DEFINE_RTYPE(psh1add_w);
      DEFINE_RTYPE(pssh1sadd_w);
      DEFINE_RTYPE(psll_ws);
      DEFINE_RTYPE(psra_ws);
      DEFINE_RTYPE(psrl_ws);
      DEFINE_RTYPE(pssha_ws);
      DEFINE_RTYPE(psshar_ws);
      DEFINE_RTYPE(psshl_ws);
      DEFINE_RTYPE(psshlr_ws);
      DEFINE_RTYPE(shl);
      DEFINE_RTYPE(shlr);
      DEFINE_RTYPE(pnclipp_b);
      DEFINE_RTYPE(pnclipp_h);
      DEFINE_RTYPE(pnclipp_w);
      DEFINE_RTYPE(pnclipup_b);
      DEFINE_RTYPE(pnclipup_h);
      DEFINE_RTYPE(pnclipup_w);
      DEFINE_RTYPE(ppaireo_w);
      DEFINE_RTYPE(ppairoe_w);
      DEFINE_RTYPE(ppairo_w);
      DEFINE_RTYPE(predsum_ws);
      DEFINE_RTYPE(predsumu_ws);

      // Packed multiply/mac word-sized instructions (share opcode with RV32 scalar)
      DEFINE_RTYPE(pmul_w_h00);
      DEFINE_RTYPE(pmul_w_h01);
      DEFINE_RTYPE(pmul_w_h11);
      DEFINE_RTYPE(pmulu_w_h00);
      DEFINE_RTYPE(pmulu_w_h01);
      DEFINE_RTYPE(pmulu_w_h11);
      DEFINE_RTYPE(pmulsu_w_h00);
      DEFINE_RTYPE(pmulsu_w_h11);
      DEFINE_RTYPE(pmulh_w);
      DEFINE_RTYPE(pmulhu_w);
      DEFINE_RTYPE(pmulhsu_w);
      DEFINE_RTYPE(pmulh_w_h0);
      DEFINE_RTYPE(pmulh_w_h1);
      DEFINE_RTYPE(pmulhsu_w_h0);
      DEFINE_RTYPE(pmulhsu_w_h1);
      DEFINE_RTYPE(pmulhr_w);
      DEFINE_RTYPE(pmulhru_w);
      DEFINE_RTYPE(pmulhrsu_w);
      DEFINE_RTYPE(pmulq_w);
      DEFINE_RTYPE(pmulqr_w);
      DEFINE_RTYPE(pmacc_w_h00);
      DEFINE_RTYPE(pmacc_w_h01);
      DEFINE_RTYPE(pmacc_w_h11);
      DEFINE_RTYPE(pmaccu_w_h00);
      DEFINE_RTYPE(pmaccu_w_h01);
      DEFINE_RTYPE(pmaccu_w_h11);
      DEFINE_RTYPE(pmaccsu_w_h00);
      DEFINE_RTYPE(pmaccsu_w_h11);
      DEFINE_RTYPE(pmhacc_w);
      DEFINE_RTYPE(pmhaccu_w);
      DEFINE_RTYPE(pmhaccsu_w);
      DEFINE_RTYPE(pmhacc_w_h0);
      DEFINE_RTYPE(pmhacc_w_h1);
      DEFINE_RTYPE(pmhaccsu_w_h0);
      DEFINE_RTYPE(pmhaccsu_w_h1);
      DEFINE_RTYPE(pmhracc_w);
      DEFINE_RTYPE(pmhraccu_w);
      DEFINE_RTYPE(pmhraccsu_w);
      DEFINE_RTYPE(pmqacc_w_h00);
      DEFINE_RTYPE(pmqacc_w_h01);
      DEFINE_RTYPE(pmqacc_w_h11);
      DEFINE_RTYPE(pmqracc_w_h00);
      DEFINE_RTYPE(pmqracc_w_h01);
      DEFINE_RTYPE(pmqracc_w_h11);
      DEFINE_RTYPE(pmq2add_w);
      DEFINE_RTYPE(pmq2adda_w);
      DEFINE_RTYPE(pmqr2add_w);
      DEFINE_RTYPE(pmqr2adda_w);

      // Packed multi-add word-sized instructions
      DEFINE_RTYPE(pm2add_w);
      DEFINE_RTYPE(pm2add_wx);
      DEFINE_RTYPE(pm2addu_w);
      DEFINE_RTYPE(pm2addsu_w);
      DEFINE_RTYPE(pm2adda_w);
      DEFINE_RTYPE(pm2adda_wx);
      DEFINE_RTYPE(pm2addau_w);
      DEFINE_RTYPE(pm2addasu_w);
      DEFINE_RTYPE(pm2sub_w);
      DEFINE_RTYPE(pm2sub_wx);
      DEFINE_RTYPE(pm2suba_w);
      DEFINE_RTYPE(pm2suba_wx);
      DEFINE_RTYPE(pm4add_h);
      DEFINE_RTYPE(pm4addu_h);
      DEFINE_RTYPE(pm4addsu_h);
      DEFINE_RTYPE(pm4adda_h);
      DEFINE_RTYPE(pm4addau_h);
      DEFINE_RTYPE(pm4addasu_h);

      // R1-type packed word-sized unary instructions
      DEFINE_R1TYPE(psext_w_b);
      DEFINE_R1TYPE(psext_w_h);
      DEFINE_RTYPE(zip16p);
      DEFINE_RTYPE(zip16hp);

      // Packed I-type with shamt (word-sized) - share opcode with RV32 scalar
      DISASM_INSN("pslli.w", pslli_w, 0, {&xrd, &xrs1, &shamtw});
      DISASM_INSN("psrai.w", psrai_w, 0, {&xrd, &xrs1, &shamtw});
      DISASM_INSN("psrli.w", psrli_w, 0, {&xrd, &xrs1, &shamtw});
      DISASM_INSN("psrari.w", psrari_w, 0, {&xrd, &xrs1, &shamtw});
      DISASM_INSN("psati.w", psati_w, 0, {&xrd, &xrs1, &satwidthw});
      DISASM_INSN("pusati.w", pusati_w, 0, {&xrd, &xrs1, &shamtw});
      DISASM_INSN("psslai.w", psslai_w, 0, {&xrd, &xrs1, &shamtw});

      // Packed load-immediate word-sized instructions
      DISASM_INSN("pli.w", pli_w, 0, {&xrd, &p_imm10csl});
      DISASM_INSN("plui.w", plui_w, 0, {&xrd, &p_imm10csr});
    }
  }

}

disassembler_t::disassembler_t(const isa_parser_t *isa, bool strict)
{
  // highest priority: instructions explicitly enabled
  add_instructions(isa, true);

  if (!strict) {
    // next-highest priority: other instructions in same base ISA
    add_instructions(isa, false);

    // finally: instructions with known opcodes but unknown arguments
    add_unknown_insns(this);
  }

  // Now, reverse the lists, because we search them back-to-front (so that
  // custom instructions later added with add_insn have highest priority).
  for (size_t i = 0; i < HASH_SIZE+1; i++)
    std::reverse(chain[i].begin(), chain[i].end());
}

const disasm_insn_t* disassembler_t::probe_once(insn_t insn, size_t idx) const
{
  for (auto it = chain[idx].rbegin(); it != chain[idx].rend(); ++it)
    if (*(*it) == insn)
      return *it;

  return NULL;
}

const disasm_insn_t* disassembler_t::lookup(insn_t insn) const
{
  if (auto p = probe_once(insn, hash(insn.bits(), MASK1)))
    return p;

  if (auto p = probe_once(insn, hash(insn.bits(), MASK2)))
    return p;

  return probe_once(insn, HASH_SIZE);
}

void NOINLINE disassembler_t::add_insn(disasm_insn_t* insn)
{
  size_t idx =
    (insn->get_mask() & MASK1) == MASK1 ? hash(insn->get_match(), MASK1) :
    (insn->get_mask() & MASK2) == MASK2 ? hash(insn->get_match(), MASK2) :
    HASH_SIZE;

  chain[idx].push_back(insn);
}

disassembler_t::~disassembler_t()
{
  for (size_t i = 0; i < HASH_SIZE+1; i++)
    for (size_t j = 0; j < chain[i].size(); j++)
      delete chain[i][j];
}
