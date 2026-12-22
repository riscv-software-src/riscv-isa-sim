require_extension('P');
require_rv32;
WRITE_RD(sext32(P_SAT(32, P_SAT(32, (sreg_t)RS1 << 1) + (sreg_t)RS2)));
