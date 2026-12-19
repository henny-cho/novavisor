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
#include "watchdog/watchdog_model.hpp"

#include <atomic>
#include <cstdint>
#include <optional>

namespace nova {
namespace {

// Accessed only on each VM boot vCPU's owner core. The shared boot
// generation rejects delayed mailbox work from an older instance.
DomainArray<VmId, std::uint64_t>              g_armed_generation;
DomainArray<VmId, std::uint64_t>              g_armed_sequence;
DomainArray<VmId, std::atomic<std::uint64_t>> g_update_sequence;

void on_expiry(TrapContext* ctx, std::uint64_t arg) noexcept;

void apply_local(VmId vm, std::uint64_t deadline, std::uint64_t generation, std::uint64_t sequence) noexcept {
  if (!watchdog::accepts_update(generation, vcpu::vm_generation(vm), sequence,
                                g_update_sequence[vm].load(std::memory_order_acquire),
                                vcpu::power_state(boot_slot(vm)) == vcpu::PowerState::kOn)) {
    return;
  }

  g_armed_generation[vm] = generation;
  g_armed_sequence[vm]   = sequence;
  if (deadline == 0) {
    soft_timer::cancel(soft_timer::kSlotWatchdog + vm.raw());
  } else {
    soft_timer::arm(soft_timer::kSlotWatchdog + vm.raw(), deadline, &on_expiry, vm.raw());
  }
}

// Expiry runs in the soft_timer IRQ drain — even a guest hung in a
// busy loop is interruptible there (CNTHP is a physical IRQ, HCR.IMO
// routes it to EL2). The reset is VM-wide and affinity-routed: the
// hung VM's vcpu 0 may live on another core.
void on_expiry(TrapContext* ctx, std::uint64_t arg) noexcept {
  const std::optional<VmId> vm = vm_id(arg); // our own timer argument, still parsed before it names a VM
  if (!vm || !watchdog::accepts_update(g_armed_generation[*vm], vcpu::vm_generation(*vm), g_armed_sequence[*vm],
                                       g_update_sequence[*vm].load(std::memory_order_acquire),
                                       vcpu::power_state(boot_slot(*vm)) == vcpu::PowerState::kOn)) {
    return;
  }
  g_armed_generation[*vm] = 0;
  g_armed_sequence[*vm]   = 0;
  console::line("[watchdog] VM ", console::Dec{vm->raw()}, " missed its heartbeat window — resetting\n");
  static_cast<void>(smp::reset_vm(*vm, ctx)); // refused only when a lifecycle already owns the VM
}

} // namespace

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

  const VmId          vm         = vm_of(vcpu::current_slot());
  const std::uint64_t window_ms  = call->ctx->x[1];
  const auto          plan       = watchdog::deadline_after_ms(hyp_timer::now(), hyp_timer::freq(), window_ms);
  const std::uint64_t generation = vcpu::vm_generation(vm);
  if (!plan.accepted || vcpu::power_state(boot_slot(vm)) != vcpu::PowerState::kOn) {
    call->ctx->x[0] = kSmcccNotSupported;
    return;
  }
  const std::uint64_t sequence = sync::next_nonzero(g_update_sequence[vm]);
  if (!smp::invoke_vm_owner(vm, &apply_local, plan.deadline, generation, sequence)) {
    call->ctx->x[0] = kSmcccNotSupported;
    return;
  }
  call->ctx->x[0] = 0;
}

} // namespace nova
