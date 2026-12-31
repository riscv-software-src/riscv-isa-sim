#include <cstdio>
#include <cstdlib>
#include <memory>

#include <riscv/sim.h>
#include <riscv/processor.h>
#include <riscv/encoding.h>

static bool check(bool cond, const char *what) {
  if (!cond)
    fprintf(stderr, "FAIL: %s\n", what);
  return cond;
}

static bool test_lcofi_writable(const char *isa, bool expect_writable) {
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

  sim_t sim(&cfg, false, mems, plugin_devices, false, htif_args,
            debug_module_config_t{}, nullptr, true, nullptr, false, nullptr,
            std::nullopt);

  auto *proc = sim.get_core(size_t(0));
  auto *state = proc->get_state();

  auto hvien = state->csrmap[CSR_HVIEN];
  auto hvip = state->csrmap[CSR_HVIP];
  auto mip = state->csrmap[CSR_MIP];
  if (!check(hvip != nullptr, "hvip present") ||
      !check(mip != nullptr, "mip present"))
    return false;
  if (expect_writable && !check(hvien != nullptr, "hvien present"))
    return false;

  if (hvien != nullptr)
    hvien->write(MIP_LCOFIP);
  hvip->write(MIP_LCOFIP);

  reg_t expected = expect_writable ? MIP_LCOFIP : 0;
  bool ok = true;
  if (hvien != nullptr)
    ok = ok && check((hvien->read() & MIP_LCOFIP) == expected, "hvien.LCOFI");
  ok = ok && check((hvip->read() & MIP_LCOFIP) == expected, "hvip.LCOFI");
  ok = ok && check((mip->read() & MIP_LCOFIP) == 0, "mip.LCOFIP stays 0");

  if (expect_writable) {
    if (hvien != nullptr)
      hvien->write(0);
    hvip->write(0);
    if (hvien != nullptr)
      ok = ok && check((hvien->read() & MIP_LCOFIP) == 0, "hvien.LCOFI cleared");
    ok = ok && check((hvip->read() & MIP_LCOFIP) == 0, "hvip.LCOFI cleared");
  }
  return ok;
}

int main() {
  bool ok = true;
  for (const char *isa : {"RV32IMAFDCH_Smaia_Sscofpmf_Smcdeleg",
                          "RV64IMAFDCH_Smaia_Sscofpmf_Smcdeleg"}) {
    printf("%s\n", isa);
    ok = test_lcofi_writable(isa, true) && ok;
  }
  for (const char *isa : {"RV32IMAFDCH_Smaia_Sscofpmf",
                          "RV64IMAFDCH_Smaia_Sscofpmf",
                          "RV32IMAFDCH_Sscofpmf_Smcdeleg",
                          "RV64IMAFDCH_Sscofpmf_Smcdeleg"}) {
    printf("%s\n", isa);
    ok = test_lcofi_writable(isa, false) && ok;
  }

  if (!ok)
    return EXIT_FAILURE;
  printf("Executed successfully\n");
  return EXIT_SUCCESS;
}
