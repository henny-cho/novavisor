#pragma once

// Stage 2 and the guest regime. At RuntimeStart it builds one Stage 2 table set per guest_table() entry
// (BSS, already zeroed by boot.S) and programs VTCR/VTTBR/HCR/MDCR_EL2, so every later ERET to EL1 is
// translated through Stage 2 with guest debug and PMU access trapped.

#include "hal/mem.hpp"

#include <cib/top.hpp>
#include <cstddef>
#include <flow/flow.hpp>

namespace nova::mmu {

// Populate all per-guest table sets, program VTCR/VTTBR/HCR/MDCR for guest
// [0], invalidate TLB. [[noreturn]]-safe — returns normally; the
// Stage 2 MMU is active on return, but has no effect until control
// transfers to EL1.
void init_and_activate() noexcept;

// Program this PE's banked guest-regime registers (VTCR/VTTBR/HCR/MDCR) from
// the tables the primary built. Secondaries run it once during bring-up;
// init_and_activate() already covers the primary.
void activate_cpu() noexcept;

// Retarget VTTBR_EL2 to another guest's table set (index into
// guest_table()). VMID tagging keeps the TLB coherent — no invalidation
// on the switch path. Called by the VCPU scheduler with a valid index.
void switch_vm(std::size_t guest_index) noexcept;

// Warm-reset support: init_and_activate() preserves every guest window
// in the active board's pristine area; reload_guest_image() restores one
// exact window while skipping unchanged blocks. The IVC shared page lies
// outside the windows and is never touched.
[[nodiscard]] auto reload_guest_image(std::size_t guest_index) noexcept -> memory::RestoreStats;

} // namespace nova::mmu

namespace nova {

struct core_mmu_component {
  constexpr static auto INIT = flow::action<"core_mmu_init">([]() noexcept { mmu::init_and_activate(); });

  constexpr static auto config = cib::config(cib::extend<cib::RuntimeStart>(*INIT));
};

} // namespace nova
