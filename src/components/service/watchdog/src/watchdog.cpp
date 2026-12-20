#include "watchdog/watchdog.hpp"

#include "core_vcpu/core_vcpu.hpp"
#include "hal/console.hpp"
#include "hal/timer.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/arch/trap_context.hpp"
#include "nova/sync.hpp"
#include "smp/smp.hpp"
#include "soft_timer/soft_timer.hpp"
#include "vm_power/vm_power.hpp"
#include "watchdog/watchdog_model.hpp"

#include <atomic>
#include <cstdint>

namespace nova {
namespace {

// Accessed only on each VM boot vCPU's owner core. The shared boot
// generation rejects delayed mailbox work from an older instance.
DomainArray<VmId, std::uint64_t>              g_armed_generation;
DomainArray<VmId, std::uint64_t>              g_armed_sequence;
DomainArray<VmId, std::atomic<std::uint64_t>> g_update_sequence;
// Each VM's heartbeat deadline, on its boot vCPU's affinity core.
DomainArray<VmId, soft_timer::Timer> g_heartbeat;

// The newest heartbeat per VM. A burst keeps one owner call queued; the owner applies whatever is newest.
struct Pending {
  std::uint64_t deadline   = 0;
  std::uint64_t generation = 0;
  std::uint64_t sequence   = 0;
  bool          queued     = false;
};
DomainArray<VmId, Pending>        g_pending;
DomainArray<VmId, sync::SpinLock> g_pending_lock; // the VM's vCPUs post from their own cores

// How soon a refused reset is asked for again; the arming stays meanwhile.
inline constexpr std::uint64_t kResetRetryMs = 10;

void on_expiry(VmId vm) noexcept;

// The arming still belongs to the running instance and its newest heartbeat.
[[nodiscard]] auto armed_for_current_instance(VmId vm, std::uint64_t generation, std::uint64_t sequence) noexcept
    -> bool {
  return watchdog::accepts_update(generation, vcpu::generation(vm), sequence,
                                  g_update_sequence[vm].load(std::memory_order_acquire),
                                  vcpu::power_state(boot_slot(vm)) == vcpu::PowerState::kOn);
}

void disarm(VmId vm) noexcept {
  g_armed_generation[vm] = 0;
  g_armed_sequence[vm]   = 0;
}

void apply_local(VmId vm, std::uint64_t deadline, std::uint64_t generation, std::uint64_t sequence) noexcept {
  if (!armed_for_current_instance(vm, generation, sequence)) {
    return;
  }

  g_armed_generation[vm] = generation;
  g_armed_sequence[vm]   = sequence;
  if (deadline == 0) {
    soft_timer::cancel(g_heartbeat[vm]);
  } else {
    soft_timer::arm<&on_expiry>(g_heartbeat[vm], deadline, vm);
  }
}

// Owner core: take the newest heartbeat and let the next one queue another call.
void apply_pending(VmId vm) noexcept {
  Pending newest;
  {
    sync::Guard guard{g_pending_lock[vm]};
    newest               = g_pending[vm];
    g_pending[vm].queued = false;
  }
  apply_local(vm, newest.deadline, newest.generation, newest.sequence);
}

// Record the newest request; queue an owner call only when none is in flight. The sequence is issued
// under the lock, so the stored request is always the one carrying the latest sequence.
[[nodiscard]] auto post_heartbeat(VmId vm, std::uint64_t deadline) noexcept -> bool {
  bool kick = false;
  {
    sync::Guard guard{g_pending_lock[vm]};
    kick          = !g_pending[vm].queued;
    g_pending[vm] = {.deadline   = deadline,
                     .generation = vcpu::generation(vm),
                     .sequence   = sync::next_nonzero(g_update_sequence[vm]),
                     .queued     = true};
  }
  if (kick && smp::run_on<&apply_pending>(vcpu::owner(boot_slot(vm)), vm) == smp::RunResult::kUnreachable) {
    sync::Guard guard{g_pending_lock[vm]};
    g_pending[vm].queued = false; // owner core offline: the next heartbeat tries again
    return false;
  }
  return true;
}

// Expiry runs in the soft_timer IRQ drain — even a guest hung in a
// busy loop is interruptible there (CNTHP is a physical IRQ, HCR.IMO
// routes it to EL2). The reset is VM-wide and affinity-routed: the
// hung VM's vcpu 0 may live on another core.
void on_expiry(VmId vm) noexcept {
  if (!armed_for_current_instance(vm, g_armed_generation[vm], g_armed_sequence[vm])) {
    return;
  }
  console::line("[watchdog] VM ", console::Dec{vm.raw()}, " missed its heartbeat window — resetting\n");
  if (vm_power::reset(vm) == vm_power::LifecycleResult::kRefused) {
    // Transient: keep this arming and ask again shortly instead of leaving a hung VM unwatched.
    soft_timer::arm<&on_expiry>(g_heartbeat[vm], hyp_timer::deadline_after_ms(kResetRetryMs), vm);
    return;
  }
  disarm(vm); // accepted, or a lifecycle in flight replaces this instance, or nothing runs
}

} // namespace

// The boot vCPU's life is the VM instance a heartbeat guards; the deadline ends with it.
void watchdog_component::on_vcpu_reset(VcpuResetCall* call) noexcept {
  if (vcpu_of(call->slot) == 0) {
    soft_timer::cancel(g_heartbeat[vm_of(call->slot)]);
  }
}

// The heartbeat each guest is judged against.
void watchdog_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(&g_update_sequence, sizeof g_update_sequence);
}

void watchdog_component::handle_hvc(HvcCall* call) noexcept {
  if (call->handled) {
    return;
  }
  if (call->func_id != NOVA_HVC_FN_HEARTBEAT) {
    return; // not ours — leave unclaimed for other subscribers
  }
  call->handled = true;

  const VmId          vm        = vm_of(call->self);
  const std::uint64_t window_ms = call->ctx->x[1];
  const auto          plan      = watchdog::deadline_after_ms(hyp_timer::now(), hyp_timer::freq(), window_ms);
  if (!plan.accepted || vcpu::power_state(boot_slot(vm)) != vcpu::PowerState::kOn) {
    call->ctx->x[0] = kSmcccNotSupported;
    return;
  }
  call->ctx->x[0] = post_heartbeat(vm, plan.deadline) ? 0 : kSmcccNotSupported;
}

} // namespace nova
