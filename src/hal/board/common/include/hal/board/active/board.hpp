#pragma once

// Typed view of the active board's board_layout.h, shared by every board. The layout stays
// preprocessor-only for the linker script and is found through the search path, so each board's own
// include dir supplies it.

#include "hal/board/active/board_layout.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace nova::board::active {

// Board identity for the boot report (hal/platform.hpp re-exports it;
// generic code may not spell a board name itself).
inline constexpr std::string_view kName = NOVA_BOARD_NAME;

inline constexpr std::uintptr_t kUart0Base = NOVA_BOARD_UART0_BASE;
inline constexpr std::uint32_t  kUartIntid = NOVA_BOARD_UART0_INTID;

inline constexpr std::uintptr_t kGicdBase = NOVA_BOARD_GICD_BASE; // distributor
inline constexpr std::uintptr_t kGicrBase = NOVA_BOARD_GICR_BASE; // redistributor frame, CPU 0

inline constexpr std::uintptr_t kSmmuBase = NOVA_BOARD_SMMU_BASE;

// Physical MPIDR affinities, indexed by core. The linker script sizes stacks by the count and boot.S
// matches the boot core by MPIDR, so both must agree with the table.
inline constexpr std::size_t kSmpCpus     = NOVA_BOARD_SMP_CPUS;
inline constexpr auto        kCpuAffinity = std::to_array<std::uint64_t>({NOVA_BOARD_CPU_AFFINITY});
static_assert(kCpuAffinity.size() == kSmpCpus && kCpuAffinity[0] == NOVA_BOARD_BOOT_MPIDR);

inline constexpr std::uint64_t kGuestPaBase      = NOVA_BOARD_GUEST_PA_BASE;
inline constexpr std::uint64_t kGuestPaSize      = NOVA_BOARD_GUEST_PA_SIZE;
inline constexpr std::uint64_t kIvcShmPa         = NOVA_BOARD_IVC_SHM_PA;
inline constexpr std::uint64_t kTracePa          = NOVA_BOARD_TRACE_PA;
inline constexpr std::size_t   kTraceSize        = NOVA_BOARD_TRACE_SIZE;
inline constexpr std::uint64_t kGuestPristinePa  = NOVA_BOARD_PRISTINE_PA;
inline constexpr std::uint64_t kPristineSize     = NOVA_BOARD_PRISTINE_SIZE;
inline constexpr std::uint32_t kSmmuEventIntid   = NOVA_BOARD_SMMU_EVENT_INTID;
inline constexpr std::uint32_t kSmmuCommandIntid = NOVA_BOARD_SMMU_CMD_INTID;
inline constexpr std::uint32_t kSmmuErrorIntid   = NOVA_BOARD_SMMU_ERROR_INTID;

} // namespace nova::board::active
