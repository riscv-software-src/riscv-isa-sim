#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

#include <riscv/sim.h>
#include <riscv/processor.h>
#include <riscv/decode.h>
#include <riscv/encoding.h>

static bool check(bool cond, const char *what)
{
  if (!cond)
    fprintf(stderr, "FAIL: %s\n", what);
  return cond;
}

static bool check_eq(reg_t got, reg_t want, const char *what)
{
  if (got == want)
    return true;
  fprintf(stderr, "FAIL: %s: got 0x%" PRIx64 " (%" PRIu64 "), want 0x%" PRIx64 " (%" PRIu64 ")\n",
          what, got, got, want, want);
  return false;
}

static uint32_t enc_csrrw(uint32_t rd, uint32_t csr, uint32_t rs1)
{
  return MATCH_CSRRW | (rd << 7) | (rs1 << 15) | (csr << 20);
}

static uint32_t enc_csrrs(uint32_t rd, uint32_t csr, uint32_t rs1)
{
  return MATCH_CSRRS | (rd << 7) | (rs1 << 15) | (csr << 20);
}

static uint32_t enc_vsetvli(uint32_t rd, uint32_t rs1, uint32_t vtypei)
{
  return MATCH_VSETVLI | (rd << 7) | (rs1 << 15) | ((vtypei & 0x7ff) << 20);
}

static uint32_t enc_vv_um(uint32_t match, uint32_t vd, uint32_t vs2, uint32_t vs1, uint32_t vm = 1)
{
  return match | (vd << 7) | (vs1 << 15) | (vs2 << 20) | (vm << 25);
}

static uint32_t enc_vx_um(uint32_t match, uint32_t vd, uint32_t vs2, uint32_t rs1, uint32_t vm = 1)
{
  return match | (vd << 7) | (rs1 << 15) | (vs2 << 20) | (vm << 25);
}

static uint32_t enc_vm_unary(uint32_t match, uint32_t rd_or_vd, uint32_t vs2, uint32_t vm = 1)
{
  return match | (rd_or_vd << 7) | (vs2 << 20) | (vm << 25);
}

static uint32_t enc_whole_mem(uint32_t match, uint32_t vd_or_vs3, uint32_t rs1)
{
  return match | (vd_or_vs3 << 7) | (rs1 << 15);
}

static void store_prog(abstract_mem_t *mem, reg_t off, const std::vector<uint32_t> &insns)
{
  for (size_t i = 0; i < insns.size(); i++) {
    uint32_t w = insns[i];
    mem->store(off + 4 * i, sizeof(w), reinterpret_cast<const uint8_t *>(&w));
  }
}

static void enable_vs(processor_t *proc)
{
  auto *state = proc->get_state();
  state->mstatus->write(state->mstatus->read() | MSTATUS_VS);
}

static bool test_vlen_config(const char *isa, reg_t expected_vlen)
{
  cfg_t cfg;
  cfg.isa = isa;

  std::vector<device_factory_sargs_t> plugin_devices;
  std::vector<std::string> htif_args{"none"};
  std::vector<std::unique_ptr<mem_t>> owned_mems;
  std::vector<std::pair<reg_t, abstract_mem_t *>> mems;
  for (const auto &m : cfg.mem_layout) {
    owned_mems.push_back(std::make_unique<mem_t>(m.get_size()));
    mems.emplace_back(m.get_base(), owned_mems.back().get());
  }

  char log_path[] = "/tmp/spike-large-vlen-XXXXXX";
  int tmp_fd = mkstemp(log_path);
  if (!check(tmp_fd != -1, "mkstemp"))
    return false;
  close(tmp_fd);

  bool ok = true;
  {
    sim_t sim(&cfg, false, mems, plugin_devices, false, htif_args,
              debug_module_config_t{}, log_path, true, nullptr, false, nullptr,
              std::nullopt);

    auto *proc = sim.get_core(size_t(0));
    auto *state = proc->get_state();
    auto *mem = mems.at(0).second;
    const reg_t base = cfg.mem_layout.at(0).get_base();
    const reg_t vlenb = expected_vlen / 8;

    ok &= check_eq(proc->VU.VLEN, expected_vlen, "VU.VLEN");
    ok &= check_eq(proc->VU.vlenb, vlenb, "VU.vlenb");

    // Check vlenb, VLMAX at e8/m8, and vstart mask (VLEN - 1).
    // vtypei: e8 (0<<3) | m8 (3) | ta (1<<6) | ma (1<<7) = 0xc3
    proc->reset();
    enable_vs(proc);
    state->pc = base;
    state->XPR.write(5, expected_vlen - 1);
    state->XPR.write(6, expected_vlen);
    store_prog(mem, 0, {
      enc_csrrs(10, CSR_VLENB, 0),
      enc_vsetvli(11, 0, 0xc3),
      enc_csrrs(12, CSR_VL, 0),
      enc_csrrw(0, CSR_VSTART, 5),
      enc_csrrs(13, CSR_VSTART, 0),
      enc_csrrw(0, CSR_VSTART, 6),
      enc_csrrs(14, CSR_VSTART, 0),
    });
    proc->step(7);
    ok &= check_eq(state->XPR[10], vlenb, "csrr vlenb");
    ok &= check_eq(state->XPR[11], expected_vlen, "vsetvli e8,m8 rd");
    ok &= check_eq(state->XPR[12], expected_vlen, "csrr vl");
    ok &= check_eq(state->XPR[13], expected_vlen - 1, "vstart max element");
    ok &= check_eq(state->XPR[14], 0, "vstart mask overflow wraps to 0");

    if (expected_vlen < 65536) {
      unlink(log_path);
      return ok;
    }

    // Mask boundaries at VLMAX = 65536 (vcpop.m == 65536, vfirst.m == 65535).
    memset(&proc->VU.elt<uint8_t>(0, 0, true), 0xff, vlenb);
    state->pc = base + 0x100;
    store_prog(mem, 0x100, {
      enc_vsetvli(11, 0, 0xc3),
      enc_vm_unary(MATCH_VCPOP_M, 15, 0, 1),
    });
    proc->step(2);
    ok &= check_eq(state->XPR[15], 65536, "vcpop.m all ones at VLMAX=65536");

    memset(&proc->VU.elt<uint8_t>(0, 0, true), 0x00, vlenb);
    proc->VU.elt<uint8_t>(0, 8191, true) = 0x80; // bit 65535 only
    state->pc = base + 0x120;
    store_prog(mem, 0x120, {
      enc_vm_unary(MATCH_VFIRST_M, 16, 0, 1),
    });
    proc->step(1);
    ok &= check_eq(state->XPR[16], 65535, "vfirst.m bit 65535");

    // viota.m and vid.v at e16,m8 (VLMAX = 32768) and e8,m8 (VLMAX = 65536).
    // vtypei e16,m8,ta,ma = (1<<3) | 3 | 0xc0 = 0xcb
    memset(&proc->VU.elt<uint8_t>(0, 0, true), 0xff, vlenb);
    state->pc = base + 0x140;
    store_prog(mem, 0x140, {
      enc_vsetvli(11, 0, 0xcb),
      enc_vm_unary(MATCH_VIOTA_M, 8, 0, 1),
      enc_vm_unary(MATCH_VID_V, 16, 0, 1),
      enc_vsetvli(11, 0, 0xc3),
      enc_vm_unary(MATCH_VID_V, 24, 0, 1),
    });
    proc->step(5);
    ok &= check_eq(state->XPR[11], 65536, "vl restored to 65536");
    ok &= check_eq(proc->VU.elt<uint16_t>(8, 32767), 32767, "viota.m e16,m8 last element");
    ok &= check_eq(proc->VU.elt<uint16_t>(16, 32767), 32767, "vid.v e16,m8 last element");
    ok &= check_eq(proc->VU.elt<uint8_t>(24, 65535), 255, "vid.v e8,m8 element 65535 mod 256");

    // vrgather.vx at 65535/65536 and vrgatherei16.vv boundary + illegal check.
    memset(&proc->VU.elt<uint8_t>(8, 0, true), 0x11, 8 * vlenb);
    proc->VU.elt<uint8_t>(8, 65535, true) = 0xa5;
    state->XPR.write(5, 65535);
    state->XPR.write(6, 65536);
    state->pc = base + 0x180;
    store_prog(mem, 0x180, {
      enc_vsetvli(11, 0, 0xc3),
      enc_vx_um(MATCH_VRGATHER_VX, 16, 8, 5, 1),
      enc_vx_um(MATCH_VRGATHER_VX, 24, 8, 6, 1),
    });
    proc->step(3);
    ok &= check_eq(proc->VU.elt<uint8_t>(16, 0), 0xa5, "vrgather.vx index 65535");
    ok &= check_eq(proc->VU.elt<uint8_t>(16, 65535), 0xa5, "vrgather.vx tail element 65535");
    ok &= check_eq(proc->VU.elt<uint8_t>(24, 0), 0x00, "vrgather.vx index 65536 -> 0");

    // vrgatherei16.vv at e16,m8 (valid: vemul = 8) vs e8,m8 (illegal: vemul = 16 > 8)
    memset(&proc->VU.elt<uint8_t>(8, 0, true), 0x00, 8 * vlenb);
    proc->VU.elt<uint16_t>(8, 32767, true) = 0x5a5a;
    proc->VU.elt<uint16_t>(24, 0, true) = 32767;
    proc->VU.elt<uint16_t>(24, 1, true) = 65535;
    state->mtvec->write(base + 0x300);
    state->mcause->write(0);
    state->pc = base + 0x1c0;
    store_prog(mem, 0x1c0, {
      enc_vsetvli(11, 0, 0xcb),
      enc_vv_um(MATCH_VRGATHEREI16_VV, 16, 8, 24, 1),
      enc_vsetvli(11, 0, 0xc3),
      enc_vv_um(MATCH_VRGATHEREI16_VV, 16, 8, 24, 1),
    });
    proc->step(4);
    ok &= check_eq(proc->VU.elt<uint16_t>(16, 0), 0x5a5a, "vrgatherei16.vv index 32767");
    ok &= check_eq(proc->VU.elt<uint16_t>(16, 1), 0x0000, "vrgatherei16.vv index 65535 >= vlmax -> 0");
    ok &= check_eq(state->mcause->read(), CAUSE_ILLEGAL_INSTRUCTION, "vrgatherei16.vv e8,m8 traps illegal");
    ok &= check_eq(state->pc, base + 0x300, "vrgatherei16.vv illegal trap vector");

    // vslidedown.vx and vslideup.vx with offset 65535 across 64 KiB group.
    memset(&proc->VU.elt<uint8_t>(8, 0, true), 0x22, 8 * vlenb);
    proc->VU.elt<uint8_t>(8, 65535, true) = 0x7e;
    proc->VU.elt<uint8_t>(8, 0, true) = 0x3c;
    memset(&proc->VU.elt<uint8_t>(16, 0, true), 0x99, 8 * vlenb);
    memset(&proc->VU.elt<uint8_t>(24, 0, true), 0x44, 8 * vlenb);
    state->XPR.write(5, 65535);
    state->pc = base + 0x200;
    store_prog(mem, 0x200, {
      enc_vsetvli(11, 0, 0xc3),
      enc_vx_um(MATCH_VSLIDEDOWN_VX, 16, 8, 5, 1),
      enc_vx_um(MATCH_VSLIDEUP_VX, 24, 8, 5, 1),
    });
    proc->step(3);
    ok &= check_eq(proc->VU.elt<uint8_t>(16, 0), 0x7e, "vslidedown.vx offset 65535 -> elt 0");
    ok &= check_eq(proc->VU.elt<uint8_t>(16, 1), 0x00, "vslidedown.vx past VLMAX -> 0");
    ok &= check_eq(proc->VU.elt<uint8_t>(24, 65534), 0x44, "vslideup.vx below offset undisturbed");
    ok &= check_eq(proc->VU.elt<uint8_t>(24, 65535), 0x3c, "vslideup.vx elt 0 -> elt 65535");

    // 64 KiB whole-register store/load (with vstart = 65535 resume) and vmv8r.v commit log.
    const reg_t buf_off = 0x10000;
    const reg_t buf_addr = base + buf_off;
    for (reg_t k = 0; k < 8 * vlenb; k++)
      proc->VU.elt<uint8_t>(8, k, true) = uint8_t((k * 13 + 7) & 0xff);
    memset(&proc->VU.elt<uint8_t>(16, 0, true), 0x00, 8 * vlenb);
    state->XPR.write(10, buf_addr);
    state->XPR.write(5, 65535);
    state->pc = base + 0x240;
    store_prog(mem, 0x240, {
      enc_whole_mem(MATCH_VS8R_V, 8, 10),
      enc_csrrw(0, CSR_VSTART, 5),
      enc_whole_mem(MATCH_VL8RE8_V, 16, 10),
      enc_whole_mem(MATCH_VL8RE8_V, 16, 10),
    });
    proc->step(2); // vs8r.v + csrw vstart, 65535
    proc->step(1); // vl8re8.v starting at vstart=65535
    ok &= check_eq(proc->VU.elt<uint8_t>(16, 65534), 0x00, "vl8re8.v vstart=65535 skips prior bytes");
    ok &= check_eq(proc->VU.elt<uint8_t>(16, 65535), proc->VU.elt<uint8_t>(8, 65535), "vl8re8.v vstart=65535 loads byte 65535");
    ok &= check_eq(proc->VU.vstart->read(), 0, "vl8re8.v resets vstart to 0");
    proc->step(1); // full 64 KiB vl8re8.v
    ok &= check_eq(proc->VU.elt<uint8_t>(16, 0), proc->VU.elt<uint8_t>(8, 0), "vl8re8.v full load byte 0");
    ok &= check_eq(proc->VU.elt<uint8_t>(16, 40960), proc->VU.elt<uint8_t>(8, 40960), "vl8re8.v full load byte 40960");

    // Single-instruction --log-commits check on vmv8r.v v24, v16 at VLEN=65536
    sim.configure_log(false, true);
    state->pc = base + 0x280;
    store_prog(mem, 0x280, {
      MATCH_VMV8R_V | (24 << 7) | (16 << 20),
    });
    proc->step(1);
    sim.configure_log(false, false);
  }

  std::ifstream ifs(log_path);
  std::stringstream buffer;
  buffer << ifs.rdbuf();
  std::string log_str = buffer.str();
  unlink(log_path);

  ok &= check(log_str.find("e8 m8 l65536") != std::string::npos, "commit log prints e8 m8 l65536");
  for (int r = 24; r < 32; r++) {
    std::string tag = "v" + std::to_string(r) + (r < 10 ? "  0x" : " 0x");
    size_t pos = log_str.find(tag);
    if (!check(pos != std::string::npos, ("commit log contains " + tag).c_str())) {
      ok = false;
      continue;
    }
    size_t hex_start = pos + tag.size();
    size_t hex_len = 0;
    while (hex_start + hex_len < log_str.size()) {
      char ch = log_str[hex_start + hex_len];
      if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))
        hex_len++;
      else
        break;
    }
    ok &= check_eq(hex_len, 16384, ("commit log 16384 hex digits for v" + std::to_string(r)).c_str());
  }
  return ok;
}

int main()
{
  bool ok = true;
  const struct {
    const char *isa;
    reg_t vlen;
  } cases[] = {
    {"RV64IMAFDCV_Zvl8192b", 8192},
    {"RV64IMAFDCV_Zvl16384b", 16384},
    {"RV64IMAFDCV_Zvl32768b", 32768},
    {"RV64IMAFDCV_Zvl65536b", 65536},
    {"RV32IMAFDCV_Zvl65536b", 65536},
  };

  for (const auto &c : cases) {
    printf("Testing %s (VLEN=%" PRIu64 ")\n", c.isa, c.vlen);
    ok &= test_vlen_config(c.isa, c.vlen);
  }

  if (!ok)
    return EXIT_FAILURE;
  printf("Executed successfully\n");
  return EXIT_SUCCESS;
}
