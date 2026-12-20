#include "ivc/ivc.hpp"

#include "core_vcpu/core_vcpu.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/arch/trap_context.hpp"

#include <cstddef>
#include <optional>

namespace nova {

void ivc_component::handle_hvc(HvcCall* call) noexcept {
  if (call->handled) {
    return;
  }
  if (call->func_id != NOVA_HVC_FN_IVC_DOORBELL) {
    return; // not ours — leave unclaimed for other subscribers
  }
  call->handled = true;

  // Only a declared peer, or the caller itself; the doorbell pends on the target's boot vCPU from here.
  const VmId                caller = vm_of(call->self);
  const std::optional<VmId> target = vm_id(call->ctx->x[1]); // guest-controlled
  if (!target || (*target != caller && !guest_table()[caller.raw()].may_ring(*target))) {
    call->ctx->x[0] = kSmcccNotSupported;
    return;
  }
  trace_emit(NOVA_TRACE_EV_IVC_DOORBELL, static_cast<std::uint32_t>(target->raw()), NOVA_IVC_DOORBELL_VINTID);
  call->ctx->x[0] = vcpu::post_virq(boot_slot(*target), NOVA_IVC_DOORBELL_VINTID) == vgic::PostResult::kPosted
                        ? 0
                        : kSmcccNotSupported; // an off target VM is the caller's error
}

} // namespace nova
