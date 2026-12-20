// The VM lifecycle coordinator. Cold start, warm reset, stop and vCPU power transitions run on the VM boot
// vCPU's owner core and are serialized by that VM's claim word. Reset and stop share one quiesce protocol:
// every live vCPU is retired and DMA is drained and detached before memory is restored.

#include "contracts/dma_quiesce.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/abi/psci.h"
#include "nova/arch/trap_context.hpp"
#include "smp/claim_model.hpp"
#include "smp/quiesce_model.hpp"
#include "smp/smp.hpp"
#include "smp_internal.hpp"
#include "soft_timer/soft_timer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nova::smp {

DomainArray<VmId, lifecycle::QuiesceTracker<kMaxVcpusPerVm>> g_lifecycle;
DomainArray<VmId, std::atomic<std::uint64_t>>                g_claim;
DomainArray<VmId, bool>                                      g_dma_pending;
DomainArray<VmId, bool>                                      g_dma_failed;

namespace {

// Each VM's quiesce timeout and DMA drain poll, on its boot vCPU's affinity core.
DomainArray<VmId, soft_timer::Timer> g_quiesce_timer;
DomainArray<VmId, soft_timer::Timer> g_dma_poll_timer;

// When each VM's current lifecycle began, read from the clock the ring
// stamps with so the terminal record below is a span the host can read.
DomainArray<VmId, std::uint64_t> g_lifecycle_since;

// The ring's outcome vocabulary, mirrored so an emit site reads as a
// word. The names are the header's, minus its prefix.
enum class LifecycleOutcome : std::uint8_t {
  kStopped     = NOVA_TRACE_LC_STOPPED,
  kRestarted   = NOVA_TRACE_LC_RESTARTED,
  kLeftStopped = NOVA_TRACE_LC_LEFT_STOPPED,
  kDmaFailed   = NOVA_TRACE_LC_DMA_FAILED,
  kIsolated    = NOVA_TRACE_LC_ISOLATED,
};

// One record per lifecycle, spanning from its start to now. Records
// only: each terminal keeps its own teardown, which differs by exit.
void record_lifecycle_end(VmId vm, LifecycleOutcome outcome) noexcept {
  trace_emit(NOVA_TRACE_EV_VM_LIFECYCLE, static_cast<std::uint32_t>(vm.raw()), g_lifecycle_since[vm],
             static_cast<std::uint64_t>(outcome) | (vcpu::vm_generation(vm) << NOVA_TRACE_PAIR_SHIFT));
}

void on_lifecycle_timeout(VmId vm) noexcept;
void on_dma_drain(VmId vm) noexcept;

// The DMA half of VM power, published to whichever device stack subscribes; unclaimed means no DMA.
[[nodiscard]] auto dma_quiesce(DmaQuiesceOp op, VmId vm, std::uint64_t generation = 0) noexcept -> DmaQuiesceResult {
  DmaQuiesceCall call{.op = op, .vm = vm, .generation = generation};
  cib::service<DmaQuiesceService>(&call);
  return dma_quiesce_outcome(call.handled, call.result);
}

[[nodiscard]] auto dma_begin_quiesce(VmId vm) noexcept -> DmaQuiesceResult {
  return dma_quiesce(DmaQuiesceOp::kBegin, vm);
}

[[nodiscard]] auto dma_poll_quiesce(VmId vm) noexcept -> DmaQuiesceResult {
  return dma_quiesce(DmaQuiesceOp::kPoll, vm);
}

[[nodiscard]] auto dma_resume_vm(VmId vm, std::uint64_t generation) noexcept -> bool {
  return dma_quiesce(DmaQuiesceOp::kResume, vm, generation) == DmaQuiesceResult::kComplete;
}

[[nodiscard]] auto dma_can_start(VmId vm) noexcept -> bool {
  return dma_quiesce(DmaQuiesceOp::kCanStart, vm) == DmaQuiesceResult::kComplete;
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

// Back to idle: a stop marked on the word goes with it, the epoch stays so late messages stay stale.
void release_lifecycle(VmId vm) noexcept {
  static_cast<void>(transition(vm, lifecycle::settle)); // the word replaced decides nothing here
  vcpu::end_lifecycle_transition();
}

// Latched for good: memory a vCPU or a device may still reach is never restored, and starts stay denied.
void isolate_lifecycle(VmId vm, LifecycleOutcome outcome) noexcept {
  static_cast<void>(transition(vm, lifecycle::isolate)); // only the active lifecycle isolates itself
  vcpu::end_lifecycle_transition();
  record_lifecycle_end(vm, outcome);
}

void finish_lifecycle(VmId vm) noexcept {
  if (lifecycle::phase_of(claim_word(vm)) != lifecycle::Phase::kActive || !g_lifecycle[vm].ready() ||
      g_dma_pending[vm]) {
    return;
  }

  soft_timer::cancel(g_quiesce_timer[vm]);
  soft_timer::cancel(g_dma_poll_timer[vm]);

  if (g_dma_failed[vm]) {
    console::line("[smp] VM ", console::Dec{vm.raw()}, " stopped after DMA isolation failure\n");
    isolate_lifecycle(vm, LifecycleOutcome::kDmaFailed);
    return;
  }

  // A guest marks its stop while still published on (stop_current), so it was either in the live set and
  // has acked since, or marked before begin's scan: either way the bit is final once every ACK is in.
  if (lifecycle::stop_of(claim_word(vm))) {
    release_lifecycle(vm);
    console::line("[smp] VM ", console::Dec{vm.raw()}, " stopped\n");
    record_lifecycle_end(vm, LifecycleOutcome::kStopped);
    return;
  }

  console::line("[smp] VM ", console::Dec{vm.raw()}, " quiesced — restoring\n");
  const std::uint64_t generation = vcpu::prepare_reset_quiesced_vm(vm);
  bool                restarted  = false;
  if (generation != 0U && smp::dma_resume_vm(vm, generation)) {
    restarted = vcpu::publish_reset_vm(vm, generation);
    if (!restarted) {
      static_cast<void>(smp::dma_begin_quiesce(vm)); // the device stays detached either way
    }
  }
  release_lifecycle(vm); // held through the restore: no start can reserve the VM while memory moves
  if (!restarted) {
    console::line("[smp] VM ", console::Dec{vm.raw()}, " reset left stopped\n");
  }
  record_lifecycle_end(vm, restarted ? LifecycleOutcome::kRestarted : LifecycleOutcome::kLeftStopped);
}

void arm_lifecycle_timeout(VmId vm) noexcept {
  soft_timer::arm<&on_lifecycle_timeout>(g_quiesce_timer[vm], hyp_timer::deadline_after_ms(kQuiesceTimeoutMs), vm);
}

void arm_dma_poll(VmId vm) noexcept {
  soft_timer::arm<&on_dma_drain>(g_dma_poll_timer[vm], hyp_timer::deadline_after_ms(kDmaPollMs), vm);
}

// An isolated lifecycle keeps draining its devices; only an active one can finish.
void on_dma_drain(VmId vm) noexcept {
  if (!g_dma_pending[vm] || lifecycle::phase_of(claim_word(vm)) == lifecycle::Phase::kIdle) {
    return;
  }

  switch (smp::dma_poll_quiesce(vm)) {
  case DmaQuiesceResult::kPending:
    arm_dma_poll(vm);
    return;
  case DmaQuiesceResult::kComplete:
    g_dma_pending[vm] = false;
    break;
  case DmaQuiesceResult::kFailed:
    g_dma_pending[vm] = false;
    g_dma_failed[vm]  = true;
    break;
  }
  finish_lifecycle(vm);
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
    console::line("[smp] VM ", console::Dec{vm.raw()}, " quiesce retry ", console::Dec{tracker.retries()},
                  " pending mask 0x", console::Hex{tracker.pending_mask()}, "\n");

    const std::uint32_t pending = tracker.pending_mask();
    for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
      if ((pending & (std::uint32_t{1} << v)) == 0U) {
        continue;
      }
      const cpu::CpuId owner = vcpu::owner(*slot);
      if (owner == cpu::id()) {
        vcpu::retire_vcpu(*slot); // a resident target leaves at this drain's exit
        acknowledge_quiesce(*slot, epoch);
      } else {
        static_cast<void>(enqueue(owner, {.op = Op::kQuiesceVcpu, .slot = *slot, .a = epoch})); // next retry resends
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
    console::line("[smp] VM ", console::Dec{vm.raw()}, " lifecycle timed out — isolated, pending mask 0x",
                  console::Hex{tracker.pending_mask()}, "\n");
    const std::uint32_t pending = tracker.pending_mask();
    for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
      if ((pending & (std::uint32_t{1} << v)) != 0U) {
        vcpu::cancel_start(*slot);
      }
    }
    isolate_lifecycle(vm, LifecycleOutcome::kIsolated);
    return;
  }
}

// Fault recovery that did not start says why; the fault itself was already reported.
void report_fault_recovery(VmId vm, LifecycleResult result) noexcept {
  switch (result) {
  case LifecycleResult::kAccepted:
  case LifecycleResult::kOff:
    return;
  case LifecycleResult::kBusy:
    console::line("[smp] VM ", console::Dec{vm.raw()}, " fault recovery covered by the lifecycle in flight\n");
    return;
  case LifecycleResult::kRefused:
    console::line("[smp] VM ", console::Dec{vm.raw()}, " fault recovery refused — vCPU stays off\n");
    return;
  }
}

// Any core: the generation and power checks are atomic reads, and reset_vm routes to the boot owner.
void recover_dma_fault(VmId vm, std::uint64_t stream_id, std::uint64_t generation) noexcept {
  if (vcpu::vm_generation(vm) != generation || !vcpu::vm_on(vm)) {
    return;
  }
  console::line("[smp] DMA fault in VM ", console::Dec{vm.raw()}, " sid ", console::Dec{stream_id}, " generation ",
                console::Dec{generation}, " — resetting\n");
  report_fault_recovery(vm, reset_vm(vm));
}

// Start the lifecycle this caller just claimed, here or on the coordinator; a refusal releases the claim.
[[nodiscard]] auto begin_claimed(VmId vm) noexcept -> LifecycleResult {
  vcpu::begin_lifecycle_transition();
  const cpu::CpuId owner = vcpu::owner(boot_slot(vm));
  if (owner == cpu::id()) {
    return begin_lifecycle_local(vm); // the claim word carries the mode
  }
  if (!enqueue(owner, {.op = Op::kBeginLifecycle, .slot = boot_slot(vm)})) {
    release_lifecycle(vm); // the idle word drops a stop marked on it too
    console::line("[smp] VM ", console::Dec{vm.raw()}, " lifecycle refused: coordinator mailbox unavailable\n");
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

} // namespace

auto lifecycle_blocks_start(VmId vm) noexcept -> bool {
  return lifecycle::phase_of(claim_word(vm)) != lifecycle::Phase::kIdle;
}

auto carries_epoch(VmId vm, std::uint64_t epoch) noexcept -> bool {
  return lifecycle::carries(claim_word(vm), epoch);
}

auto start_vm_local(VmId vm) noexcept -> bool {
  const std::uint64_t generation = vcpu::prepare_start_vm(vm);
  if (generation == 0U) {
    return false;
  }
  if (!smp::dma_resume_vm(vm, generation)) {
    vcpu::cancel_start(boot_slot(vm));
    return false;
  }
  if (vcpu::publish_start_vm(vm, generation)) {
    return true;
  }
  static_cast<void>(smp::dma_begin_quiesce(vm)); // the device stays detached either way
  return false;
}

void acknowledge_quiesce(VcpuSlot slot, std::uint64_t epoch) noexcept {
  const VmId vm = vm_of(slot);
  if (!lifecycle::active_in(claim_word(vm), epoch)) {
    return; // late: its lifecycle settled or was isolated
  }
  if (g_lifecycle[vm].acknowledge(vcpu_of(slot)) == lifecycle::AckResult::kReady) {
    finish_lifecycle(vm);
  }
}

// Runs only on the VM boot vCPU's owner. A local vCPU retired here leaves its core at the next guest exit.
auto begin_lifecycle_local(VmId vm) noexcept -> LifecycleResult {
  if (lifecycle::phase_of(claim_word(vm)) != lifecycle::Phase::kReserved) {
    return LifecycleResult::kRefused; // not a claim awaiting its begin: nothing of ours to start
  }

  std::uint32_t live_mask = 0;
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    if (vcpu::vcpu_on(*slot)) {
      live_mask |= std::uint32_t{1} << v;
    }
  }

  // Validate every foreign owner before anything is visible. Once one
  // quiesce command is sent, cancellation may stop only part of a VM.
  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    const cpu::CpuId owner = vcpu::owner(*slot);
    if ((live_mask & (std::uint32_t{1} << v)) != 0U && owner != cpu::id() &&
        !g_online[owner].load(std::memory_order_acquire)) {
      release_lifecycle(vm);
      console::line("[smp] VM ", console::Dec{vm.raw()}, " lifecycle refused: target core offline\n");
      return LifecycleResult::kRefused;
    }
  }

  auto& tracker = g_lifecycle[vm];
  tracker.begin(live_mask);
  // Reserved -> active keeps the epoch the claim minted and any stop marked meanwhile.
  const std::uint64_t reserved = transition(vm, lifecycle::activate);
  const std::uint64_t epoch    = lifecycle::epoch_of(reserved); // quiesce messages carry it
  g_dma_pending[vm]            = false;
  g_dma_failed[vm]             = false;
  g_lifecycle_since[vm]        = hyp_timer::now_relaxed();
  console::line("[smp] VM ", console::Dec{vm.raw()}, lifecycle::stop_of(reserved) ? " stop epoch " : " reset epoch ",
                console::Dec{epoch}, " pending mask 0x", console::Hex{live_mask}, "\n");

  switch (smp::dma_begin_quiesce(vm)) {
  case DmaQuiesceResult::kComplete:
    break;
  case DmaQuiesceResult::kPending:
    g_dma_pending[vm] = true;
    arm_dma_poll(vm);
    break;
  case DmaQuiesceResult::kFailed:
    g_dma_failed[vm] = true;
    break;
  }

  arm_lifecycle_timeout(vm);

  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    if ((live_mask & (std::uint32_t{1} << v)) == 0U) {
      continue;
    }
    const cpu::CpuId owner = vcpu::owner(*slot);
    if (owner != cpu::id() && !enqueue(owner, {.op = Op::kQuiesceVcpu, .slot = *slot, .a = epoch})) {
      // Keep the epoch active: the timeout path retries this exact pending bit. Cancelling after another
      // core already quiesced would leave the VM only partially alive.
      console::line("[smp] VM ", console::Dec{vm.raw()}, " quiesce send deferred: mailbox full\n");
    }
  }

  for (std::size_t v = 0; const auto slot = vcpu_slot(vm, v); ++v) {
    if ((live_mask & (std::uint32_t{1} << v)) == 0U) {
      continue;
    }
    if (vcpu::owner(*slot) == cpu::id()) {
      vcpu::retire_vcpu(*slot);
      acknowledge_quiesce(*slot, epoch);
    }
  }

  finish_lifecycle(vm); // an empty or all-local live set is ready now
  return LifecycleResult::kAccepted;
}

auto start_vm(VmId vm) noexcept -> bool {
  if (lifecycle_blocks_start(vm) || vcpu::vm_on(vm) || !smp::dma_can_start(vm)) {
    return false;
  }
  const VcpuSlot boot = boot_slot(vm);
  if (!vcpu::reserve_start(boot)) {
    return false;
  }
  if (lifecycle_blocks_start(vm)) {
    vcpu::cancel_start(boot);
    return false;
  }
  if (vcpu::owner(boot) == cpu::id()) {
    return start_vm_local(vm);
  }
  if (!enqueue(vcpu::owner(boot), {.op = Op::kStartVm, .slot = boot})) {
    vcpu::cancel_start(boot);
    return false;
  }
  return true;
}

auto cpu_on(VcpuSlot slot, std::uint64_t entry, std::uint64_t context_id) noexcept -> std::int32_t {
  const VmId vm = vm_of(slot);
  if (lifecycle_blocks_start(vm)) {
    return PSCI_DENIED;
  }
  if (!vcpu::reserve_start(slot)) {
    switch (vcpu::power_state(slot)) {
    case vcpu::PowerState::kOn:
      return PSCI_ALREADY_ON;
    case vcpu::PowerState::kOnPending:
      return PSCI_ON_PENDING;
    case vcpu::PowerState::kOff:
      return PSCI_INTERNAL_FAILURE;
    }
  }
  if (lifecycle_blocks_start(vm)) {
    vcpu::cancel_start(slot);
    return PSCI_DENIED;
  }
  if (vcpu::owner(slot) == cpu::id()) {
    return vcpu::start_vcpu(slot, entry, context_id) ? PSCI_SUCCESS : PSCI_INVALID_PARAMETERS;
  }
  // A queued start is "accepted": the caller observes the boot through
  // its own synchronization, per SMP firmware convention.
  if (!enqueue(vcpu::owner(slot), {.op = Op::kCpuOn, .slot = slot, .a = entry, .b = context_id})) {
    vcpu::cancel_start(slot);
    return PSCI_INTERNAL_FAILURE;
  }
  return PSCI_SUCCESS;
}

auto reset_vm(VmId vm) noexcept -> LifecycleResult {
  return vcpu::vm_on(vm) ? leave(vm, request_lifecycle(vm, LifecycleMode::kReset)) : LifecycleResult::kOff;
}

auto stop_vm(VmId vm) noexcept -> LifecycleResult {
  return vcpu::vm_on(vm) ? leave(vm, request_lifecycle(vm, LifecycleMode::kStop)) : LifecycleResult::kOff;
}

// Retire first, then decide: among concurrent sibling CPU_OFFs whoever observes the VM fully off funnels
// into a stop, whose claim makes a duplicate caller kBusy. The bracket keeps an idle core from halting in
// between, when this was the machine's last live vCPU.
void cpu_off(VcpuSlot slot) noexcept {
  const VmId vm = vm_of(slot);
  vcpu::begin_lifecycle_transition();
  vcpu::retire_vcpu(slot);
  if (!vcpu::vm_on(vm)) {
    static_cast<void>(request_lifecycle(vm, LifecycleMode::kStop)); // this vCPU is off: all CPU_OFF promises
  }
  vcpu::end_lifecycle_transition();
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

} // namespace nova::smp

namespace nova {

namespace {

// The three power operations, offered to the host. Each is the function
// its guest-facing twin already calls, so nothing new happens in EL2 —
// only a second caller reaches it. Out of range is told apart from
// refused: the row advertises the VM band, and an advertised band the
// handler answered STATE for would be a band it did not really enforce.
auto command_stop(command::Record c) noexcept -> std::uint64_t {
  const std::optional<VmId> vm = vm_id(c.a);
  if (!vm) {
    return NOVA_CMD_RESULT_RANGE;
  }
  return smp::stop_vm(*vm) == smp::LifecycleResult::kAccepted ? NOVA_CMD_RESULT_OK : NOVA_CMD_RESULT_STATE;
}

auto command_reset(command::Record c) noexcept -> std::uint64_t {
  const std::optional<VmId> vm = vm_id(c.a);
  if (!vm) {
    return NOVA_CMD_RESULT_RANGE;
  }
  return smp::reset_vm(*vm) == smp::LifecycleResult::kAccepted ? NOVA_CMD_RESULT_OK : NOVA_CMD_RESULT_STATE;
}

auto command_start(command::Record c) noexcept -> std::uint64_t {
  const std::optional<VmId> vm = vm_id(c.a);
  if (!vm) {
    return NOVA_CMD_RESULT_RANGE;
  }
  return smp::start_vm(*vm) ? NOVA_CMD_RESULT_OK : NOVA_CMD_RESULT_STATE;
}

} // namespace

// The band is the same expression the handlers check against, one line
// apart, so what the page offers and what a command is refused for
// cannot drift.
void smp_component::commands(CommandCall* call) noexcept {
  const auto         last = static_cast<std::uint32_t>(guest_table().size() - 1);
  const command::Arg vm{.kind = NOVA_CMD_ARG_VM, .lo = 0, .hi = last};
  call->declare({.op = NOVA_CMD_OP_STOP, .words = 1, .a = vm, .run = &command_stop});
  call->declare({.op = NOVA_CMD_OP_RESET, .words = 1, .a = vm, .run = &command_reset});
  call->declare({.op = NOVA_CMD_OP_START, .words = 1, .a = vm, .run = &command_start});
}

void smp_component::handle_hvc(HvcCall* call) noexcept {
  if (call->func_id != NOVA_HVC_FN_VM_START) {
    return; // not ours — leave unclaimed for other subscribers
  }
  call->handled = true;
  // Ungranted, invalid and running all read -1: a caller without authority learns nothing about the VM.
  const std::optional<VmId> target = vm_id(call->ctx->x[1]); // guest-controlled
  const bool started = target && guest_table()[vm_of(call->self).raw()].may_start(*target) && smp::start_vm(*target);
  call->ctx->x[0]    = started ? 0 : kSmcccNotSupported;
}

// The faulting vCPU was this core's resident and is already off, so no switch is owed here. No vm_on
// gate: it may have been the VM's last vCPU, and a reset of an all-off VM is still the recovery.
void smp_component::handle_vm_fault(VmFaultCall* call) noexcept {
  smp::report_fault_recovery(call->vm, smp::request_lifecycle(call->vm, smp::LifecycleMode::kReset));
}

void smp_component::handle_dma_fault(DmaFaultCall* call) noexcept {
  call->handled                  = true;
  const dma::FaultNotice& notice = call->notice;
  if (!smp::g_online[cpu::kBootCpu].load(std::memory_order_acquire)) {
    return;
  }

  smp::recover_dma_fault(notice.owner_vm, notice.stream_id, notice.generation); // reset_vm reaches the owner
}

} // namespace nova
