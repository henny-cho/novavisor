#pragma once

// One emulatable guest MMIO access (a Stage 2 fault with a valid syndrome), dispatched by IPA to the one
// owner that claimed its frame at boot. The handler leaves a read's raw value in `value`; the dispatcher
// widens it into the guest register and advances ELR. An unclaimed or refused access is a guest fault.

#include "nova/abi/guest.hpp"
#include "nova/route.hpp"
#include "trap_handler/emulation.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

struct MmioCall {
  std::uint64_t ipa   = 0;
  std::uint32_t size  = 0; // access size in bytes (1/2/4/8)
  bool          write = false;
  std::uint64_t value = 0; // write: guest data (truncated to size); read: result
  VcpuSlot      self;      // the trapping vCPU, fixed once at the guest entry
};

using MmioHandler = Emulation (*)(MmioCall& call) noexcept;
using MmioRoutes  = RouteTable<std::uint64_t, MmioHandler, 8>;

// Declared into once at init; a second claim of any IPA stops the boot.
struct MmioRouteService : public callback::service<RouteCall<MmioRoutes>*> {};

} // namespace nova
