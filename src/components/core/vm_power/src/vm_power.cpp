// VM power. A lifecycle claims the VM's claim word, then the boot vCPU's owner core runs it: every live
// vCPU retires and acknowledges, DMA drains and detaches, and only then is memory restored or the VM left
// off. Starts reserve a vCPU slot and complete on its owner core.

#include "vm_power/vm_power.hpp"

#include "contracts/dma_quiesce.hpp"
#include "contracts/vm_reset.hpp"
#include "core_mmu/core_mmu.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/panic.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "smp/smp.hpp"
#include "soft_timer/soft_timer.hpp"
#include "vm_power/claim_model.hpp"
#include "vm_power/lifecycle_model.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace nova::vm_power {
namespace {

enum class LifecycleMode : std::uint8_t { kReset, kStop };
enum class Instance : std::uint8_t { kCold, kWarm };

// A cross-call should complete in microseconds, but emulation and heavily instrumented builds need margin:
// three retries bound a lifecycle failure to roughly 400 ms without spuriously isolating a VM.
inline constexpr std::uint64_t kQuiesceTimeoutMs = 100;
inline constexpr std::uint64_t kDmaPollMs        = 1;

// Any core changes the claim word, only through claim_model's transitions; the rest of the per-VM state
// belongs to the VM boot vCPU's owner core.
DomainArray<VmId, std::atomic<std::uint64_t>>                g_claim; // [63:62] phase, [61] stop, [60:0] epoch
DomainArray<VmId, lifecycle::QuiesceTracker<kMaxVcpusPerVm>> g_lifecycle;
lifecycle::RestartBudget<kMaxGuests>                         g_budget;
DomainArray<VmId, lifecycle::DmaGate>                        g_dma;
DomainArray<VmId, soft_timer::Timer>                         g_quiesce_timer;
DomainArray<VmId, soft_timer::Timer>                         g_dma_poll_timer;
// When each VM's current lifecycle began, on the trace ring's clock, so its terminal record is a span.
DomainArray<VmId, std::uint64_t> g_lifecycle_since;
// Set by autostart; before it VM power is preflight: a DMA fault is the probe's own, renew_preboot is allowed.
std::atomic<bool> g_open{false};

// The ring's outcome vocabulary, mirrored so an emit site reads as a word.
enum class LifecycleOutcome : std::uint8_t {
  kStopped     = NOVA_TRACE_LC_STOPPED,
  kRestarted   = NOVA_TRACE_LC_RESTARTED,
  kLeftStopped = NOVA_TRACE_LC_LEFT_STOPPED,
  kDmaFailed   = NOVA_TRACE_LC_DMA_FAILED,
  kIsolated    = NOVA_TRACE_LC_ISOLATED,
};

// One record per lifecycle, spanning from its start to now.
void record_lifecycle_end(VmId vm, LifecycleOutcome outcome) noexcept {
  trace_emit(NOVA_TRACE_EV_VM_LIFECYCLE, static_cast<std::uint32_t>(vm.raw()), g_lifecycle_since[vm],
             static_cast<std::uint64_t>(outcome) | (vcpu::generation(vm) << NOVA_TRACE_PAIR_SHIFT));
}

void finish(VmId vm) noexcept;
void on_lifecycle_timeout(VmId vm) noexcept;
void on_dma_drain(VmId vm) noexcept;

// The DMA half of VM power, published to whichever device stack subscribes; unclaimed means no DMA.
[[nodiscard]] auto dma_quiesce(DmaQuiesceOp op, VmId vm, std::uint64_t generation = 0) noexcept -> DmaQuiesceResult {
  DmaQuiesceCall call{.op = op, .vm = vm, .generation = generation};
  cib::service<DmaQuiesceService>(&call);
  return dma_quiesce_outcome(call.handled, call.result);
}

[[nodiscard]] auto claim_word(VmId vm) noexcept -> std::uint64_t {
  return g_claim[vm].load(std::memory_order_acquire);
}

// Apply one pure transition (claim_model.hpp) to the VM's claim word; returns the word it replaced.
template <typename Transition>
[[nodiscard]] auto transition(VmId vm, Transition next) noexcept -> std::uint64_t {
  std::uint64_t seen = claim_word(vm);
  while (!g_claim[vm].compare_exchange_weak(seen, next(seen), std::memory_order_acq_rel)) {
  }
  return seen;
}

[[nodiscard]] auto claim(VmId vm, LifecycleMode mode) noexcept -> bool {
  std::uint64_t seen = claim_word(vm);
  while (const std::optional<std::uint64_t> next = lifecycle::claim_idle(seen, mode == LifecycleMode::kStop)) {
    if (g_claim[vm].compare_exchange_weak(seen, *next, std::memory_order_acq_rel)) {
      return true;
    }
  }
  return false; // a lifecycle owns the VM
}

// A lifecycle owns the VM, so no vCPU of it may start.
[[nodiscard]] auto blocked(VmId vm) noexcept -> bool {
  return lifecycle::phase_of(claim_word(vm)) != lifecycle::Phase::kIdle;
}

// Back to idle: a stop marked on the word goes with it, the epoch stays so late messages stay stale.
void release(VmId vm) noexcept {
  static_cast<void>(transition(vm, lifecycle::settle)); // the word replaced decides nothing here
}

// Latched for good: memory a vCPU or a device may still reach is never restored, and starts stay denied.
void isolate(VmId vm, LifecycleOutcome outcome) noexcept {
  static_cast<void>(transition(vm, lifecycle::isolate)); // only the active lifecycle isolates itself
  record_lifecycle_end(vm, outcome);
}

// The previous instance is gone: reseed the boot vCPU, mint the next token, let every device model drop
// the VM's state. 0 when core_vcpu refused the reseed.
[[nodiscard]] auto next_instance(VmId vm) noexcept -> std::uint64_t {
  const std::uint64_t generation = vcpu::reseed_boot(vm);
  if (generation != 0U) {
    VmResetCall reset{.vm = vm};
    cib::service<VmResetService>(&reset);
  }
  return generation;
}

void restore_image(VmId vm) noexcept {
  const std::uint64_t started  = hyp_timer::now();
  const auto          restored = mmu::reload_guest_image(vm.raw());
  // The boot contract refuses a zero timebase; the guard keeps this report from being the one place that
  // divides by it unchecked.
  const std::uint64_t hz = hyp_timer::freq();
  const std::uint64_t ms = hz != 0 ? (hyp_timer::now() - started) * 1000U / hz : 0;
  console::line("[vm_power] VM ", console::Dec{vm.raw()}, " restored ", console::Dec{restored.written_bytes}, "/",
                console::Dec{restored.examined_bytes}, " bytes in ", console::Dec{ms}, " ms\n");
}

// Owner core, every vCPU off: bring the next instance up with DMA attached to its generation before it runs.
[[nodiscard]] auto boot_instance(VmId vm, Instance kind) noexcept -> bool {
  if (kind == Instance::kCold) {
    g_budget.refill(vm.raw());
  } else {
    g_budget.spend(vm.raw());
    restore_image(vm); // before the reseed, so the guest's virtual counter starts as it runs
  }
  const std::uint64_t generation = next_instance(vm);
  if (generation == 0U || dma_quiesce(DmaQuiesceOp::kResume, vm, generation) != DmaQuiesceResult::kComplete) {
    return false;
  }
  if (vcpu::publish_boot(vm)) {
    return true;
  }
  static_cast<void>(dma_quiesce(DmaQuiesceOp::kBegin, vm)); // detach again; the VM stays off either way
  return false;
}

// A guest marks its stop while still published on (stop_current), so it was either in the live set and has
// acked since, or marked before begin's scan: either way the bit is final once every ACK is in.
void finish(VmId vm) noexcept {
  const std::uint64_t word = claim_word(vm);
  if (lifecycle::phase_of(word) != lifecycle::Phase::kActive) {
    return;
  }
  const bool stop   = lifecycle::stop_of(word);
  const auto action = lifecycle::finish_action(g_lifecycle[vm].ready(), stop, g_dma[vm], g_budget.left(vm.raw()));
  if (action == lifecycle::FinishAction::kWait) {
    return;
  }
  soft_timer::cancel(g_quiesce_timer[vm]);
  soft_timer::cancel(g_dma_poll_timer[vm]);

  switch (action) {
  case lifecycle::FinishAction::kWait:
    std::unreachable(); // returned above
  case lifecycle::FinishAction::kIsolate:
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " stopped after DMA isolation failure\n");
    isolate(vm, LifecycleOutcome::kDmaFailed);
    return;
  case lifecycle::FinishAction::kStop:
    release(vm);
    if (stop) {
      console::line("[vm_power] VM ", console::Dec{vm.raw()}, " stopped\n");
    } else {
      console::line("[vm_power] VM ", console::Dec{vm.raw()}, " restart budget exhausted — stopping\n");
    }
    record_lifecycle_end(vm, stop ? LifecycleOutcome::kStopped : LifecycleOutcome::kLeftStopped);
    return;
  case lifecycle::FinishAction::kRestore: {
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " quiesced — restoring\n");
    const bool restarted = boot_instance(vm, Instance::kWarm);
    release(vm); // held through the restore: no start can reserve the VM while memory moves
    console::line("[vm_power] VM ", console::Dec{vm.raw()},
                  restarted ? " reset state ready\n" : " reset left stopped\n");
    record_lifecycle_end(vm, restarted ? LifecycleOutcome::kRestarted : LifecycleOutcome::kLeftStopped);
    return;
  }
  }
}

void arm_lifecycle_timeout(VmId vm) noexcept {
  soft_timer::arm<&on_lifecycle_timeout>(g_quiesce_timer[vm], hyp_timer::deadline_after_ms(kQuiesceTimeoutMs), vm);
}

void arm_dma_poll(VmId vm) noexcept {
  soft_timer::arm<&on_dma_drain>(g_dma_poll_timer[vm], hyp_timer::deadline_after_ms(kDmaPollMs), vm);
}

// An isolated lifecycle keeps draining its devices; only an active one can finish.
void on_dma_drain(VmId vm) noexcept {
  if (g_dma[vm] != lifecycle::DmaGate::kPending || lifecycle::phase_of(claim_word(vm)) == lifecycle::Phase::kIdle) {
    return;
  }
  switch (dma_quiesce(DmaQuiesceOp::kPoll, vm)) {
  case DmaQuiesceResult::kPending:
    arm_dma_poll(vm);
    return;
  case DmaQuiesceResult::kComplete:
    g_dma[vm] = lifecycle::DmaGate::kNone;
    break;
  case DmaQuiesceResult::kFailed:
    g_dma[vm] = lifecycle::DmaGate::kFailed;
    break;
  }
  finish(vm);
}

// One quiesce of one target, carried to its owner core and acknowledged back to the coordinator.
struct Quiesce {
  VcpuSlot      slot;
  std::uint64_t epoch = 0;
};

// Coordinator: count the ACK if it belongs to the active lifecycle.
void acknowledge(const Quiesce& ack) noexcept {
  const VmId vm = vm_of(ack.slot);
  if (!lifecycle::active_in(claim_word(vm), ack.epoch)) {
    return; // late: its lifecycle settled or was isolated
  }
  if (g_lifecycle[vm].acknowledge(vcpu_of(ack.slot)) == lifecycle::AckResult::kReady) {
    finish(vm);
  }
}

// Target's owner core: retire it while its lifecycle still concerns it (an isolated one keeps retiring late
// targets), then acknowledge. A resident target leaves at this core's next guest exit.
void quiesce(const Quiesce& request) noexcept {
  const VmId vm = vm_of(request.slot);
  if (!lifecycle::carries(claim_word(vm), request.epoch)) {
    return; // stale: from a settled or superseded lifecycle
  }
  vcpu::retire_vcpu(request.slot);
  if (smp::run_on<&acknowledge>(vcpu::owner(boot_slot(vm)), request) == smp::RunResult::kUnreachable) {
    console::line("[vm_power] failed to return quiesce ACK\n");
  }
}

// An unsent quiesce leaves its bit pending, so the timeout path resends it.
void send_quiesce(VcpuSlot slot, std::uint64_t epoch) noexcept {
  if (smp::run_on<&quiesce>(vcpu::owner(slot), Quiesce{.slot = slot, .epoch = epoch}) == smp::RunResult::kUnreachable) {
    console::line("[vm_power] VM ", console::Dec{vm_of(slot).raw()}, " quiesce send deferred: mailbox full\n");
  }
}

void on_lifecycle_timeout(VmId vm) noexcept {
  const std::uint64_t word = claim_word(vm);
  if (lifecycle::phase_of(word) != lifecycle::Phase::kActive) {
    return;
  }
  const std::uint64_t epoch   = lifecycle::epoch_of(word);
  auto&               tracker = g_lifecycle[vm];
  switch (tracker.on_timeout()) {
  case lifecycle::TimeoutResult::kIgnored:
    return;
  case lifecycle::TimeoutResult::kRetry: {
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " quiesce retry ", console::Dec{tracker.retries()},
                  " pending mask 0x", console::Hex{tracker.pending_mask()}, "\n");
    const std::uint32_t pending = tracker.pending_mask();
    for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
      if ((pending & (std::uint32_t{1} << v)) != 0U) {
        send_quiesce(*slot, epoch);
      }
    }
    if (lifecycle::active_in(claim_word(vm), epoch)) {
      arm_lifecycle_timeout(vm); // still this lifecycle, still waiting
    }
    return;
  }
  case lifecycle::TimeoutResult::kFailed:
    // Memory must remain untouched: at least one vCPU may still be executing it. Isolation keeps starts
    // denied, while late quiesce requests for this epoch may still retire their targets.
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " lifecycle timed out — isolated, pending mask 0x",
                  console::Hex{tracker.pending_mask()}, "\n");
    const std::uint32_t pending = tracker.pending_mask();
    for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
      if ((pending & (std::uint32_t{1} << v)) != 0U) {
        vcpu::cancel_start(*slot);
      }
    }
    isolate(vm, LifecycleOutcome::kIsolated);
    return;
  }
}

// Boot vCPU's owner core: start the claimed lifecycle. A local vCPU retired here leaves its core at the next
// guest exit.
[[nodiscard]] auto begin(VmId vm) noexcept -> LifecycleResult {
  if (lifecycle::phase_of(claim_word(vm)) != lifecycle::Phase::kReserved) {
    return LifecycleResult::kRefused; // not a claim awaiting its begin: nothing of ours to start
  }

  std::uint32_t live_mask = 0;
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    if (vcpu::vcpu_on(*slot)) {
      live_mask |= std::uint32_t{1} << v;
    }
  }

  // Validate every foreign owner before anything is visible: once one quiesce is sent, cancelling could
  // stop only part of the VM.
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    const cpu::CpuId owner = vcpu::owner(*slot);
    if ((live_mask & (std::uint32_t{1} << v)) != 0U && owner != cpu::id() && !smp::online(owner)) {
      release(vm);
      console::line("[vm_power] VM ", console::Dec{vm.raw()}, " lifecycle refused: target core offline\n");
      return LifecycleResult::kRefused;
    }
  }

  g_lifecycle[vm].begin(live_mask);
  // Reserved -> active keeps the epoch the claim minted and any stop marked meanwhile.
  const std::uint64_t reserved = transition(vm, lifecycle::activate);
  const std::uint64_t epoch    = lifecycle::epoch_of(reserved); // every quiesce carries it
  g_lifecycle_since[vm]        = hyp_timer::now_relaxed();
  console::line("[vm_power] VM ", console::Dec{vm.raw()},
                lifecycle::stop_of(reserved) ? " stop epoch " : " reset epoch ", console::Dec{epoch},
                " pending mask 0x", console::Hex{live_mask}, "\n");

  switch (dma_quiesce(DmaQuiesceOp::kBegin, vm)) {
  case DmaQuiesceResult::kComplete:
    g_dma[vm] = lifecycle::DmaGate::kNone;
    break;
  case DmaQuiesceResult::kPending:
    g_dma[vm] = lifecycle::DmaGate::kPending;
    arm_dma_poll(vm);
    break;
  case DmaQuiesceResult::kFailed:
    g_dma[vm] = lifecycle::DmaGate::kFailed;
    break;
  }

  arm_lifecycle_timeout(vm);
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    if ((live_mask & (std::uint32_t{1} << v)) != 0U) {
      send_quiesce(*slot, epoch); // a local target retires and acknowledges right here
    }
  }
  finish(vm); // an empty or all-local live set is ready now
  return LifecycleResult::kAccepted;
}

// Owner side of a remote begin; a refused begin released its claim and said why.
void begin_remote(const VmId& vm) noexcept {
  static_cast<void>(begin(vm)); // the requester already answered kAccepted
}

// Start the lifecycle this caller just claimed, here or on the coordinator; a refusal releases the claim.
[[nodiscard]] auto begin_claimed(VmId vm) noexcept -> LifecycleResult {
  const cpu::CpuId owner = vcpu::owner(boot_slot(vm));
  if (owner == cpu::id()) {
    return begin(vm); // the claim word carries the mode
  }
  if (smp::run_on<&begin_remote>(owner, vm) == smp::RunResult::kUnreachable) {
    release(vm); // the idle word drops a stop marked on it too
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " lifecycle refused: coordinator mailbox unavailable\n");
    return LifecycleResult::kRefused;
  }
  return LifecycleResult::kAccepted;
}

// One claim-serialized begin for every reset and stop; it never touches a frame.
[[nodiscard]] auto request_lifecycle(VmId vm, LifecycleMode mode) noexcept -> LifecycleResult {
  return claim(vm, mode) ? begin_claimed(vm) : LifecycleResult::kBusy;
}

// A caller resident in `vm` never returns into it once a lifecycle owns the VM; its trap exit switches.
[[nodiscard]] auto leave(VmId vm, LifecycleResult begun) noexcept -> LifecycleResult {
  if (const std::optional<VcpuSlot> self = vcpu::resident();
      begun == LifecycleResult::kAccepted && self && vm_of(*self) == vm) {
    vcpu::retire_vcpu(*self);
  }
  return begun;
}

[[nodiscard]] auto stop(VmId vm) noexcept -> LifecycleResult {
  return vcpu::vm_on(vm) ? leave(vm, request_lifecycle(vm, LifecycleMode::kStop)) : LifecycleResult::kOff;
}

// Fault recovery that did not start says why; the fault itself was already reported.
void report_fault_recovery(VmId vm, LifecycleResult result) noexcept {
  switch (result) {
  case LifecycleResult::kAccepted:
  case LifecycleResult::kOff:
    return;
  case LifecycleResult::kBusy:
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " fault recovery covered by the lifecycle in flight\n");
    return;
  case LifecycleResult::kRefused:
    console::line("[vm_power] VM ", console::Dec{vm.raw()}, " fault recovery refused — vCPU stays off\n");
    return;
  }
}

// Any core: the generation and power checks are atomic reads, and reset routes to the boot owner.
void recover_dma_fault(VmId vm, std::uint64_t stream_id, std::uint64_t generation) noexcept {
  if (vcpu::generation(vm) != generation || !vcpu::vm_on(vm)) {
    return;
  }
  console::line("[vm_power] DMA fault in VM ", console::Dec{vm.raw()}, " sid ", console::Dec{stream_id}, " generation ",
                console::Dec{generation}, " — resetting\n");
  report_fault_recovery(vm, reset(vm));
}

// A start's request, carried to the target's owner core.
struct StartArgs {
  VcpuSlot      slot;
  std::uint64_t entry      = 0;
  std::uint64_t context_id = 0;
};

// Owner side of VM_START: a cold boot of the boot vCPU, unless a lifecycle claimed the VM meanwhile.
void complete_vm_start(const StartArgs& args) noexcept {
  if (blocked(vm_of(args.slot)) || !boot_instance(vm_of(args.slot), Instance::kCold)) {
    vcpu::cancel_start(args.slot);
  }
}

// Owner side of CPU_ON. A re-onlined boot vCPU starts a new instance; core_vcpu moves the token with it.
void complete_cpu_on(const StartArgs& args) noexcept {
  if (blocked(vm_of(args.slot)) || !vcpu::start_vcpu(args.slot, args.entry, args.context_id)) {
    vcpu::cancel_start(args.slot);
  }
}

// VM_START and CPU_ON: reserve, complete on the owner core, roll the reservation back on any refusal.
template <auto Complete>
[[nodiscard]] auto start_slot(VcpuSlot slot, std::uint64_t entry, std::uint64_t context_id) noexcept -> StartResult {
  if (blocked(vm_of(slot))) {
    return StartResult::kDenied;
  }
  if (!vcpu::reserve_start(slot)) {
    switch (vcpu::power_state(slot)) {
    case vcpu::PowerState::kOn:
    case vcpu::PowerState::kOffPending:
      return StartResult::kAlreadyOn;
    case vcpu::PowerState::kOnPending:
      return StartResult::kOnPending;
    case vcpu::PowerState::kOff:
      return StartResult::kFailed;
    }
  }
  if (blocked(vm_of(slot))) { // a claim raced the reservation
    vcpu::cancel_start(slot);
    return StartResult::kDenied;
  }
  switch (smp::run_on<Complete>(vcpu::owner(slot), StartArgs{.slot = slot, .entry = entry, .context_id = context_id})) {
  case smp::RunResult::kRanHere: // the published state is the local verdict
    return vcpu::power_state(slot) == vcpu::PowerState::kOn ? StartResult::kAccepted : StartResult::kFailed;
  case smp::RunResult::kQueued: // the caller observes the boot through its own synchronization
    return StartResult::kAccepted;
  case smp::RunResult::kUnreachable:
    break;
  }
  vcpu::cancel_start(slot);
  return StartResult::kFailed;
}

// No sibling of `self` runs or is starting: every other vCPU is off or leaving with its own CPU_OFF.
[[nodiscard]] auto last_on(VcpuSlot self) noexcept -> bool {
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm_of(self), v); ++v) {
    const vcpu::PowerState state = vcpu::power_state(*slot);
    if (*slot != self && (state == vcpu::PowerState::kOn || state == vcpu::PowerState::kOnPending)) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] auto in_flight(VmId vm) noexcept -> bool {
  const lifecycle::Phase phase = lifecycle::phase_of(claim_word(vm));
  return phase == lifecycle::Phase::kReserved || phase == lifecycle::Phase::kActive;
}

} // namespace

auto start(VmId vm) noexcept -> StartResult {
  if (vcpu::vm_on(vm)) {
    return StartResult::kAlreadyOn;
  }
  if (dma_quiesce(DmaQuiesceOp::kCanStart, vm) != DmaQuiesceResult::kComplete) {
    return StartResult::kDenied;
  }
  return start_slot<&complete_vm_start>(boot_slot(vm), 0, 0);
}

auto reset(VmId vm) noexcept -> LifecycleResult {
  return vcpu::vm_on(vm) ? leave(vm, request_lifecycle(vm, LifecycleMode::kReset)) : LifecycleResult::kOff;
}

// The stop is marked while the caller is still published on, so a lifecycle in flight either waits for
// its ACK or sees the mark at activation; the caller then retires whatever the claim said, never resuming.
void stop_current(VcpuSlot self) noexcept {
  const VmId vm = vm_of(self);
  if (lifecycle::phase_of(transition(vm, lifecycle::claim_or_mark_stop)) == lifecycle::Phase::kIdle) {
    static_cast<void>(begin_claimed(vm)); // the claim just taken; a refusal releases it and logs why
  }
  vcpu::retire_vcpu(self);
}

auto cpu_on(VcpuSlot slot, std::uint64_t entry, std::uint64_t context_id) noexcept -> StartResult {
  return start_slot<&complete_cpu_on>(slot, entry, context_id);
}

// The last vCPU out stops its VM. Each caller reads as leaving before it looks at its siblings, so of two
// leaving at once at least one sees the other and claims the stop; the claim lands before that caller's
// retire, so the VM is never all-off and unclaimed. kBusy: a lifecycle in flight decides the VM instead.
void cpu_off(VcpuSlot self) noexcept {
  vcpu::begin_off(self);
  std::atomic_thread_fence(std::memory_order_seq_cst); // orders this store before the siblings' loads
  const bool claimed = last_on(self) && claim(vm_of(self), LifecycleMode::kStop);
  vcpu::retire_vcpu(self);
  if (claimed) {
    static_cast<void>(begin_claimed(vm_of(self))); // a refusal releases the claim and says why
  }
}

auto renew_preboot(VmId vm) noexcept -> std::uint64_t {
  const bool seeded = vcpu::power_state(boot_slot(vm)) == vcpu::PowerState::kOn; // the instance core_vcpu booted
  return !g_open.load(std::memory_order_acquire) && seeded ? next_instance(vm) : 0;
}

void autostart() noexcept {
  // VM 0 booted at core_vcpu init and cannot be withheld, so an instance whose devices will not attach stops
  // the boot instead of running without them.
  const VmId boot_vm = VmId::at<0>();
  if (dma_quiesce(DmaQuiesceOp::kResume, boot_vm, vcpu::generation(boot_vm)) != DmaQuiesceResult::kComplete) {
    panic::fail("[vm_power] VM 0 DMA attach failed");
  }
  g_open.store(true, std::memory_order_release);
  for (std::size_t i = 1; const auto vm = vm_id(i); ++i) {
    if (guest_table()[i].auto_start && start(*vm) != StartResult::kAccepted) {
      console::line("[vm_power] VM ", console::Dec{i}, " autostart failed\n");
    }
  }
}

} // namespace nova::vm_power

namespace nova {

namespace {

// The three power operations, offered to the host: the functions the guest-facing paths already call. Out
// of range is told apart from refused, so an advertised VM band is one the handler really enforces.
auto command_stop(command::Record c) noexcept -> std::uint64_t {
  const std::optional<VmId> vm = vm_id(c.a);
  if (!vm) {
    return NOVA_CMD_RESULT_RANGE;
  }
  return vm_power::stop(*vm) == vm_power::LifecycleResult::kAccepted ? NOVA_CMD_RESULT_OK : NOVA_CMD_RESULT_STATE;
}

auto command_reset(command::Record c) noexcept -> std::uint64_t {
  const std::optional<VmId> vm = vm_id(c.a);
  if (!vm) {
    return NOVA_CMD_RESULT_RANGE;
  }
  return vm_power::reset(*vm) == vm_power::LifecycleResult::kAccepted ? NOVA_CMD_RESULT_OK : NOVA_CMD_RESULT_STATE;
}

auto command_start(command::Record c) noexcept -> std::uint64_t {
  const std::optional<VmId> vm = vm_id(c.a);
  if (!vm) {
    return NOVA_CMD_RESULT_RANGE;
  }
  return vm_power::start(*vm) == vm_power::StartResult::kAccepted ? NOVA_CMD_RESULT_OK : NOVA_CMD_RESULT_STATE;
}

} // namespace

// The band is the expression the handlers check against, so what the page offers and what a command is
// refused for cannot drift.
void vm_power_component::commands(CommandCall* call) noexcept {
  const auto         last = static_cast<std::uint32_t>(guest_table().size() - 1);
  const command::Arg vm{.kind = NOVA_CMD_ARG_VM, .lo = 0, .hi = last};
  call->declare({.op = NOVA_CMD_OP_STOP, .words = 1, .a = vm, .run = &command_stop});
  call->declare({.op = NOVA_CMD_OP_RESET, .words = 1, .a = vm, .run = &command_reset});
  call->declare({.op = NOVA_CMD_OP_START, .words = 1, .a = vm, .run = &command_start});
}

// Where each VM is in a power transition and how many warm restarts it has spent.
void vm_power_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(&vm_power::g_lifecycle, sizeof vm_power::g_lifecycle);
  call->declare(&vm_power::g_claim, sizeof vm_power::g_claim);
  call->declare(&vm_power::g_budget, sizeof vm_power::g_budget);
}

void vm_power_component::veto_halt(HaltCall* call) noexcept {
  for (std::size_t i = 0; const auto vm = vm_id(i); ++i) {
    if (vm_power::in_flight(*vm)) {
      call->vetoed = true;
      return;
    }
  }
}

void vm_power_component::hvc_routes(RouteCall<HvcRoutes>* call) noexcept {
  call->declare(NOVA_HVC_FN_VM_START, &vm_power_component::handle_hvc);
}

// Ungranted, invalid and running all read -1: a caller without authority learns nothing about the VM.
void vm_power_component::handle_hvc(const HvcCall& call) noexcept {
  const std::optional<VmId> target  = vm_id(call.ctx->x[1]); // guest-controlled
  const bool                started = target && guest_table()[vm_of(call.self).raw()].may_start(*target) &&
                       vm_power::start(*target) == vm_power::StartResult::kAccepted;
  call.ctx->x[0] = started ? 0 : kSmcccNotSupported;
}

// The faulting vCPU is still resident and on, so the claim is visible before core_vcpu retires it.
void vm_power_component::handle_vm_fault(VmFaultCall* call) noexcept {
  vm_power::report_fault_recovery(call->vm, vm_power::request_lifecycle(call->vm, vm_power::LifecycleMode::kReset));
}

void vm_power_component::handle_dma_fault(DmaFaultCall* call) noexcept {
  call->handled                  = true;
  const dma::FaultNotice& notice = call->notice;
  if (!vm_power::g_open.load(std::memory_order_acquire)) {
    return;
  }
  vm_power::recover_dma_fault(notice.owner_vm, notice.stream_id, notice.generation);
}

} // namespace nova
