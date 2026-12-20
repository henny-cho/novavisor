#pragma once

// Guest table construction shared by AArch64 board profiles.

#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"

#include <cstddef>
#include <cstdint>

namespace nova::project {

// Every guest sees and links against the same IPA window (guest_layout.h); only the backing PA slot differs.
inline constexpr std::uint64_t kGuestIpaBase = NOVA_GUEST_IPA_BASE;

// Per-guest DTB IPA and initial SP_EL1: the DTB sits at the configured window top and the stack grows down
// from it; for the minimum window this is the demo linker script's __stack_top.
[[nodiscard]] constexpr auto guest_dtb_ipa(std::uint64_t mem_size) noexcept -> std::uint64_t {
  return kGuestIpaBase + mem_size - NOVA_GUEST_DTB_SIZE;
}

// Builds the runtime table once on the boot core, in EarlyRuntimeInit before any component init.
void init_guest_table() noexcept;

} // namespace nova::project
