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
inline constexpr std::uint32_t kCrossCallSgi     = 0;
inline constexpr std::size_t   kMailboxCapacity  = 16;
inline constexpr std::size_t   kLifecycleReserve = 2 * kMaxGuests * (kMaxVcpusPerVm - 1);
static_assert(kLifecycleReserve < kMailboxCapacity);

enum class Op : std::uint8_t {
  kStartVm,
  kPostVirq,
  kCpuOn,
  kVmOwnerCall,
  kBeginReset,
  kBeginStop,
  kQuiesceVcpu,
  kQuiesceAck,
};

// VM-level ops (start, begin reset/stop, owner call) carry the VM's boot slot; vm_of() recovers the VM.
// a/b carry operation arguments or the reset epoch.
struct Request {
  Op            op{};
  VcpuSlot      slot;
  std::uint64_t a        = 0;
  std::uint64_t b        = 0;
  std::uint64_t c        = 0;
  VmOwnerCall   callback = nullptr;
};

// One mailbox per core, written by any core under its lock, drained by
// the owner in IRQ context. Capacity covers the realistic burst (a
// couple of VMs' worth of doorbells); a full box rejects the request.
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

// VM lifecycle state is owned by the boot vCPU's core. The atomic token
// serializes reset, stop, cold-start, and CPU_ON across cores.
extern DomainArray<VmId, lifecycle::QuiesceTracker<kMaxVcpusPerVm>> g_lifecycle;
extern DomainArray<VmId, std::atomic<std::uint64_t>>                g_lifecycle_token;

enum class LifecycleMode : std::uint8_t {
  kNone,
  kReset,
  kStop,
};

extern DomainArray<VmId, LifecycleMode> g_lifecycle_mode;
extern DomainArray<VmId, bool>          g_dma_pending;
extern DomainArray<VmId, bool>          g_dma_failed;

// Zero means inactive. The reserved value closes the race between a
// caller claiming ownership and the boot owner publishing the
// tracker epoch; remote quiesce commands carry the final epoch.
inline constexpr std::uint64_t kLifecycleInactive = 0;
inline constexpr std::uint64_t kLifecycleReserved = lifecycle::kUnpublishedEpoch;

// A cross-call should complete in microseconds, but emulation and
// heavily instrumented builds need margin. Three retries make lifecycle
// failure bounded to roughly 400 ms without spuriously isolating a VM.
inline constexpr std::uint64_t kQuiesceTimeoutMs = 100;
inline constexpr std::uint64_t kDmaPollMs        = 1;

struct BeginLifecycleResult {
  bool accepted          = false;
  bool schedule_required = false;
};

// Mailbox transport (cross_call.cpp).
[[nodiscard]] auto enqueue(cpu::CpuId target, Request r, bool lifecycle = false) noexcept -> bool;

// Lifecycle coordinator entry points reached from the mailbox drain
// (vm_lifecycle.cpp).
[[nodiscard]] auto lifecycle_token(VmId vm) noexcept -> std::uint64_t;
[[nodiscard]] auto lifecycle_blocks_start(VmId vm) noexcept -> bool;
[[nodiscard]] auto start_vm_local(VmId vm) noexcept -> bool;
void               acknowledge_quiesce(VcpuSlot slot, std::uint64_t epoch) noexcept;
[[nodiscard]] auto begin_lifecycle_local(VmId vm, LifecycleMode mode) noexcept -> BeginLifecycleResult;

} // namespace nova::smp
