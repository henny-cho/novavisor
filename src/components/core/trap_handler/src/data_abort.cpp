// Stage 2 Data Abort dispatch, the MMIO emulation path: the pure syndrome decode wired to MmioService,
// or a guest-fault outcome for the guest entry.

#include "nova/arch/data_abort.hpp"

#include "dispatch.hpp"
#include "hal/console.hpp"
#include "hal/trace.hpp"
#include "trap_handler/mmio.hpp"
#include "trap_handler/trap_handler.hpp"

#include <cib/top.hpp>
#include <cstdint>

namespace nova::trap {

// Anything without a full syndrome (ISV=0: load/store pair, writeback,
// ...) or that is not a plain translation fault is not emulatable and
// faults the VM.
auto dispatch_data_abort(TrapContext* ctx, VcpuSlot self) noexcept -> TrapOutcome {
  const auto da = esr::parse_data_abort(ctx->esr);
  if (!da.isv || da.s1ptw || !esr::is_translation_fault(da.dfsc)) {
    console::write("[trap_handler] unemulatable guest data abort\n");
    dump_trap_context(ctx);
    return {.kind = TrapOutcome::Kind::kGuestFault};
  }

  std::uint64_t hpfar = 0;
  __asm__ volatile("mrs %0, hpfar_el2" : "=r"(hpfar));

  MmioCall call{.ctx     = ctx,
                .ipa     = esr::fault_ipa(hpfar, ctx->far),
                .size    = da.size,
                .write   = da.write,
                .value   = 0,
                .self    = self,
                .handled = false};
  if (da.write && da.srt != esr::kSrtZeroReg) {
    call.value = esr::extend_mmio_read(ctx->x[da.srt], da.size, false, true); // truncate to size
  }
  // The access as the guest made it, before any device model sees it.
  trace_emit(NOVA_TRACE_EV_MMIO, static_cast<std::uint32_t>(da.size) | (da.write ? 0x100U : 0U), call.ipa, call.value);
  cib::service<MmioService>(&call);

  if (!call.handled) {
    console::write("[trap_handler] unclaimed MMIO access at IPA=0x");
    console::write_hex64(call.ipa);
    console::write("\n");
    dump_trap_context(ctx);
    return {.kind = TrapOutcome::Kind::kGuestFault};
  }

  if (!da.write && da.srt != esr::kSrtZeroReg) {
    ctx->x[da.srt] = esr::extend_mmio_read(call.value, da.size, da.sign_extend, da.sixty_four);
  }
  // Unlike HVC, a Data Abort's ELR points AT the faulting instruction:
  // step over it now that the access has been emulated (A64 = 4 bytes).
  ctx->elr += 4;
  return {};
}

} // namespace nova::trap
