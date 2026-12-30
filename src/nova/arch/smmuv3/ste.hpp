#pragma once

// Stage-2-only stream table entry encoding for the initial DMA path.
// Stage-1 context descriptors are intentionally outside this encoder.

#include "nova/arch/vmsa/stage2_descriptor.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace nova::arch::smmuv3 {

// What a stream translates through.
struct TranslationContext {
  std::uint16_t vmid    = 0;
  std::uint64_t root_pa = 0;
};

using StreamTableEntry = std::array<std::uint64_t, 8>;

inline constexpr std::size_t kStreamTableEntryBytes = 64;

namespace ste {

inline constexpr std::uint64_t kValid       = 1ULL << 0U;
inline constexpr std::uint64_t kConfigShift = 1;
inline constexpr std::uint64_t kConfigMask  = 0b111ULL << kConfigShift;
inline constexpr std::uint64_t kStage2Only  = 0b110ULL;

inline constexpr std::uint64_t kVmidMask           = 0xFFFFULL;
inline constexpr std::uint64_t kT0szShift          = 32;
inline constexpr std::uint64_t kSl0Shift           = 38;
inline constexpr std::uint64_t kIrgn0Shift         = 40;
inline constexpr std::uint64_t kOrgn0Shift         = 42;
inline constexpr std::uint64_t kSh0Shift           = 44;
inline constexpr std::uint64_t kTg0Shift           = 46;
inline constexpr std::uint64_t kPsShift            = 48;
inline constexpr std::uint64_t kAa64               = 1ULL << 51U;
inline constexpr std::uint64_t kProtectedTableWalk = 1ULL << 54U;
inline constexpr std::uint64_t kRecordFault        = 1ULL << 58U;
inline constexpr std::uint64_t kS2ttbMask          = 0x000F'FFFF'FFFF'FFF0ULL;

// Walk geometry from the shared Stage 2 definition: the SMMU walks the tables VTCR_EL2 describes.
inline constexpr std::uint64_t kT0sz           = arch::stage2::kT0sz;
inline constexpr std::uint64_t kSl0            = arch::stage2::kSl0;
inline constexpr std::uint64_t kWriteBack      = 0b11;
inline constexpr std::uint64_t kInnerShareable = 0b11;
inline constexpr std::uint64_t kGranule4k      = arch::stage2::kGranule4k;
inline constexpr std::uint64_t kPhysicalSize   = arch::stage2::kPaSize;

} // namespace ste

[[nodiscard]] constexpr auto make_abort_ste() noexcept -> StreamTableEntry {
  StreamTableEntry entry{};
  entry[0] = ste::kValid;
  return entry;
}

// The root is a DMA-only table set's: page-aligned, and never a CPU table with shared mappings.
[[nodiscard]] constexpr auto make_stage2_ste(const TranslationContext& context) noexcept -> StreamTableEntry {
  StreamTableEntry entry{};
  entry[0] = ste::kValid | (ste::kStage2Only << ste::kConfigShift);
  entry[2] = (static_cast<std::uint64_t>(context.vmid) & ste::kVmidMask) | (ste::kT0sz << ste::kT0szShift) |
             (ste::kSl0 << ste::kSl0Shift) | (ste::kWriteBack << ste::kIrgn0Shift) |
             (ste::kWriteBack << ste::kOrgn0Shift) | (ste::kInnerShareable << ste::kSh0Shift) |
             (ste::kGranule4k << ste::kTg0Shift) | (ste::kPhysicalSize << ste::kPsShift) | ste::kAa64 |
             ste::kProtectedTableWalk | ste::kRecordFault;
  entry[3] = context.root_pa & ste::kS2ttbMask;
  return entry;
}

static_assert(sizeof(StreamTableEntry) == kStreamTableEntryBytes,
              "a stream table entry is the 64-byte record the SMMU indexes by stream ID");

} // namespace nova::arch::smmuv3
