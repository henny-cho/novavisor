// Console and guest-table glue around line_model.hpp and diag_model.hpp: the console facade's lock serializes
// a completed line, and each VM's diagnostic budget has its own lock (its reports come from several cores).

#include "console_mux/console_mux.hpp"

#include "console_mux/line_model.hpp"
#include "contracts/vm_liveness.hpp"
#include "hal/console.hpp"
#include "hal/timer.hpp"
#include "hal/trace.hpp"
#include "nova/abi/guest.hpp"
#include "nova/sync.hpp"

#include <cstddef>
#include <optional>

namespace nova::console_mux {
namespace {

DomainArray<VcpuSlot, LineBuf> g_line;
std::size_t                    g_focus = 0; // VM receiving host input, always configured

struct DiagState {
  sync::SpinLock lock; // a VM's vCPUs and its DMA faults report from several cores
  DiagBudget     budget;
};
DomainArray<VmId, DiagState> g_diag;

void emit(VcpuSlot slot) noexcept {
  LineBuf&               l    = g_line[slot];
  const std::string_view line = finish_line(l, vm_of(slot).raw());
  // Hooked here and not in guest_putc: a per-byte hook on the console
  // path would amplify itself, tens of thousands of records deep, every
  // time a guest printed its boot log.
  trace_emit(NOVA_TRACE_EV_UART_LINE, static_cast<std::uint32_t>(slot.raw()), l.len);
  console::line(line);
  l.len = 0;
}

// A focus target must carry a vuart and be on: input to anything else would land in a void no guest reads.
[[nodiscard]] auto focus_valid(std::size_t raw) noexcept -> bool {
  const std::optional<VmId> vm = vm_id(raw);
  if (!vm || guest_of(*vm).uart != UartKind::kVuart) {
    return false;
  }
  VmLivenessCall call{.vm = *vm};
  cib::service<VmLivenessService>(&call);
  return call.live;
}

[[nodiscard]] auto cycle_focus(std::size_t from) noexcept -> std::size_t {
  return next_focus(from, guest_table().size(), focus_valid);
}

} // namespace

void guest_putc(VcpuSlot slot, char c) noexcept {
  if (put_char(g_line[slot], c)) {
    emit(slot);
  }
}

void guest_write(VcpuSlot slot, std::string_view sv) noexcept {
  for (const char c : sv) {
    guest_putc(slot, c);
  }
}

void flush(VcpuSlot slot) noexcept {
  if (g_line[slot].len != 0) {
    emit(slot);
  }
}

auto admit_diag(VmId vm) noexcept -> DiagVerdict {
  DiagState&  state = g_diag[vm];
  sync::Guard guard{state.lock};
  return admit(state.budget, hyp_timer::now(), hyp_timer::ms_to_ticks(kDiagWindowMs));
}

auto input_route(char c) noexcept -> std::optional<VmId> {
  if (c != kFocusByte) {
    // The boot default (VM 0) may not carry a vuart, and the focused VM
    // may have died since — re-route instead of feeding a void.
    if (!focus_valid(g_focus)) {
      g_focus = cycle_focus(g_focus);
    }
    return vm_id(g_focus);
  }
  g_focus = cycle_focus(g_focus);
  console::line("[mux] focus vm", console::Dec{g_focus}, "\n");
  return std::nullopt;
}

} // namespace nova::console_mux

namespace nova {

void console_mux_component::on_vm_reset(VmResetCall* call) noexcept {
  for (std::size_t v = 0; const auto slot = vcpu_slot(call->vm, v); ++v) {
    console_mux::g_line[*slot].len = 0;
  }
}

void console_mux_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(&console_mux::g_focus, sizeof console_mux::g_focus);
}

} // namespace nova
