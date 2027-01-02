// The cross-core mailbox and the remote half of the vIRQ reevaluate fan-out.

#include "core_vcpu/core_vcpu.hpp"
#include "hal/cpu.hpp"
#include "hal/gic.hpp"
#include "hal/panic.hpp"
#include "hal/per_cpu.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/sync.hpp"
#include "smp/share_model.hpp"
#include "smp/smp.hpp"
#include "smp_internal.hpp"
#include "soft_timer/soft_timer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace nova::smp {

PerCpu<Mailbox, CpuAccess::kShared> g_mail;

PerCpu<std::atomic<std::uint32_t>, CpuAccess::kShared> g_reevaluate;

PerCpu<std::atomic<bool>, CpuAccess::kShared> g_online;

auto online(cpu::CpuId core) noexcept -> bool {
  return g_online[core].load(std::memory_order_acquire);
}

void submit(cpu::CpuId core, const Request& request) noexcept {
  if (!online(core)) {
    panic::fail("[smp] cross-call to offline core ", core);
  }
  Mailbox& box    = g_mail[core];
  bool     queued = false;
  {
    sync::Guard guard{box.lock};
    queued = box.req.push(request);
  }
  if (!queued) {
    panic::fail("[smp] core ", core, " stopped draining its mailbox");
  }
  // Only a crossing is recorded: the edge this lights is drawn between two cores.
  trace_emit(NOVA_TRACE_EV_CROSS_CALL, static_cast<std::uint32_t>(cpu::id().raw()), core.raw());
  gic::send_sgi(core, kCrossCallSgi);
}

namespace {

PerCpu<Share>             g_share;
PerCpu<soft_timer::Timer> g_next_window;

// One request at a time, run outside the lock: under it, a sender targeting this core from another IRQ path would
// deadlock. Only what was queued when the pass began, since a later one sent an SGI of its own.
void run_queued() noexcept {
  Mailbox&    box    = g_mail.local();
  std::size_t queued = 0;
  {
    sync::Guard guard{box.lock};
    queued = box.req.size();
  }
  for (; queued != 0; --queued) {
    std::optional<Request> request;
    {
      sync::Guard guard{box.lock};
      request = box.req.take_front();
    }
    if (!request) {
      std::unreachable(); // this core alone takes, so what it counted is there
    }
    (*request)();
  }
}

// A writer that finds the word empty sends an SGI, so one marking after this exchange gets a pass of its own.
void reevaluate_marked() noexcept {
  const std::uint32_t marked = g_reevaluate.local().exchange(0, std::memory_order_acq_rel);
  for (std::size_t bit = 0; const auto slot = VcpuSlot::from(bit); ++bit) {
    if (((marked >> bit) & 1U) != 0U) {
      vcpu::reevaluate_virq(*slot);
    }
  }
}

// A masked SGI stays pending at the redistributor, so unmasking it runs whatever was asked meanwhile.
void open_window() noexcept {
  gic::enable_ppi(kCrossCallSgi);
}

void charge_pass(std::uint64_t begin, bool wanted) noexcept {
  const std::optional<std::uint64_t> next = g_share.local().charge(
      begin, hyp_timer::now(), hyp_timer::us_to_ticks(kWindowUs), hyp_timer::us_to_ticks(kShareUs), wanted);
  if (next) {
    hold_back();
    soft_timer::arm<&open_window>(g_next_window.local(), *next);
  }
}

} // namespace

} // namespace nova::smp

namespace nova {

// Which cores are up and what work is queued for them.
void smp_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(smp::g_online);
  call->declare(smp::g_mail);
}

void smp_component::handle_virq_reevaluate(VirqReevaluateCall* call) noexcept {
  if (!sched::started(vcpu::state_of(call->slot))) {
    return; // its first switch-in refills
  }
  const cpu::CpuId owner = vcpu::owner(call->slot);
  if (owner == cpu::id() || !smp::online(owner)) {
    return; // core_vcpu refills targets on this core; an offline owner refills at its first switch-in
  }
  if (smp::g_reevaluate[owner].fetch_or(std::uint32_t{1} << call->slot.raw(), std::memory_order_acq_rel) == 0U) {
    gic::send_sgi(owner, smp::kCrossCallSgi);
  }
}

void smp_component::irq_routes(RouteCall<IrqRoutes>* call) noexcept {
  call->declare(smp::kCrossCallSgi, &smp_component::handle_irq);
}

void smp_component::handle_irq(const IrqCall& /*call*/) noexcept {
  const std::uint64_t begin  = hyp_timer::now();
  const bool          wanted = vcpu::core_in_demand(); // before this pass wakes anyone
  smp::run_queued();
  smp::reevaluate_marked();
  smp::charge_pass(begin, wanted);
}

} // namespace nova
