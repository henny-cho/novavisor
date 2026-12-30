#include "watchdog/watchdog.hpp"

#include "core_vcpu/core_vcpu.hpp"
#include "hal/console.hpp"
#include "hal/timer.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/arch/trap_context.hpp"
#include "smp/smp.hpp"
#include "soft_timer/soft_timer.hpp"
#include "vm_power/vm_power.hpp"
#include "watchdog/watchdog_model.hpp"

#include <atomic>
#include <cstdint>

namespace nova {
namespace {

// When each VM's newest heartbeat runs out; 0 while it is not guarded. Any vCPU of the VM stores it.
DomainArray<VmId, std::atomic<std::uint64_t>> g_due;
// The owner core has been called and has not answered yet: a burst of heartbeats posts one call, not a mailbox full.
DomainArray<VmId, std::atomic<bool>> g_called;
// On the boot vCPU's core. Never set later than g_due unless a call is on its way.
DomainArray<VmId, soft_timer::Timer> g_heartbeat;

// Owner core: wait for the newest deadline, or reset the VM that missed it. A heartbeat that arrives while the missed
// one is being taken is the newest again, so it is looked at instead.
void follow(VmId vm) noexcept {
  std::uint64_t due = g_due[vm].load(std::memory_order_acquire);
  while (due != 0U && due <= hyp_timer::now()) {
    if (!g_due[vm].compare_exchange_strong(due, 0, std::memory_order_acq_rel)) {
      continue;
    }
    if (vm_power::reset(vm, lifecycle::Origin::kWatchdog) == vm_power::LifecycleResult::kAccepted) {
      console::line("[watchdog] VM ", console::Dec{vm.raw()}, " missed its heartbeat window — resetting\n");
    }
    return;
  }
  if (due == 0U) {
    soft_timer::cancel(g_heartbeat[vm]);
  } else {
    soft_timer::arm<&follow>(g_heartbeat[vm], due, vm);
  }
}

// Owner core, from the mailbox. Lowered before the deadline is read, so a heartbeat this misses posts its own call.
void answer(VmId vm) noexcept {
  static_cast<void>(g_called[vm].exchange(false, std::memory_order_acq_rel));
  follow(vm);
}

} // namespace

// The next instance opts in for itself.
void watchdog_component::on_vm_reset(VmResetCall* call) noexcept {
  g_due[call->vm].store(0, std::memory_order_release);
  soft_timer::cancel(g_heartbeat[call->vm]);
}

// The deadline each guest's next heartbeat has to come by.
void watchdog_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(&g_due, sizeof g_due);
}

void watchdog_component::hvc_routes(RouteCall<HvcRoutes>* call) noexcept {
  call->declare(NOVA_HVC_FN_HEARTBEAT, &watchdog_component::handle_hvc);
}

void watchdog_component::handle_hvc(const HvcCall& call) noexcept {
  const VmId          vm        = vm_of(call.self);
  const std::uint64_t window_ms = call.ctx->x[1];
  const auto          plan      = watchdog::deadline_after_ms(hyp_timer::now(), hyp_timer::freq(), window_ms);
  if (!plan.accepted) {
    call.ctx->x[0] = kSmcccNotSupported;
    return;
  }
  // A later deadline is found by the timer when it fires; only a first or an earlier one has to be armed for.
  const std::uint64_t before = g_due[vm].exchange(plan.deadline, std::memory_order_acq_rel);
  if ((before == 0U || plan.deadline < before) && !g_called[vm].exchange(true, std::memory_order_acq_rel)) {
    smp::run_on<&answer>(vcpu::owner(boot_slot(vm)), vm);
  }
  call.ctx->x[0] = 0;
}

} // namespace nova
