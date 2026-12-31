#pragma once

// Cache maintenance for memory EL2 and a guest hand each other. A guest runs with its MMU and caches off until it
// turns them on, so it reads and writes at the PoC while EL2 goes through the caches. QEMU models no caches, so a
// missing or too-weak call shows only on silicon.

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

// Leave [pa, pa+size) in memory alone, whichever side wrote it last: DC CIVAC per DminLine, completed with DSB ISH.
// Call it after EL2 writes, and before EL2 reads what a guest may have written past the caches.
inline void sync_guest_data(std::uintptr_t pa, std::size_t size) noexcept {
  if (size == 0) {
    return;
  }
  const std::uint64_t  v    = ctr();
  const std::uintptr_t line = std::uintptr_t{4} << ((v >> 16) & 0xFU);
  // Only a barrier orders a DC after an uncached store to its line: before the store lands, EL2 could refill the
  // line with the old value.
  __asm__ volatile("dmb sy" ::: "memory");
  for (std::uintptr_t addr = pa & ~(line - 1); addr < pa + size; addr += line) {
    __asm__ volatile("dc civac, %0" ::"r"(addr));
  }
  __asm__ volatile("dsb ish" ::: "memory");
}

// Make code just written to [pa, pa+size) fetchable by every PE: sync to the PoC, then broadcast IC IVAU
// unless CTR_EL0.DIC=1. The ISB synchronizes this PE; the ERET entering a guest synchronizes the others.
inline void sync_guest_code(std::uintptr_t pa, std::size_t size) noexcept {
  if (size == 0) {
    return;
  }
  sync_guest_data(pa, size);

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
