#pragma once

// Cache maintenance for memory EL2 writes and a guest consumes. A guest enters with its MMU and caches
// off and reads at the PoC, so maintenance cleans to PoC unconditionally: PoU (or CTR_EL0.IDC) can leave
// DRAM stale for its first read. QEMU models no caches, so a too-weak call shows only on silicon.

#include <cstddef>
#include <cstdint>

namespace nova::arch::cache {

// Raw CTR_EL0 — line geometry and maintenance shortcuts of this PE. The boot contract holds every PE to the
// boot PE's value, since every CMO loop uses the executing PE's line size.
[[nodiscard]] inline auto ctr() noexcept -> std::uint64_t {
  std::uint64_t v = 0;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(v));
  return v;
}

// Make data just written to [pa, pa+size) visible to a guest reading at the PoC (MMU-off boot code
// parsing its DTB): DC CVAC per DminLine, completed with DSB ISH.
inline void clean_guest_data(std::uintptr_t pa, std::size_t size) noexcept {
  if (size == 0) {
    return;
  }
  const std::uint64_t  v    = ctr();
  const std::uintptr_t line = std::uintptr_t{4} << ((v >> 16) & 0xFU);
  for (std::uintptr_t addr = pa & ~(line - 1); addr < pa + size; addr += line) {
    __asm__ volatile("dc cvac, %0" ::"r"(addr));
  }
  __asm__ volatile("dsb ish" ::: "memory");
}

// Make code just written to [pa, pa+size) fetchable by every PE: clean to PoC, then broadcast IC IVAU
// unless CTR_EL0.DIC=1. The ISB synchronizes this PE; the ERET entering a guest synchronizes the others.
inline void sync_guest_code(std::uintptr_t pa, std::size_t size) noexcept {
  if (size == 0) {
    return;
  }
  clean_guest_data(pa, size);

  const std::uint64_t v = ctr();
  if ((v & (1ULL << 29)) == 0) { // DIC=0: I-cache invalidation is required
    const std::uintptr_t line = std::uintptr_t{4} << (v & 0xFU);
    for (std::uintptr_t addr = pa & ~(line - 1); addr < pa + size; addr += line) {
      __asm__ volatile("ic ivau, %0" ::"r"(addr));
    }
    __asm__ volatile("dsb ish" ::: "memory");
  }
  __asm__ volatile("isb" ::: "memory");
}

} // namespace nova::arch::cache
