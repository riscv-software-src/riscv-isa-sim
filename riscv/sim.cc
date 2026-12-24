// See LICENSE for license details.

#include "config.h"
#include "dtb_discovery.h"
#include "sim.h"
#include "mmu.h"
#include "dts.h"
#include "remote_bitbang.h"
#include "byteorder.h"
#include "platform.h"
#include "libfdt.h"
#include "socketif.h"
#include <algorithm>
#include <fstream>
#include <map>
#include <iostream>
#include <sstream>
#include <climits>
#include <cstdlib>
#include <cassert>
#include <csignal>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/types.h>
#include "imsic.h"

volatile bool ctrlc_pressed = false;
static void handle_signal(int sig)
{
  if (ctrlc_pressed)
    exit(-1);
  ctrlc_pressed = true;
  signal(sig, &handle_signal);
}

const size_t sim_t::INTERLEAVE;

extern device_factory_t* clint_factory;
extern device_factory_t* plic_factory;
extern device_factory_t* aplic_m_factory;
extern device_factory_t* aplic_s_factory;
extern device_factory_t* ns16550_factory;
extern device_factory_t* iopmp_factory;
extern device_factory_t* imsic_mmio_factory;

sim_t::sim_t(const cfg_t *cfg, bool halted,
             std::vector<std::pair<reg_t, abstract_mem_t*>> mems,
             const std::vector<device_factory_sargs_t>& plugin_device_factories,
             const bool dtb_discovery,
             const std::vector<std::string>& args,
             const std::optional<debug_module_config_t> &dm_config,
             const char *log_path,
             bool dtb_enabled, const char *dtb_file,
             bool socket_enabled,
             FILE *cmd_file, // needed for command line option --cmd
             std::optional<unsigned long long> instruction_limit)
  : htif_t(args),
    cfg(cfg),
    mems(mems),
    dtb_discovery(dtb_discovery),
    dtb_enabled(dtb_enabled),
    log_file(log_path),
    cmd_file(cmd_file),
    instruction_limit(instruction_limit),
    sout_(nullptr),
    current_step(0),
    current_proc(0),
    debug(false),
    histogram_enabled(false),
    log(false),
    remote_bitbang(NULL),
    debug_module(dm_config ? std::optional<debug_module_t>(std::in_place, this, *dm_config) : std::nullopt)
{
  signal(SIGINT, &handle_signal);

  sout_.rdbuf(std::cerr.rdbuf()); // debug output goes to stderr by default

  if (debug_module) {
    bus.add_device(DEBUG_START, &debug_module.value());
  }

  socketif = NULL;
#ifdef HAVE_BOOST_ASIO
  if (socket_enabled) {
    socketif = new socketif_t();
  }
#else
  if (socket_enabled) {
    fputs("Socket support requires compilation with boost asio; "
          "please rebuild the riscv-isa-sim project using "
          "\"configure --with-boost-asio\".\n",
          stderr);
    abort();
  }
#endif

#ifndef RISCV_ENABLE_DUAL_ENDIAN
  if (cfg->endianness != endianness_little) {
    fputs("Big-endian support has not been properly enabled; "
          "please rebuild the riscv-isa-sim project using "
          "\"configure --enable-dual-endian\".\n",
          stderr);
    abort();
  }
#endif

  debug_mmu = new mmu_t(this, cfg->endianness, NULL, cfg->cache_blocksz);

  // When running without using a dtb, skip the fdt-based configuration steps
  if (!dtb_enabled) {
    for (size_t i = 0; i < cfg->nprocs(); i++) {
      procs.push_back(new processor_t(cfg->isa, cfg->priv,
                                      cfg, this, cfg->hartids[i], halted,
                                      log_file.get(), sout_));
      harts[cfg->hartids[i]] = procs[i];
    }
    for (auto& x : mems) {
      bus.add_device(x.first, x.second);
    }
    for (auto& pair : harts) {
      if (auto pc = cfg->start_pc.get(pair.first)) {
        pair.second->get_state()->pc = *pc;
      }
    }
    return;
  } // otherwise, generate the procs by parsing the DTS

  // Only make a CLINT (Core-Local INTerrupt controller) and PLIC (Platform-
  // Level-Interrupt-Controller) if they are specified in the device tree
  // configuration.
  //
  // This isn't *quite* as general as we could get (because you might have one
  // that's not bus-accessible), but it should handle the normal use cases. In
  // particular, the default device tree configuration that you get without
  // setting the dtb_file argument has one.
  std::vector<device_factory_sargs_t> device_factories = {
    {clint_factory, {}},
    {plic_factory, {}},
    {imsic_mmio_factory, {}},
    {aplic_m_factory, {}},
    {aplic_s_factory, {}},
    {ns16550_factory, {}},
    {iopmp_factory, {}}};

  // Load dtb_file if provided, otherwise self-generate a dts/dtb
  if (dtb_file) {
    std::ifstream fin(dtb_file, std::ios::binary);
    if (!fin.good()) {
      std::cerr << "can't find dtb file: " << dtb_file << std::endl;
      exit(-1);
    }
    std::stringstream strstream;
    strstream << fin.rdbuf();
    dtb = strstream.str();
  } else {
    isa_parser_t isa(cfg->isa, cfg->priv);
    std::string device_nodes;
    for (const device_factory_sargs_t& factory_sargs: device_factories) {
      const device_factory_t* factory = factory_sargs.first;
      // skip PLIC if SSAIA
      if (factory == plic_factory && isa.extension_enabled(EXT_SSAIA))
        continue;
      const std::vector<std::string>& sargs = factory_sargs.second;
      device_nodes.append(factory->generate_dts(this, sargs));
    }
    dts = make_dts(INSNS_PER_RTC_TICK, CPU_HZ, cfg, mems, device_nodes);
    dtb = dts_to_dtb(dts);
  }

  // fdt_check_header() cannot see the buffer length, so check that the whole blob is present
  int fdt_code = dtb.size() < sizeof(struct fdt_header) ? -FDT_ERR_TRUNCATED : fdt_check_header(dtb.c_str());
  if (!fdt_code && fdt_totalsize(dtb.c_str()) > dtb.size())
    fdt_code = -FDT_ERR_TRUNCATED;
  if (fdt_code) {
    std::cerr << "Failed to read DTB from ";
    if (!dtb_file) {
      std::cerr << "auto-generated DTS string";
    } else {
      std::cerr << "`" << dtb_file << "'";
    }
    std::cerr << ": " << fdt_strerror(fdt_code) << ".\n";
    exit(-1);
  }

  void *fdt = (void *)dtb.c_str();

  // per core attribute
  int cpu_offset = 0, cpu_map_offset, rc;
  size_t cpu_idx = 0;
  cpu_offset = fdt_get_offset(fdt, "/cpus");
  cpu_map_offset = fdt_get_offset(fdt, "/cpus/cpu-map");
  if (cpu_offset < 0) {
    std::cerr << "DTB has no /cpus node\n";
    exit(1);
  }

  for (cpu_offset = fdt_get_first_subnode(fdt, cpu_offset); cpu_offset >= 0;
       cpu_offset = fdt_get_next_subnode(fdt, cpu_offset)) {

    if (!(cpu_map_offset < 0) && cpu_offset == cpu_map_offset)
      continue;

    if (cpu_idx != procs.size()) {
      std::cerr << "Spike only supports contiguous CPU IDs in the DTS" << std::endl;
      exit(1);
    }

    // handle isa string
    const char* isa_str;
    rc = fdt_parse_isa(fdt, cpu_offset, &isa_str);
    if (rc != 0) {
      std::cerr << "core (" << cpu_idx << ") has an invalid or missing 'riscv,isa'\n";
      exit(1);
    }

    // handle hartid
    uint32_t hartid;
    rc = fdt_parse_hartid(fdt, cpu_offset, &hartid);
    if (rc != 0) {
      std::cerr << "core (" << cpu_idx << ") has an invalid or missing `reg` (hartid)\n";
      exit(1);
    }

    // the debug module and other per-hart state are sized from cfg->hartids
    if (std::find(cfg->hartids.begin(), cfg->hartids.end(), hartid) == cfg->hartids.end() ||
        harts.count(hartid)) {
      std::cerr << "core (" << cpu_idx << ") has hart ID " << hartid
                << ", which is repeated or not one of the hart IDs given by -p or --hartids\n";
      exit(1);
    }

    procs.push_back(new processor_t(isa_str, cfg->priv,
                                    cfg, this, hartid, halted,
                                    log_file.get(), sout_));
    harts[hartid] = procs[cpu_idx];

    // handle pmp
    reg_t pmp_num, pmp_granularity;
    if (fdt_parse_pmp_num(fdt, cpu_offset, &pmp_num) != 0)
      pmp_num = 0;
    procs[cpu_idx]->set_pmp_num(pmp_num);

    if (fdt_parse_pmp_alignment(fdt, cpu_offset, &pmp_granularity) == 0) {
      procs[cpu_idx]->set_pmp_granularity(pmp_granularity);
    }

    // handle mmu-type
    const char *mmu_type;
    rc = fdt_parse_mmu_type(fdt, cpu_offset, &mmu_type);
    procs[cpu_idx]->set_max_vaddr_bits(0);
    if (rc == 0) {
      unsigned vaddr_bits = 0;
      if (strncmp(mmu_type, "riscv,sv32", strlen("riscv,sv32")) == 0) {
        vaddr_bits = 32;
      } else if (strncmp(mmu_type, "riscv,sv39", strlen("riscv,sv39")) == 0) {
        vaddr_bits = 39;
      } else if (strncmp(mmu_type, "riscv,sv48", strlen("riscv,sv48")) == 0) {
        vaddr_bits = 48;
      } else if (strncmp(mmu_type, "riscv,sv57", strlen("riscv,sv57")) == 0) {
        vaddr_bits = 57;
      } else if (strncmp(mmu_type, "riscv,sbare", strlen("riscv,sbare")) == 0) {
        // has been set in the beginning
      } else {
        std::cerr << "core ("
                  << cpu_idx
                  << ") has an invalid 'mmu-type': "
                  << mmu_type << ").\n";
        exit(1);
      }
      unsigned xlen = procs[cpu_idx]->get_isa().get_max_xlen();
      if (vaddr_bits && (vaddr_bits == 32) != (xlen == 32)) {
        std::cerr << "core (" << cpu_idx << ") has an 'mmu-type' (" << mmu_type
                  << ") that is not valid for RV" << xlen << ".\n";
        exit(1);
      }
      procs[cpu_idx]->set_max_vaddr_bits(vaddr_bits);
    }

    procs[cpu_idx]->reset();

    cpu_idx++;
  }

  if (cpu_idx != cfg->nprocs()) {
    std::cerr << "DTB has " << cpu_idx << " CPUs, but -p or --hartids gave "
              << cfg->nprocs() << "\n";
    exit(1);
  }

  // parse IMSICs & create MMIO portions
  reg_t imsic_m_addr = 0, imsic_s_addr = 0;
  if (fdt_parse_imsics(fdt, &imsic_m_addr, &imsic_s_addr, "riscv,imsics") == 0) {
    for (size_t id = 0; id < cfg->nprocs(); id++) {
      auto proc = procs[id];
      if (proc->extension_enabled_const(EXT_SMAIA) && imsic_m_addr) {
        reg_t mmio_base = IMSIC_M_BASE + proc->get_id() * IMSIC_MMIO_PAGE_SIZE;
        bus.add_device(mmio_base, new imsic_mmio_t(proc->imsic->m));
      }
      if (proc->extension_enabled_const(EXT_SSAIA) && imsic_s_addr) {
        // There are 1 S-mode and up to 63 VS-mode pages per core as defined by riscv,guest-index-bits in DTS
        assert(proc->geilen <= 63);
        reg_t mmio_base = IMSIC_S_BASE + proc->get_id() * IMSIC_MMIO_PAGE_SIZE * 64;
        bus.add_device(mmio_base, new imsic_mmio_t(proc->imsic->s));
        // S+VS files are laid out as S, G1, G2, G3,...
        if (proc->extension_enabled('H')) {
          for (size_t j = 1; j <= proc->geilen; j++) {
            bus.add_device(mmio_base + IMSIC_MMIO_PAGE_SIZE * j,
                new imsic_mmio_t(proc->imsic->vs[j]));
          }
        }
      }
    }
  }

  if (dtb_discovery)
  {
    //Add dtb discovered devices
    std::vector<device_factory_sargs_t> dtb_discovery_plugin_device_factories;
    dtb_discovery::discover_devices_from_dtb(fdt, dtb_discovery_plugin_device_factories);
    device_factories.insert(device_factories.end(),
                          dtb_discovery_plugin_device_factories.begin(),
                          dtb_discovery_plugin_device_factories.end());

    //Remove default memories and use dtb discovered memories
    mems.clear();
    dtb_discovery::discover_memory_from_dtb(fdt, mems);
  }
  //clint, plic, ns16550 are always discovered via dtb, independently from the --dtb_discovery flag
  device_factories.insert(device_factories.end(),
                          plugin_device_factories.begin(),
                          plugin_device_factories.end());

  for (auto& x : mems)
  {
      bus.add_device(x.first, x.second);
  }

  // must be located after procs/harts are set (devices might use sim_t get_* member functions)
  for (size_t i = 0; i < device_factories.size(); i++) {
    const device_factory_t* factory = device_factories[i].first;
    const std::vector<std::string>& sargs = device_factories[i].second;
    reg_t device_base = 0;
    abstract_device_t* device = factory->parse_from_fdt(fdt, this, &device_base, sargs);
    if (device) {
      std::shared_ptr<abstract_device_t> dev_ptr(device);
      add_device(device_base, dev_ptr);

      if (dynamic_cast<clint_t*>(&*dev_ptr)) {
        assert(!clint);
        clint = std::static_pointer_cast<clint_t>(dev_ptr);
      }

      if (dynamic_cast<plic_t*>(&*dev_ptr)) {
        assert(!plic);
        plic = std::static_pointer_cast<plic_t>(dev_ptr);
      }

      if (dynamic_cast<aplic_m_t*>(&*dev_ptr)) {
        assert(!aplic_m);
        aplic_m = std::static_pointer_cast<aplic_m_t>(dev_ptr);
      }
      if (dynamic_cast<aplic_s_t*>(&*dev_ptr)) {
        assert(!aplic_s);
        aplic_s = std::static_pointer_cast<aplic_s_t>(dev_ptr);
      }

      if (dynamic_cast<iopmp_t*>(&*dev_ptr)) {
        assert(!iopmp);
        iopmp = std::static_pointer_cast<iopmp_t>(dev_ptr);
      }
    }
  }

  for (auto& pair : harts) {
    if (auto pc = cfg->start_pc.get(pair.first)) {
      pair.second->get_state()->pc = *pc;
    }
  }
}

sim_t::~sim_t()
{
  for (size_t i = 0; i < procs.size(); i++)
    delete procs[i];
  delete debug_mmu;
}

int sim_t::run()
{
  if (!debug && log)
    set_procs_debug(true);

  htif_t::set_expected_xlen(harts.begin()->second->get_isa().get_max_xlen());

  // htif_t::run() will repeatedly call back into sim_t::idle(), each
  // invocation of which will advance target time
  return htif_t::run();
}

void sim_t::step(size_t n)
{
  for (size_t i = 0, steps = 0; i < n; i += steps)
  {
    steps = std::min(n - i, INTERLEAVE - current_step);
    procs[current_proc]->step(steps);
    if (should_exit())
      return;

    current_step += steps;
    if (current_step == INTERLEAVE)
    {
      current_step = 0;
      procs[current_proc]->get_mmu()->yield_load_reservation();
      if (++current_proc == procs.size()) {
        current_proc = 0;
        reg_t rtc_ticks = INTERLEAVE / INSNS_PER_RTC_TICK;
        for (auto &dev : devices) dev->tick(rtc_ticks);
      }
    }
  }
}
const char* sim_t::get_dts() {
  dts = dtb_to_dts(dtb);
  return dts.c_str(); 
}
void sim_t::add_device(reg_t addr, std::shared_ptr<abstract_device_t> dev) {
  bus.add_device(addr, dev.get());
  devices.push_back(dev);
}

void sim_t::set_debug(bool value)
{
  debug = value;
}

void sim_t::set_histogram(bool value)
{
  histogram_enabled = value;
  for (size_t i = 0; i < procs.size(); i++) {
    procs[i]->set_histogram(histogram_enabled);
  }
}

void sim_t::configure_log(bool enable_log, bool enable_commitlog)
{
  log = enable_log;

  if (!enable_commitlog)
    return;

  for (processor_t *proc : procs) {
    proc->enable_log_commits();
  }
}

void sim_t::set_procs_debug(bool value)
{
  for (size_t i=0; i< procs.size(); i++)
    procs[i]->set_debug(value);
}

bool sim_t::is_debug_module_access(reg_t paddr, size_t len)
{
  return debug_module && bus.find_device(paddr, len).second == &debug_module.value();
}

bool sim_t::mmio_load(reg_t paddr, size_t len, uint8_t* bytes)
{
  if (paddr + len < paddr)
    return false;
  return bus.load(paddr, len, bytes);
}

bool sim_t::mmio_store(reg_t paddr, size_t len, const uint8_t* bytes)
{
  if (paddr + len < paddr)
    return false;
  return bus.store(paddr, len, bytes);
}

bool sim_t::iopmp_ok(const processor_t* proc, reg_t paddr, size_t len, access_type type, bool amo)
{
  return !iopmp || !proc || iopmp->check(proc->get_id(), paddr, len, type, amo);
}

bool sim_t::iopmp_homogeneous(const processor_t* proc, reg_t paddr, size_t len)
{
  return !iopmp || !proc || iopmp->homogeneous(paddr, len);
}

void sim_t::set_rom()
{
  const int reset_vec_size = 8;

  reg_t start_pc = cfg->start_pc.get(0).value_or(get_entry_point());

  uint32_t reset_vec[reset_vec_size] = {
    0x297,                                      // auipc  t0,0x0
    0x28593 + (reset_vec_size * 4 << 20),       // addi   a1, t0, &dtb
    0xf1402573,                                 // csrr   a0, mhartid
    get_core(0)->get_xlen() == 32 ?
      0x0182a283u :                             // lw     t0,24(t0)
      0x0182b283u,                              // ld     t0,24(t0)
    0x28067,                                    // jr     t0
    0,
    uint32_t(start_pc),
    uint32_t(start_pc >> 32)
  };
  if (get_target_endianness() == endianness_big) {
    int i;
    // Instuctions are little endian
    for (i = 0; reset_vec[i] != 0; i++)
      reset_vec[i] = to_le(reset_vec[i]);
    // Data is big endian
    for (; i < reset_vec_size; i++)
      reset_vec[i] = to_be(reset_vec[i]);

    // Correct the high/low order of 64-bit start PC
    if (get_core(0)->get_xlen() != 32)
      std::swap(reset_vec[reset_vec_size-2], reset_vec[reset_vec_size-1]);
  } else {
    for (int i = 0; i < reset_vec_size; i++)
      reset_vec[i] = to_le(reset_vec[i]);
  }

  std::vector<char> rom((char*)reset_vec, (char*)reset_vec + sizeof(reset_vec));

  rom.insert(rom.end(), dtb.begin(), dtb.end());
  const int align = 0x1000;
  rom.resize((rom.size() + align - 1) / align * align);

  std::shared_ptr<rom_device_t> boot_rom(new rom_device_t(rom));
  add_device(DEFAULT_RSTVEC, boot_rom);
}

void sim_t::set_pc_to_entry_point()
{
  for (auto& pair : harts) {
    if (!cfg->start_pc.get(pair.first).has_value()) {
      pair.second->get_state()->pc = get_entry_point();
    }
  }
}

char* sim_t::addr_to_mem(reg_t paddr) {
  auto page_offset = paddr % PGSIZE;
  auto page_addr = paddr - page_offset;

  if (auto it = addr_to_mem_cache.find(page_addr); it != addr_to_mem_cache.end())
    return it->second + page_offset;

  auto desc = bus.find_device(page_addr, PGSIZE);
  if (auto mem = dynamic_cast<abstract_mem_t*>(desc.second)) {
    auto res = mem->contents(page_addr - desc.first);
    addr_to_mem_cache.insert({page_addr, res});
    return res + page_offset;
  }

  return nullptr;
}

const char* sim_t::get_symbol(uint64_t paddr)
{
  return htif_t::get_symbol(paddr);
}

// htif

void sim_t::reset()
{
  if (dtb_enabled)
    set_rom();
  else
    set_pc_to_entry_point();
}

void sim_t::idle()
{
  if (done())
    return;

  if (debug || ctrlc_pressed || next_interactive_action.has_value())
    interactive();
  else {
    if (instruction_limit.has_value()) {
      if (*instruction_limit < INTERLEAVE) {
        // Final step.
        step(*instruction_limit);
        if (!should_exit())
          htif_exit(0);
        *instruction_limit = 0;
        return;
      }
      *instruction_limit -= INTERLEAVE;
    }
    step(INTERLEAVE);
  }

  if (remote_bitbang) {
    remote_bitbang->tick();
    if (!debug && !instruction_limit && debug_module && debug_module->harts_parked()) {
      remote_bitbang->wait(RBB_PARKED_WAIT_MS);
      remote_bitbang->tick();
    }
  }
}

void sim_t::read_chunk(addr_t taddr, size_t len, void* dst)
{
  assert(len == 8);
  auto data = debug_mmu->to_target(debug_mmu->load<uint64_t>(taddr));
  memcpy(dst, &data, sizeof data);
}

void sim_t::write_chunk(addr_t taddr, size_t len, const void* src)
{
  assert(len == 8);
  target_endian<uint64_t> data;
  memcpy(&data, src, sizeof data);
  debug_mmu->store<uint64_t>(taddr, debug_mmu->from_target(data));
}

endianness_t sim_t::get_target_endianness() const
{
  return debug_mmu->is_target_big_endian()? endianness_big : endianness_little;
}

void sim_t::proc_critical_error(unsigned id)
{
  fprintf(stderr, "hart %u: critical error\n", id);
  htif_exit(3); // HTIF encodes failure status 1 as (1 << 1) | 1.
}

void sim_t::proc_reset(unsigned id)
{
  if (debug_module) {
    debug_module->proc_reset(id);
  }
  if (harts.count(id)) {
    if (auto pc = cfg->start_pc.get(id)) {
      harts[id]->get_state()->pc = *pc;
    }
  }
}
