#pragma once

// One emulatable guest MMIO access (a Stage 2 fault with a valid syndrome), offered to every
// subscriber; the claimant leaves a read's raw value in `value` and the dispatcher widens it into the
// guest register and advances ELR. Unclaimed accesses escalate to GuestFaultService.

#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

struct MmioCall {
  TrapContext*  ctx   = nullptr;
  std::uint64_t ipa   = 0;
  std::uint32_t size  = 0; // access size in bytes (1/2/4/8)
  bool          write = false;
  std::uint64_t value = 0; // write: guest data (truncated to size); read: result
  VcpuSlot      self;      // the trapping vCPU, fixed once at the guest entry
  bool          handled = false;
};

struct MmioService : public callback::service<MmioCall*> {};

} // namespace nova
