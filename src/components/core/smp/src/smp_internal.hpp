#pragma once

// State and declarations the smp translation units share; under src/ so peers cannot reach it.

#include "hal/cpu.hpp"
#include "hal/per_cpu.hpp"
#include "nova/abi/guest.hpp"
#include "nova/bounded_vec.hpp"
#include "nova/sync.hpp"
#include "smp/quiesce_model.hpp"
#include "smp/smp.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace nova::smp {

// Physical SGI announcing "your mailbox has work" — EL2's own IPI.
// Guests never see physical SGIs (they get vINTIDs via ICH_LR).
inline constexpr std::uint32_t kCrossCallSgi = 0;
// A queued request holds a token until drained, at most three per slot: the boot slot's start reservation,
// lifecycle begin and watchdog apply; a secondary's CPU_ON reservation, quiesce and ACK.
inline constexpr std::size_t kMailboxCapacity = 3 * kMaxVcpus;

enum class Op : std::uint8_t {
  kStartVm,
  kCpuOn,
  kVmOwnerCall,
  kBeginLifecycle, // the claim word carries reset or stop
  kQuiesceVcpu,
  kQuiesceAck,
};

// VM-level ops (start, lifecycle begin, owner call) carry the VM's boot slot; vm_of() recovers the VM.
// a/b carry CPU_ON's entry and context or the lifecycle epoch.
struct Request {
  Op            op{};
  VcpuSlot      slot;
  std::uint64_t a        = 0;
  std::uint64_t b        = 0;
  VmOwnerCall   callback = nullptr;
};

// One mailbox per core, written by any core under its lock, drained by the owner in IRQ context. Every
// request holds a token, so only a core that stopped draining can fill it.
struct Mailbox {
  sync::SpinLock                        lock;
  BoundedVec<Request, kMailboxCapacity> req;
};

extern PerCpu<Mailbox, CpuAccess::kShared> g_mail; // remote writers hold box.lock

extern PerCpu<std::atomic<std::uint32_t>, CpuAccess::kShared> g_reevaluate; // remote fetch_or, owner exchange

// Set by each secondary as its last bring-up step; the primary's
// bounded wait reads it. acquire/release pairs the secondary's init
// writes with the primary's continuation.
extern PerCpu<std::atomic<bool>, CpuAccess::kShared> g_online;

// Bounded wait for one core to report online.
inline constexpr std::uint64_t kOnlineWaitMs = 100;

// VM lifecycle state is owned by the boot vCPU's core; the claim word (claim_model.hpp) serializes reset,
// stop, cold start and CPU_ON across cores.
extern DomainArray<VmId, lifecycle::QuiesceTracker<kMaxVcpusPerVm>> g_lifecycle;
extern DomainArray<VmId, std::atomic<std::uint64_t>>                g_claim;
extern DomainArray<VmId, bool>                                      g_dma_pending;
extern DomainArray<VmId, bool>                                      g_dma_failed;

enum class LifecycleMode : std::uint8_t { kReset, kStop };

// A cross-call should complete in microseconds, but emulation and
// heavily instrumented builds need margin. Three retries make lifecycle
// failure bounded to roughly 400 ms without spuriously isolating a VM.
inline constexpr std::uint64_t kQuiesceTimeoutMs = 100;
inline constexpr std::uint64_t kDmaPollMs        = 1;

// Mailbox transport (cross_call.cpp).
[[nodiscard]] auto enqueue(cpu::CpuId target, Request r) noexcept -> bool;

// Lifecycle coordinator entry points reached from the mailbox drain
// (vm_lifecycle.cpp).
[[nodiscard]] auto lifecycle_blocks_start(VmId vm) noexcept -> bool;
// A quiesce for `epoch` still concerns the VM's lifecycle (active, or isolated with targets left to retire).
[[nodiscard]] auto carries_epoch(VmId vm, std::uint64_t epoch) noexcept -> bool;
[[nodiscard]] auto start_vm_local(VmId vm) noexcept -> bool;
void               acknowledge_quiesce(VcpuSlot slot, std::uint64_t epoch) noexcept;
[[nodiscard]] auto begin_lifecycle_local(VmId vm) noexcept -> LifecycleResult;

} // namespace nova::smp
