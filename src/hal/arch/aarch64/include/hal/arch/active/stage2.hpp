#pragma once

// The Stage-2 regime: install and retarget it (vmsa/mmu.S) and read the faulting IPA's page.

#include <cstdint>

// activate writes VTTBR/VTCR/HCR/MDCR_EL2 with barriers and invalidates the Stage 1+2 TLB for all VMIDs;
// switch retargets VTTBR_EL2 only (VMID tags keep VMs apart in the TLB and the tables never change after build).
extern "C" void nova_stage2_activate(std::uint64_t vttbr, std::uint64_t vtcr, std::uint64_t hcr,
                                     std::uint64_t mdcr) noexcept;
extern "C" void nova_stage2_switch(std::uint64_t vttbr) noexcept;

namespace nova::arch::stage2 {

inline void activate(std::uint64_t vttbr, std::uint64_t vtcr, std::uint64_t hcr, std::uint64_t mdcr) noexcept {
  nova_stage2_activate(vttbr, vtcr, hcr, mdcr);
}

inline void switch_to(std::uint64_t vttbr) noexcept {
  nova_stage2_switch(vttbr);
}

// Drop what this core cached under the VMID switch_to just installed: Stage 1 and combined translations, and
// instructions, which a vCPU with its MMU off may fetch from beyond a sibling's own maintenance. Only for the
// switch-in path, after the incoming EL1 registers: a walk may refill at once. The ERET synchronizes it.
inline void forget_vmid_before_eret() noexcept {
  __asm__ volatile("isb\n\ttlbi vmalle1\n\tic iallu\n\tdsb nsh" ::: "memory");
}

// HPFAR_EL2: the faulting IPA's page of the Stage 2 abort being handled.
[[nodiscard]] inline auto read_hpfar() noexcept -> std::uint64_t {
  std::uint64_t hpfar = 0;
  __asm__ volatile("mrs %0, hpfar_el2" : "=r"(hpfar));
  return hpfar;
}

} // namespace nova::arch::stage2
