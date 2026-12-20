#pragma once

// Stage-2-only stream table entry encoding for the initial DMA path.
// Stage-1 context descriptors are intentionally outside this encoder.

#include "core_mmu/stage2_descriptor.hpp"
#include "smmu/domain_model.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace nova::smmu {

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
inline constexpr std::uint64_t kT0sz           = mmu::kStage2T0sz;
inline constexpr std::uint64_t kSl0            = mmu::kStage2Sl0;
inline constexpr std::uint64_t kWriteBack      = 0b11;
inline constexpr std::uint64_t kInnerShareable = 0b11;
inline constexpr std::uint64_t kGranule4k      = mmu::kStage2Granule4k;
inline constexpr std::uint64_t kPhysicalSize   = mmu::kStage2PaSize;

} // namespace ste

[[nodiscard]] constexpr auto make_abort_ste() noexcept -> StreamTableEntry {
  StreamTableEntry entry{};
  entry[0] = ste::kValid;
  return entry;
}

// Encodes a context validate_contexts accepted: its root is page-aligned, below the PA limit, and belongs
// to a DMA-only table set rather than a CPU table with shared mappings.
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

// The entry a configured stream gets, decoded field by field. The geometry fields are the load-bearing
// ones: they come from the Stage 2 definition and must survive the shifts.
static_assert(
    [] {
      const std::uint64_t    root    = 0x0000'0000'1234'5000;
      const std::uint16_t    vmid    = 0x1234;
      const StreamTableEntry ste_out = make_stage2_ste({.owner_vm = 0, .vmid = vmid, .root_pa = root});
      const std::uint64_t    cfg     = ste_out[2];
      return ste_out[0] == 0xDULL && // V = 1, Config = 0b110 (Stage 2 only)
             (cfg & ste::kVmidMask) == vmid && ((cfg >> ste::kT0szShift) & 0x3FULL) == ste::kT0sz &&
             ((cfg >> ste::kSl0Shift) & 0x3ULL) == ste::kSl0 &&
             ((cfg >> ste::kIrgn0Shift) & 0x3ULL) == ste::kWriteBack &&
             ((cfg >> ste::kOrgn0Shift) & 0x3ULL) == ste::kWriteBack &&
             ((cfg >> ste::kSh0Shift) & 0x3ULL) == ste::kInnerShareable &&
             ((cfg >> ste::kTg0Shift) & 0x3ULL) == ste::kGranule4k &&
             ((cfg >> ste::kPsShift) & 0x7ULL) == ste::kPhysicalSize && (cfg & ste::kAa64) != 0U &&
             (cfg & ste::kProtectedTableWalk) != 0U && // a device walk may not reach hypervisor memory
             (cfg & ste::kRecordFault) != 0U &&        // a refused transaction leaves a record behind
             ste_out[3] == root && ste_out[1] == 0U && ste_out[4] == 0U && ste_out[5] == 0U && ste_out[6] == 0U &&
             ste_out[7] == 0U; // no stage-1 context descriptor
    }(),
    "a configured stream translates through its VM's Stage 2 with the CPU's own walk geometry");

static_assert(make_abort_ste()[0] == ste::kValid, // valid with Config = 0: every transaction refused
              "the abort entry translates nothing");

} // namespace nova::smmu
