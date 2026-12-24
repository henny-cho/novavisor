// Stage 2 Data Abort dispatch, the MMIO emulation path: the pure syndrome decode wired to the MMIO route
// table, or a guest-fault outcome for the guest entry.

#include "nova/arch/data_abort.hpp"

#include "dispatch.hpp"
#include "hal/console.hpp"
#include "hal/stage2.hpp"
#include "hal/trace.hpp"
#include "trap_handler/mmio.hpp"
#include "trap_handler/trap_handler.hpp"

#include <cstdint>

namespace nova::trap {

// Anything without a full syndrome (ISV=0: load/store pair, writeback,
// ...) or that is not a plain translation fault is not emulatable and
// faults the VM.
auto dispatch_data_abort(TrapContext* ctx, VcpuSlot self) noexcept -> TrapOutcome {
  const auto da = esr::parse_data_abort(ctx->esr);
  if (!da.isv || da.s1ptw || !esr::is_translation_fault(da.dfsc)) {
    console::line("[trap_handler] unemulatable guest data abort\n");
    dump_trap_context(ctx);
    return TrapExit::kGuestFault;
  }

  const bool has_x = da.srt != esr::kSrtZeroReg; // xzr reads as zero and discards writes
  MmioCall   call{.ipa   = stage2::fault_ipa(ctx->far),
                  .size  = da.size,
                  .write = da.write,
                  .value = da.write && has_x ? esr::extend_mmio_read(ctx->x[da.srt], da.size, false, true) : 0U,
                  .self  = self};
  // The access as the guest made it, before any device model sees it.
  const auto access = static_cast<std::uint16_t>(da.size | (da.write ? 0x100U : 0U));
  trace_emit(NOVA_TRACE_EV_MMIO, trace::pair_a(access, static_cast<std::uint16_t>(self.raw())), call.ipa, call.value);

  const MmioHandler handler = g_mmio_routes.find(call.ipa);
  if (handler == nullptr || handler(call) == Emulation::kUnclaimed) {
    console::line("[trap_handler] unclaimed MMIO access at IPA=0x", console::Hex{call.ipa}, "\n");
    dump_trap_context(ctx);
    return TrapExit::kGuestFault;
  }

  if (!da.write && has_x) {
    ctx->x[da.srt] = esr::extend_mmio_read(call.value, da.size, da.sign_extend, da.sixty_four);
  }
  // Unlike HVC, a Data Abort's ELR points AT the faulting instruction:
  // step over it now that the access has been emulated (A64 = 4 bytes).
  ctx->elr += 4;
  return TrapExit::kDone;
}

} // namespace nova::trap
