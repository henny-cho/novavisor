#pragma once

// Boot-time hardware-parameter contract, shared by every board profile. It runs right after the console,
// ahead of every other boot action: the timebase it adopts backs every bounded wait, the GIC bring-up's
// included. Stage-2 parameters are gated in core_mmu, next to the VTCR constants they must match.

#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/panic.hpp"
#include "hal/timer.hpp"
#include "nova/arch/timebase.hpp"

#include <cstdint>

namespace nova::boot_contract {

namespace detail {
// The boot PE's CTR_EL0, recorded before any secondary exists: every CMO derives its line size from the
// executing PE's CTR, which is sound only while all PEs agree.
inline std::uint64_t g_boot_ctr = 0;
} // namespace detail

// Adopt the machine timebase and decode the speculation-barrier features. A timebase the hardware does not
// report usably has no safe fallback: every deadline would saturate to "never" (the slice never preempts,
// the secondary online wait never ends), so this stops the boot with the raw value in the report instead.
inline void enforce() noexcept {
  if (const arch::TimebaseError error = hyp_timer::adopt_timebase(); error != arch::TimebaseError::kNone) {
    panic::fail("timebase: ", arch::to_string(error), " (CNTFRQ_EL0=", console::Dec{hyp_timer::raw_freq()}, ")");
  }
  cpu::adopt_speculation_state();
  detail::g_boot_ctr = cache::ctr();
}

// A secondary joins only if it agrees with the boot PE: CTR_EL0 scopes every CMO, CNTFRQ_EL0 every deadline.
inline void enforce_cpu() noexcept {
  if (cache::ctr() != detail::g_boot_ctr) {
    panic::refuse_core("CTR_EL0 differs from the boot PE (heterogeneous cluster)");
  }
  if (hyp_timer::raw_freq() != hyp_timer::freq()) {
    panic::refuse_core("CNTFRQ_EL0 ", console::Dec{hyp_timer::raw_freq()}, " differs from the adopted ",
                       console::Dec{hyp_timer::freq()});
  }
}

} // namespace nova::boot_contract
