#pragma once

// One guest HVC (SMCCC: function ID in x0), offered to every subscriber; each claims only the IDs it
// implements. Unclaimed, trap_handler answers NOT_SUPPORTED (-1) in x0.

#include "nova/abi/guest.hpp"
#include "nova/arch/trap_context.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

// SMCCC v1.x: unimplemented functions and invalid arguments return -1
// in x0. Shared by the dispatcher and every HvcService subscriber.
inline constexpr std::uint64_t kSmcccNotSupported = ~0ULL;

struct HvcCall {
  TrapContext* ctx = nullptr;
  // Full SMCCC function ID (x0 bits 31:0) — standard ranges like PSCI
  // (0x8400_xxxx) need all 32 bits; NOVA's own IDs stay below 0x10000.
  std::uint32_t func_id = 0;
  VcpuSlot      self; // the trapping vCPU, fixed once at the guest entry
  bool          handled = false;
};

struct HvcService : public callback::service<HvcCall*> {};

} // namespace nova
