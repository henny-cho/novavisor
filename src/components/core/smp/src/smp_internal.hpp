#pragma once

// State the smp translation units share; under src/ so peers cannot reach it.

#include "hal/per_cpu.hpp"
#include "nova/abi/guest.hpp"
#include "nova/bounded_vec.hpp"
#include "nova/sync.hpp"
#include "smp/smp.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace nova::smp {

// Physical SGI announcing "your mailbox has work" — EL2's own IPI.
// Guests never see physical SGIs (they get vINTIDs via ICH_LR).
inline constexpr std::uint32_t kCrossCallSgi = 0;
// A queued request holds a token until drained, at most three per slot: the boot slot's start reservation,
// lifecycle begin and watchdog call; a secondary's CPU_ON reservation, quiesce and ACK.
inline constexpr std::size_t kMailboxCapacity = 3 * kMaxVcpus;

// Keep this core's cross-call SGI pending at its redistributor. Nothing else bounds the time a VM takes from another
// core, so a GIC that leaves it enabled is not one to run on.
void hold_back() noexcept;

// One mailbox per core, written by any core under its lock, drained by the owner in IRQ context. Every
// request holds a token, so only a core that stopped draining can fill it.
struct Mailbox {
  sync::SpinLock                        lock;
  BoundedVec<Request, kMailboxCapacity> req;
};

extern PerCpu<Mailbox, CpuAccess::kShared> g_mail; // remote writers hold box.lock

extern PerCpu<std::atomic<std::uint32_t>, CpuAccess::kShared> g_reevaluate; // remote fetch_or, owner exchange

// Set by each core once its banked init is done; the boot core's bounded wait reads it. acquire/release
// pairs the core's init writes with the reader's continuation.
extern PerCpu<std::atomic<bool>, CpuAccess::kShared> g_online;

// Bounded wait for one core to report online.
inline constexpr std::uint64_t kOnlineWaitUs = 100'000;

} // namespace nova::smp
