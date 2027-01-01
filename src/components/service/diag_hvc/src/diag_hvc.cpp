#include "diag_hvc/diag_hvc.hpp"

#include "core_vcpu/core_vcpu.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/abi/trace_ring.h"
#include "nova/arch/trap_context.hpp"

#include <cstdint>
#include <nexus/callback.hpp>

namespace nova {

namespace {
// Exported by no component, so it keeps cib's uninitialized stub, whose call is a stdx panic.
struct UnboundProbeService : public callback::service<> {};

// Takes a frame per call until the guard page refuses one. The compiler wants an end to the recursion, and reading
// the frame after the call keeps it from becoming a loop.
[[gnu::noinline]] auto descend(std::uint64_t depth) noexcept -> std::uint64_t {
  const volatile std::uint64_t frame = depth;
  const std::uint64_t          below = depth == ~std::uint64_t{0} ? 0 : descend(depth + 1);
  return below + frame;
}
} // namespace

// A store into EL2's own .rodata takes a W^X permission fault through the el2h_sync vector,
// so the fatal/panic/dump path runs end to end. Taking the address keeps kRoProbe in .rodata.
void diag_hvc_component::fault_el2(const HvcCall& /*call*/) noexcept {
  static constexpr std::uint64_t kRoProbe = 0x600D;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast) — the fault is the point
  auto* probe = const_cast<volatile std::uint64_t*>(reinterpret_cast<const volatile std::uint64_t*>(&kRoProbe));
  *probe      = 0;
}

void diag_hvc_component::overflow_el2(const HvcCall& /*call*/) noexcept {
  static_cast<void>(descend(0));
}

void diag_hvc_component::call_unbound(const HvcCall& /*call*/) noexcept {
  cib::service<UnboundProbeService>();
}

// x1 = acked vINTID, x2 = armed deadline, x3 = counter at handler entry, both in the guest's
// virtual time; rebased to physical time here, where the calling VM is known.
void diag_hvc_component::record_irq_sample(const HvcCall& call) noexcept {
  const TrapContext*  ctx = call.ctx;
  const std::uint64_t off = vcpu::cntvoff(vm_of(call.self));
  trace_emit(NOVA_TRACE_EV_IRQ_LATENCY, static_cast<std::uint32_t>(ctx->x[1]), ctx->x[2] + off, ctx->x[3] + off);
}

void diag_hvc_component::hvc_routes(RouteCall<HvcRoutes>* call) noexcept {
  call->declare(NOVA_HVC_FN_DIAG_EL2_FAULT, &diag_hvc_component::fault_el2);
  call->declare(NOVA_HVC_FN_DIAG_EL2_OVERFLOW, &diag_hvc_component::overflow_el2);
  call->declare(NOVA_HVC_FN_DIAG_IRQ_SAMPLE, &diag_hvc_component::record_irq_sample);
  call->declare(NOVA_HVC_FN_DIAG_UNBOUND_SERVICE, &diag_hvc_component::call_unbound);
}

} // namespace nova
