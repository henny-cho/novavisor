#include "diag_hvc/diag_hvc.hpp"

#include "core_vcpu/core_vcpu.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/abi/trace_ring.h"
#include "nova/arch/trap_context.hpp"

#include <cstdint>

namespace nova {
namespace {

// A store into EL2's own .rodata takes a W^X permission fault through the el2h_sync vector,
// so the fatal/panic/dump path runs end to end. Taking the address keeps kRoProbe in .rodata.
void fault_el2() noexcept {
  static constexpr std::uint64_t kRoProbe = 0x600D;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast) — the fault is the point
  auto* probe = const_cast<volatile std::uint64_t*>(reinterpret_cast<const volatile std::uint64_t*>(&kRoProbe));
  *probe      = 0;
}

// x1 = acked vINTID, x2 = armed deadline, x3 = counter at handler entry, both in the guest's
// virtual time; rebased to physical time here, where the calling VM is known.
void record_irq_sample(const HvcCall& call) noexcept {
  const TrapContext*  ctx = call.ctx;
  const std::uint64_t off = vcpu::cntvoff(vm_of(call.self));
  trace_emit(NOVA_TRACE_EV_IRQ_LATENCY, static_cast<std::uint32_t>(ctx->x[1]), ctx->x[2] + off, ctx->x[3] + off);
}

} // namespace

void diag_hvc_component::handle_hvc(HvcCall* call) noexcept {
  if (call->handled) {
    return;
  }
  switch (call->func_id) {
  case NOVA_HVC_FN_DIAG_EL2_FAULT:
    call->handled = true;
    fault_el2();
    return;
  case NOVA_HVC_FN_DIAG_IRQ_SAMPLE:
    call->handled = true;
    record_irq_sample(*call);
    return;
  default:
    return;
  }
}

} // namespace nova
