#pragma once

// Inter-VM doorbell. core_mmu maps one shared page RW into every VM on the config's ivc_page, and this
// component turns NOVA_HVC_FN_IVC_DOORBELL into a doorbell vIRQ (SGI 0) on the target's boot vCPU. The message
// protocol inside the page is the guests' own.

#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>

namespace nova {

struct ivc_component {
  // NOVA_HVC_FN_IVC_DOORBELL: x1 = target guest_table index; returns 0 in x0, or SMCCC NOT_SUPPORTED when the
  // target is invalid, off, or not a peer.
  static void handle_hvc(const HvcCall& call) noexcept;

  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<HvcRouteService>(&ivc_component::hvc_routes));
};

} // namespace nova
