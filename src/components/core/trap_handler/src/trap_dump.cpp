// TrapContext dump for every fatal trap path: enough to attribute a first failure from a serial log
// (core, translation and vector state, stage-2 fault IPA, an image-relative ELR).

#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/diag.hpp"
#include "nova/arch/data_abort.hpp"
#include "nova/arch/esr.hpp"
#include "nova/arch/trap_context.hpp"
#include "trap_handler/trap_handler.hpp"

#include <cstddef>
#include <string_view>

namespace nova {

namespace {

[[nodiscard]] auto ec_name(esr::ExceptionClass ec) noexcept -> std::string_view {
  using esr::ExceptionClass;
  switch (ec) {
  case ExceptionClass::kWfx:
    return "WFx";
  case ExceptionClass::kFpSimd:
    return "FP/SIMD";
  case ExceptionClass::kHvcAa64:
    return "HVC";
  case ExceptionClass::kSmcAa64:
    return "SMC";
  case ExceptionClass::kMsrMrs:
    return "sysreg";
  case ExceptionClass::kInstAbortLower:
    return "inst abort (lower)";
  case ExceptionClass::kInstAbortCurrent:
    return "inst abort (EL2)";
  case ExceptionClass::kDataAbortLower:
    return "data abort (lower)";
  case ExceptionClass::kDataAbortCurrent:
    return "data abort (EL2)";
  case ExceptionClass::kSpAlign:
    return "SP alignment";
  case ExceptionClass::kSerror:
    return "SError";
  default:
    return "?";
  }
}

} // namespace

void dump_trap_context(const TrapContext* ctx) noexcept {
  const diag::El2State state = diag::snapshot();
  const auto           ec    = esr::get_ec(ctx->esr);

  console::line("--- EL2 TRAP DUMP ---\n");
  console::line("CPU     : ", console::Dec{cpu::id().raw()}, "  EC : 0x", console::Hex{static_cast<std::uint64_t>(ec)},
                " (", ec_name(ec), ")\n");
  console::line("ESR_EL2 : 0x", console::Hex{ctx->esr}, "  FAR_EL2 : 0x", console::Hex{ctx->far}, "\n");
  console::line("HPFAR   : 0x", console::Hex{state.hpfar}, "  (IPA 0x", console::Hex{esr::fault_ipa(state.hpfar, 0)},
                ")\n");
  console::line("ELR_EL2 : 0x", console::Hex{ctx->elr}, "  (text+0x", console::Hex{ctx->elr - state.text_base}, ")\n");
  console::line("SPSR    : 0x", console::Hex{ctx->spsr}, "\n");
  // The frame sits at the fault-time SP (vec.S allocates it there), so SP_EL2 needs no saved copy.
  console::line("SP_EL1  : 0x", console::Hex{ctx->sp}, "  SP_EL2  : 0x",
                console::Hex{reinterpret_cast<std::uint64_t>(ctx) + sizeof(TrapContext)}, "\n");
  console::line("VBAR    : 0x", console::Hex{state.vbar}, "  SCTLR : 0x", console::Hex{state.sctlr}, "  HCR : 0x",
                console::Hex{state.hcr}, "\n");
  for (std::size_t i = 0; i < ctx->x.size(); ++i) {
    console::line("x", console::Dec{i}, " : 0x", console::Hex{ctx->x[i]}, "\n");
  }
  console::line("---------------------\n");
}

} // namespace nova
