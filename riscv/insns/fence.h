// FENCE.TSO and PAUSE are distinct instructions, not FENCE events
if (insn.bits() != MATCH_PAUSE && insn.bits() != 0x8330000f /* fence.tso */)
  p->count_hpm_event(HPM_EVENT_FENCE);
