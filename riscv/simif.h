// See LICENSE for license details.

#ifndef _RISCV_SIMIF_H
#define _RISCV_SIMIF_H

#include <map>
#include "decode.h"
#include "common.h"
#include "cfg.h"
#include "memtracer.h"

class processor_t;
class mmu_t;

// this is the interface to the simulator used by the processors and memory
class simif_t
{
public:
  // should return NULL for MMIO addresses
  virtual char* addr_to_mem(reg_t paddr) = 0;
  virtual bool reservable(reg_t paddr) { return addr_to_mem(paddr); }
  // used for MMIO addresses
  virtual bool mmio_fetch(reg_t paddr, size_t len, uint8_t* bytes) { return mmio_load(paddr, len, bytes); }
  virtual bool mmio_load(reg_t paddr, size_t len, uint8_t* bytes) = 0;
  virtual bool mmio_store(reg_t paddr, size_t len, const uint8_t* bytes) = 0;
  // the IOPMP check of a hart access, done after PMP; amo: the read of an AMO
  virtual bool iopmp_ok(const processor_t* proc UNUSED, reg_t paddr UNUSED, size_t len UNUSED,
                        access_type type UNUSED, bool amo UNUSED) { return true; }
  // whether iopmp_ok() gives the same result throughout [paddr, paddr + len)
  virtual bool iopmp_homogeneous(const processor_t* proc UNUSED, reg_t paddr UNUSED,
                                 size_t len UNUSED) { return true; }
  virtual bool is_debug_module_access(reg_t, size_t) { return false; }
  // Callback for processors to let the simulation know they were reset.
  virtual void proc_reset(unsigned id) = 0;
  // Callback for processors to let the simulation know of a critical error.
  // The hart then executes nothing until reset, so a simulation loop that doesn't stop here never ends.
  virtual void proc_critical_error(unsigned /* id */) {}

  virtual const cfg_t &get_cfg() const = 0;
  virtual const std::map<size_t, processor_t*>& get_harts() const = 0;

  virtual const char* get_symbol(uint64_t paddr) = 0;

  virtual ~simif_t() = default;

  unsigned nprocs() const { return get_cfg().nprocs(); }

  mmu_t* debug_mmu;  // debug port into main memory, for use by debug_module
};

#endif
