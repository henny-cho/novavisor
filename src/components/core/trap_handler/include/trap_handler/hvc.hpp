#pragma once

// One guest HVC (SMCCC: function ID in x0), dispatched to the one owner that claimed its ID at boot. An ID
// nobody claimed answers NOT_SUPPORTED (-1) in x0.

#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"
#include "nova/route.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

// SMCCC v1.x: unimplemented functions and invalid arguments return -1 in x0.
inline constexpr std::uint64_t kSmcccNotSupported = ~0ULL;

struct HvcCall {
  TrapContext* ctx = nullptr; // the one trap with a multi-register ABI (x0..x6), so it keeps the frame
  // Full SMCCC function ID (x0 bits 31:0): standard ranges like PSCI (0x8400_xxxx) need all 32 bits.
  std::uint32_t func_id = 0;
  VcpuSlot      self; // the trapping vCPU, fixed once at the guest entry
};

using HvcHandler = void (*)(const HvcCall& call) noexcept;
using HvcRoutes  = RouteTable<std::uint32_t, HvcHandler, 32>;

// Declared into once at init; a second claim of any ID stops the boot.
struct HvcRouteService : public callback::service<RouteCall<HvcRoutes>*> {};

} // namespace nova
