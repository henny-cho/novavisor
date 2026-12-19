#include "guest_console/guest_console.hpp"

#include "console_mux/console_mux.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "hal/console.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/hvc_abi.h"
#include "nova/arch/trap_context.hpp"
#include "smp/smp.hpp"

#include <cstddef>
#include <string_view>

namespace nova {
namespace {

// Cap on bytes one PUTS copies out of guest memory.
constexpr std::size_t kMaxPutsLen = 1024;

// x1 = guest IPA of the buffer, x2 = length. A buffer outside the caller's IPA window is
// refused, so x1 cannot point the UART at EL2 memory.
void handle_puts(TrapContext* ctx) noexcept {
  const auto        ipa     = ctx->x[1];
  const auto        req_len = ctx->x[2];
  const std::size_t len     = (req_len > kMaxPutsLen) ? kMaxPutsLen : static_cast<std::size_t>(req_len);

  const GuestDescriptor& guest = guest_table()[vm_of(vcpu::current_slot()).raw()];
  if (!guest.contains(ipa, len)) {
    console::write("[guest_console] PUTS rejected: buffer outside guest window\n");
    return;
  }

  const auto* data = reinterpret_cast<const char*>(guest.to_pa(ipa));
  console_mux::guest_write(vcpu::current_slot(), std::string_view{data, len});
}

void handle_putc(TrapContext* ctx) noexcept {
  console_mux::guest_putc(vcpu::current_slot(), static_cast<char>(ctx->x[1] & 0xFFU));
}

// x1 = exit code. Flushes the guest's partial line, prints the untagged exit line the harness
// greps as one atomic line, then stops the whole VM.
void handle_exit(TrapContext* ctx) noexcept {
  console_mux::flush(vcpu::current_slot());
  console::line(NOVA_HVC_EXIT_LOG, console::Dec{ctx->x[1]}, "\n");
  // Refused only while a lifecycle already in flight owns this VM's end.
  static_cast<void>(smp::stop_vm(vm_of(vcpu::current_slot()), ctx));
}

} // namespace

void guest_console_component::handle_hvc(HvcCall* call) noexcept {
  if (call->handled) {
    return;
  }
  switch (call->func_id) {
  case NOVA_HVC_FN_PUTS:
    call->handled = true;
    handle_puts(call->ctx);
    return;
  case NOVA_HVC_FN_PUTC:
    call->handled = true;
    handle_putc(call->ctx);
    return;
  case NOVA_HVC_FN_EXIT:
    call->handled = true;
    handle_exit(call->ctx);
    return;
  default:
    return;
  }
}

} // namespace nova
