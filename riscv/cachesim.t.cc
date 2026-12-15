#include "cachesim.h"
#include <cstdint>
#include <cstdio>

// Expose the protected state needed to check which lines an access touched.
class test_cache_t : public cache_sim_t
{
 public:
  test_cache_t(size_t sets, size_t ways, size_t linesz, const char* name)
    : cache_sim_t(sets, ways, linesz, name) {}
  bool present(uint64_t addr) { return check_tag(addr) != NULL; }
  bool dirty(uint64_t addr) { return present(addr) && (*check_tag(addr) & DIRTY); }
  uint64_t reads() const { return read_accesses; }
  uint64_t read_miss_count() const { return read_misses; }
  uint64_t writes() const { return write_accesses; }
  uint64_t write_miss_count() const { return write_misses; }
};

static bool ok = true;

static void expect(bool cond, const char* what)
{
  if (!cond) {
    fprintf(stderr, "FAILED: %s\n", what);
    ok = false;
  }
}

int main()
{
  {
    // A 16-byte read at 0x1000 covers the 8-byte lines 0x1000 and 0x1008.
    test_cache_t l2(1, 4, 8, "L2");
    test_cache_t l1(4, 1, 8, "L1");
    l1.set_miss_handler(&l2);
    l1.access(0x1000, 16, false);
    expect(l1.present(0x1000), "first line of a cross-line read is filled");
    expect(l1.present(0x1008), "second line of a cross-line read is filled");
    expect(l1.reads() == 2, "a cross-line read counts as one access per line");
    expect(l1.read_miss_count() == 2, "each missed line of a cross-line read counts as a miss");
    expect(l2.reads() == 2, "each missed line is requested from the next level");

    // Both lines are now resident, so another read of either one hits.
    l1.access(0x1008, 8, false);
    expect(l1.read_miss_count() == 2, "read of the second line hits");
  }

  {
    // A misaligned 8-byte store at 0x2004 covers lines 0x2000 and 0x2008.
    test_cache_t l1(4, 1, 8, "L1");
    l1.access(0x2004, 8, true);
    expect(l1.dirty(0x2000), "first line of a cross-line store is dirty");
    expect(l1.dirty(0x2008), "second line of a cross-line store is dirty");
    expect(l1.writes() == 2, "a cross-line store counts as one access per line");
    expect(l1.write_miss_count() == 2, "each missed line of a cross-line store counts as a miss");
  }

  {
    // A read of the last line below 2^64 must touch that line and stop.
    test_cache_t l1(4, 1, 8, "L1");
    l1.access(UINT64_MAX - 7, 8, false);
    expect(l1.present(UINT64_MAX - 7), "the last line is filled");
    expect(l1.reads() == 1, "the last line counts as one access");
  }

  return ok ? 0 : -1;
}
