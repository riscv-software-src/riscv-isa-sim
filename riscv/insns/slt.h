if (insn.bits() == MATCH_SLT)
  p->count_hpm_event(HPM_EVENT_SLT_X0);
WRITE_RD(sreg_t(RS1) < sreg_t(RS2));
