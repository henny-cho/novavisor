#pragma once

#include "trap_handler/hvc.hpp"

#include <cib/top.hpp>

namespace nova {

// Guest console hypercalls: PUTS and PUTC into the guest's console_mux stream, EXIT stops the VM.
struct guest_console_component {
  static void handle_puts(const HvcCall& call) noexcept; // x1 = buffer IPA, x2 = length
  static void handle_putc(const HvcCall& call) noexcept; // x1 = byte
  static void handle_exit(const HvcCall& call) noexcept; // x1 = exit code; the caller never resumes
  static void hvc_routes(RouteCall<HvcRoutes>* call) noexcept;

  constexpr static auto config = cib::config(cib::extend<HvcRouteService>(&guest_console_component::hvc_routes));
};

} // namespace nova
