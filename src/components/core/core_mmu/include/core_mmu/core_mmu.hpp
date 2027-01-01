#pragma once

// Stage 2 and the guest regime. RuntimeInit builds one Stage 2 table set per guest_table() entry; each core
// then programs VTCR/VTTBR/HCR/MDCR_EL2 for itself, so every later ERET to EL1 is translated through Stage 2
// with guest debug and PMU access trapped.

#include "contracts/phase.hpp"
#include "nova/abi/guest.hpp"

#include <cib/top.hpp>
#include <flow/flow.hpp>

namespace nova::mmu {

// Build every guest's table set (boot core, once).
void build() noexcept;

// Program this core's banked VTCR/VTTBR/HCR/MDCR_EL2 from the tables build() made (immutable since) and
// invalidate its TLB; nothing translates until control transfers to EL1.
void activate_cpu() noexcept;

// Translate for `next` from the coming ERET on: its VM's Stage 2, and nothing a sibling left in this core's TLB.
// Call it once `next`'s EL1 registers are in place.
void switch_to(VcpuSlot next) noexcept;

} // namespace nova::mmu

namespace nova {

struct core_mmu_component {
  constexpr static auto INIT    = flow::action<"core_mmu_init">([]() noexcept { mmu::build(); });
  constexpr static auto PER_CPU = flow::action<"core_mmu_per_cpu">([]() noexcept { mmu::activate_cpu(); });

  constexpr static auto config = cib::config(cib::extend<cib::RuntimeInit>(*INIT), cib::extend<PerCpuInit>(*PER_CPU));
};

} // namespace nova
