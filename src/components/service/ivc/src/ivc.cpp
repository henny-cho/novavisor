#include "ivc/ivc.hpp"

#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/arch/trap_context.hpp"
#include "smp/smp.hpp"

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

  // Self-ringing is allowed (the pending vIRQ is taken right after ERET). The doorbell rings the
  // target VM's boot vCPU, affinity-routed through the owner core's mailbox when foreign.
  const std::optional<VmId> target = vm_id(call->ctx->x[1]); // guest-controlled: parsed before naming a slot
  if (!target) {
    call->ctx->x[0] = kSmcccNotSupported;
    return;
  }
  trace_emit(NOVA_TRACE_EV_IVC_DOORBELL, static_cast<std::uint32_t>(target->raw()), NOVA_IVC_DOORBELL_VINTID);
  call->ctx->x[0] = smp::post_virq(boot_slot(*target), NOVA_IVC_DOORBELL_VINTID) ? 0 : kSmcccNotSupported;
}

} // namespace nova
