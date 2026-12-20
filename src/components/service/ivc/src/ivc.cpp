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

  // Self-ringing is allowed (the pending vIRQ is taken right after ERET). The doorbell pends on the target
  // VM's boot vCPU from this core; its owner refills and wakes it.
  const std::optional<VmId> target = vm_id(call->ctx->x[1]); // guest-controlled: parsed before naming a slot
  if (!target) {
    call->ctx->x[0] = kSmcccNotSupported;
    return;
  }
  trace_emit(NOVA_TRACE_EV_IVC_DOORBELL, static_cast<std::uint32_t>(target->raw()), NOVA_IVC_DOORBELL_VINTID);
  call->ctx->x[0] = vcpu::post_virq(boot_slot(*target), NOVA_IVC_DOORBELL_VINTID) == vgic::PostResult::kPosted
                        ? 0
                        : kSmcccNotSupported; // an off target VM is the caller's error
}

} // namespace nova
