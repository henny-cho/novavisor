#pragma once

// Stage-2 translation regime: install it, retarget it, and read the IPA of an abort being handled.

#include "hal/arch/active/stage2.hpp"
#include "nova/arch/data_abort.hpp"

#include <cstdint>

namespace nova::stage2 {

using arch::stage2::activate;
using arch::stage2::forget_vmid_before_eret;
using arch::stage2::switch_to;

// Page from HPFAR_EL2, offset from FAR_EL2.
[[nodiscard]] inline auto fault_ipa(std::uint64_t far) noexcept -> std::uint64_t {
  return esr::fault_ipa(arch::stage2::read_hpfar(), far);
}

} // namespace nova::stage2
