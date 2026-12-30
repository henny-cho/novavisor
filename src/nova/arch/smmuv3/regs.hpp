#pragma once

#include <cstdint>

namespace nova::arch::smmuv3 {

inline constexpr std::uint32_t kIdr0    = 0x0000;
inline constexpr std::uint32_t kIdr1    = 0x0004;
inline constexpr std::uint32_t kIdr5    = 0x0014;
inline constexpr std::uint32_t kCr0     = 0x0020;
inline constexpr std::uint32_t kCr0Ack  = 0x0024;
inline constexpr std::uint32_t kCr1     = 0x0028;
inline constexpr std::uint32_t kCr2     = 0x002C;
inline constexpr std::uint32_t kGbpa    = 0x0044;
inline constexpr std::uint32_t kIrqCtrl = 0x0050;
inline constexpr std::uint32_t kIrqAck  = 0x0054;
inline constexpr std::uint32_t kGerror  = 0x0060;
inline constexpr std::uint32_t kGerrorN = 0x0064;

inline constexpr std::uint32_t kStrtabBase    = 0x0080;
inline constexpr std::uint32_t kStrtabBaseCfg = 0x0088;
inline constexpr std::uint32_t kCmdqBase      = 0x0090;
inline constexpr std::uint32_t kCmdqProd      = 0x0098;
inline constexpr std::uint32_t kCmdqCons      = 0x009C;
inline constexpr std::uint32_t kEvtqBase      = 0x00A0;
inline constexpr std::uint32_t kEvtqProd      = 0x00A8;
inline constexpr std::uint32_t kEvtqCons      = 0x00AC;

inline constexpr std::uint32_t kIdr0S2p         = 1U << 0;
inline constexpr std::uint32_t kIdr0TtfMask     = 3U << 2;
inline constexpr std::uint32_t kIdr0TtfAarch64  = 2U << 2;
inline constexpr std::uint32_t kIdr0Coherent    = 1U << 4;
inline constexpr std::uint32_t kIdr1SidSizeMask = 0x3FU;
inline constexpr std::uint32_t kIdr1EvtqsShift  = 16U;
inline constexpr std::uint32_t kIdr1CmdqsShift  = 21U;
inline constexpr std::uint32_t kIdr1QsizeMask   = 0x1FU;
inline constexpr std::uint32_t kIdr1QueuePreset = 1U << 29;
inline constexpr std::uint32_t kIdr1TablePreset = 1U << 30;
inline constexpr std::uint32_t kIdr5OasMask     = 0x7U;
inline constexpr std::uint32_t kIdr5Granule4k   = 1U << 4;

inline constexpr std::uint32_t kCr0SmmuEnable = 1U << 0;
inline constexpr std::uint32_t kCr0EvtqEnable = 1U << 2;
inline constexpr std::uint32_t kCr0CmdqEnable = 1U << 3;
inline constexpr std::uint32_t kCr2RecordSid  = 1U << 1;
inline constexpr std::uint32_t kCr2PrivateTlb = 1U << 2;
inline constexpr std::uint32_t kGbpaAbort     = 1U << 20;
inline constexpr std::uint32_t kGbpaUpdate    = 1U << 31;

// CR1 attributes for the device's own walks: an inner/outer cacheability
// pair and a shareability field per structure, the queues in bits [5:0]
// and the stream table in [11:6]. Each field is two bits wide.
inline constexpr std::uint32_t kCr1QueueIcShift   = 0;
inline constexpr std::uint32_t kCr1QueueOcShift   = 2;
inline constexpr std::uint32_t kCr1QueueShShift   = 4;
inline constexpr std::uint32_t kCr1TableIcShift   = 6;
inline constexpr std::uint32_t kCr1TableOcShift   = 8;
inline constexpr std::uint32_t kCr1TableShShift   = 10;
inline constexpr std::uint32_t kCr1WriteBack      = 0b01; // cacheability: write-back
inline constexpr std::uint32_t kCr1InnerShareable = 0b11; // shareability: inner

inline constexpr std::uint32_t kIrqGerror = 1U << 0;
inline constexpr std::uint32_t kIrqEvent  = 1U << 2;

inline constexpr std::uint32_t kCmdqConsErrorMask = 0x7FU << 24U;

inline constexpr std::uint64_t kStrtabBaseRa   = 1ULL << 62;
inline constexpr std::uint64_t kStrtabAddrMask = 0x000F'FFFF'FFFF'FFC0ULL;
inline constexpr std::uint64_t kQueueBaseRwa   = 1ULL << 62;
inline constexpr std::uint64_t kQueueAddrMask  = 0x000F'FFFF'FFFF'FFE0ULL;

// Queue and table walks: write-back cacheable, inner shareable, like the EL2 Stage-1 normal mapping, so
// the device's and the hypervisor's views of rings and stream table stay coherent on silicon.
inline constexpr std::uint32_t kCr1Cacheable =
    (kCr1WriteBack << kCr1QueueIcShift) | (kCr1WriteBack << kCr1QueueOcShift) |
    (kCr1InnerShareable << kCr1QueueShShift) | (kCr1WriteBack << kCr1TableIcShift) |
    (kCr1WriteBack << kCr1TableOcShift) | (kCr1InnerShareable << kCr1TableShShift);
inline constexpr std::uint32_t kCr2Protected = kCr2PrivateTlb | kCr2RecordSid;
inline constexpr std::uint32_t kFaultIrqs    = kIrqEvent | kIrqGerror;
inline constexpr std::uint32_t kEnabledCr0   = kCr0CmdqEnable | kCr0EvtqEnable | kCr0SmmuEnable;

// The words that reach the device, pinned to the values a register dump shows: a field at the wrong offset
// still reads as the same sentence above and programs a different SMMU.
static_assert(kCr1Cacheable == 0x0D75 &&  // write-back inner+outer, inner shareable, for queues [5:0] and table [11:6]
                  kCr2Protected == 0x6 && // private TLB maintenance, and record the SID of a faulting stream
                  kFaultIrqs == 0x5 &&    // GERROR and the event queue
                  kEnabledCr0 == 0xD,     // command queue, event queue, then translation
              "the control profile encodes the fields where the registers hold them");

[[nodiscard]] constexpr auto stream_table_base(std::uint64_t pa) noexcept -> std::uint64_t {
  return (pa & kStrtabAddrMask) | kStrtabBaseRa;
}

[[nodiscard]] constexpr auto queue_base(std::uint64_t pa, std::uint8_t log2_entries) noexcept -> std::uint64_t {
  return (pa & kQueueAddrMask) | kQueueBaseRwa | log2_entries;
}

[[nodiscard]] constexpr auto stream_table_config(std::uint8_t sid_bits) noexcept -> std::uint32_t {
  return sid_bits;
}

// A base register carries the address, the walk hint and (for a queue) the size in one word. A misplaced
// field points the device at memory nobody wrote while every capability check passes, so words are pinned.
static_assert(stream_table_base(0x4000'0000) == 0x4000'0000'4000'0000 && // address, plus read-allocate at bit 62
                  queue_base(0x4000'1000, 4) == 0x4000'0000'4000'1004 && // and log2 entries in the low bits
                  queue_base(0x4000'2000, 4) == 0x4000'0000'4000'2004 && //
                  stream_table_config(5) == 5,                           // linear table: LOG2SIZE is the whole word
              "the base registers encode address, walk hint and size in the fields the device reads");

} // namespace nova::arch::smmuv3
