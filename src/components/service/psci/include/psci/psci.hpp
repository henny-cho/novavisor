#pragma once

// Guest-facing PSCI and the SMCCC Arch service over the HVC conduit. Guests control their own power through
// the standard SMCCC range (0x8400_xxxx) instead of NOVA-private HVCs: SYSTEM_OFF stops the calling VM,
// SYSTEM_RESET warm-reboots it, CPU_ON/OFF power a sibling, all through vm_power. The pure dispatch tables
// live in psci_model.hpp and smccc_model.hpp.

#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>

namespace nova {

struct psci_component {
  // The whole PSCI range, SMC32 and SMC64 forms.
  static void handle_hvc(const HvcCall& call) noexcept;
  // The whole SMCCC Arch range; PSCI_FEATURES answers for it too.
  static void handle_smccc(const HvcCall& call) noexcept;
  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<HvcRouteService>(&psci_component::hvc_routes));
};

} // namespace nova
