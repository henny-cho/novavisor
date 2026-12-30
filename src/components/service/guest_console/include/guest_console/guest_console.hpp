#pragma once

#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>
#include <string_view>

namespace nova {

// What EXIT prints ahead of the decimal code; the host verifier reads it here.
inline constexpr std::string_view kExitLog = "demo_exit code=";

// Guest console hypercalls; PUTS and PUTC write into the caller's console_mux stream:
//   NOVA_HVC_FN_PUTS  x1 = IPA of byte buffer, x2 = length
//   NOVA_HVC_FN_PUTC  x1 = character (low byte)
//   NOVA_HVC_FN_EXIT  x1 = exit code; prints the result and stops the VM (the caller never resumes)
struct guest_console_component {
  static void handle_puts(const HvcCall& call) noexcept;
  static void handle_putc(const HvcCall& call) noexcept;
  static void handle_exit(const HvcCall& call) noexcept;
  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<HvcRouteService>(&guest_console_component::hvc_routes));
};

} // namespace nova
