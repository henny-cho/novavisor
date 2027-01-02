#pragma once

// Pure vGICv3 register model (Arm IHI 0069): GICD/GICR frame accesses on plain state, unknown offsets
// reported to the caller. Simplified on purpose: one SPI word; CTLR, WAKER, ICFGR and IGROUPR do not gate
// delivery (every LR is Group 1, since a DS=1 guest may program Group 0 yet enable only Group 1);
// IROUTER keeps Aff0 (IRM unsupported) and applies from the next post. LR injection lives in vgic_delivery.hpp.

#include "nova/arch/gicv3/regs.h"
#include "nova/arch/gicv3/sgi.hpp"
#include "nova/arch/gicv3/spi.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

namespace nova::vgic {

inline constexpr std::uint32_t kNumPrivate = arch::gicv3::kSpiIntidBase; // SGIs and PPIs end where SPIs begin
inline constexpr std::uint32_t kNumSpis    = 32;                         // SPI 32..63 (one register word)
inline constexpr std::uint32_t kMaxIntid   = kNumPrivate + kNumSpis;

// --- Register frame layout ---------------------------------------------------
// Offsets and bits come from the shared architecture header; only the
// values this model chooses to advertise are defined here.

inline constexpr std::uint64_t kGicdFrameSize = NOVA_GICD_FRAME_SIZE;
inline constexpr std::uint64_t kGicrFrameSize = NOVA_GICR_FRAME_SIZE;

// Distributor offsets.
inline constexpr std::uint64_t kGicdCtlr   = NOVA_GICD_CTLR;
inline constexpr std::uint64_t kGicdTyper  = NOVA_GICD_TYPER;
inline constexpr std::uint64_t kGicdIidr   = NOVA_GICD_IIDR;
inline constexpr std::uint64_t kGicdTyper2 = NOVA_GICD_TYPER2;
inline constexpr std::uint64_t kGicdPidr2  = NOVA_GICD_PIDR2;

// Distributor SPI banks (word 1 = INTIDs 32..63).
inline constexpr std::uint64_t kGicdIgroupr1      = NOVA_GICD_IGROUPR1;
inline constexpr std::uint64_t kGicdIsenabler1    = NOVA_GICD_ISENABLER1;
inline constexpr std::uint64_t kGicdIcenabler1    = NOVA_GICD_ICENABLER1;
inline constexpr std::uint64_t kGicdIspendr1      = NOVA_GICD_ISPENDR1;
inline constexpr std::uint64_t kGicdIcpendr1      = NOVA_GICD_ICPENDR1;
inline constexpr std::uint64_t kGicdIsactiver1    = NOVA_GICD_ISACTIVER1;
inline constexpr std::uint64_t kGicdIcactiver1    = NOVA_GICD_ICACTIVER1;
inline constexpr std::uint64_t kGicdIpriorityrSpi = NOVA_GICD_IPRIORITYR + kNumPrivate;
inline constexpr std::uint64_t kGicdIpriorityrEnd = NOVA_GICD_IPRIORITYR + kMaxIntid;
inline constexpr std::uint64_t kGicdIcfgr2        = NOVA_GICD_ICFGR2;
inline constexpr std::uint64_t kGicdIcfgr3        = NOVA_GICD_ICFGR3;
inline constexpr std::uint64_t kGicdIgrpmodr1     = NOVA_GICD_IGRPMODR1;
inline constexpr std::uint64_t kGicdIrouterSpi    = NOVA_GICD_IROUTER + 8ULL * kNumPrivate;
inline constexpr std::uint64_t kGicdIrouterEnd    = NOVA_GICD_IROUTER + 8ULL * kMaxIntid;

// Redistributor RD_base frame offsets.
inline constexpr std::uint64_t kGicrCtlr    = NOVA_GICR_CTLR;
inline constexpr std::uint64_t kGicrIidr    = NOVA_GICR_IIDR;
inline constexpr std::uint64_t kGicrTyper   = NOVA_GICR_TYPER; // 64-bit
inline constexpr std::uint64_t kGicrTyperHi = NOVA_GICR_TYPER_HI;
inline constexpr std::uint64_t kGicrWaker   = NOVA_GICR_WAKER;
inline constexpr std::uint64_t kGicrPidr2   = NOVA_GICR_PIDR2;

// Redistributor SGI_base frame offsets (RD_base + 64 KiB).
inline constexpr std::uint64_t kGicrSgiFrame     = NOVA_GICR_SGI_FRAME;
inline constexpr std::uint64_t kGicrIgroupr0     = NOVA_GICR_IGROUPR0;
inline constexpr std::uint64_t kGicrIsenabler0   = NOVA_GICR_ISENABLER0;
inline constexpr std::uint64_t kGicrIcenabler0   = NOVA_GICR_ICENABLER0;
inline constexpr std::uint64_t kGicrIspendr0     = NOVA_GICR_ISPENDR0;
inline constexpr std::uint64_t kGicrIcpendr0     = NOVA_GICR_ICPENDR0;
inline constexpr std::uint64_t kGicrIsactiver0   = NOVA_GICR_ISACTIVER0;
inline constexpr std::uint64_t kGicrIcactiver0   = NOVA_GICR_ICACTIVER0;
inline constexpr std::uint64_t kGicrIpriorityr   = NOVA_GICR_IPRIORITYR; // 32 bytes
inline constexpr std::uint64_t kGicrIpriorityEnd = kGicrIpriorityr + kNumPrivate;
inline constexpr std::uint64_t kGicrIcfgr0       = NOVA_GICR_ICFGR0;
inline constexpr std::uint64_t kGicrIcfgr1       = NOVA_GICR_ICFGR1;
inline constexpr std::uint64_t kGicrIgrpmodr0    = NOVA_GICR_IGRPMODR0;

// Read-only identification values (emulation policy, not architecture).
inline constexpr std::uint32_t kGicdCtlrDs = NOVA_GICD_CTLR_DS;
// ITLinesNumber=1 (INTIDs 0..63 implemented) with IDbits advertising
// the architectural 10-bit INTID space so drivers computing the ID
// range (e.g. Linux gic-v3) see the 1020..1023 specials as encodable.
inline constexpr std::uint32_t kGicdTyperValue = (9U << 19U) | 1U;
inline constexpr std::uint32_t kGicrTyperLast  = 1U << 4U;   // highest frame of the VM
inline constexpr std::uint32_t kGicIidrValue   = 0x43B;      // implementer: Arm
inline constexpr std::uint32_t kPidr2GicV3     = 0x3U << 4U; // ArchRev = GICv3

// What a guest GIC driver learns by probing, decoded the way it reads
// the fields. Drivers size their INTID range and pick their register
// view from these two words, and some refuse to bind on a mismatch.
static_assert((kGicdTyperValue & 0x1FU) == 1U &&              // ITLinesNumber = 1: INTIDs 0..63
                  ((kGicdTyperValue >> 19U) & 0x1FU) == 9U && // IDbits: 10-bit space, so 1020..1023 encode
                  (kGicdTyperValue & (1U << 17U)) == 0U &&    // LPIS clear: nothing probes for an ITS
                  kPidr2GicV3 == 0x30U,
              "the distributor advertises a 64-INTID GICv3 with no LPI support");

// The redistributor frame emulated: `number` is the vCPU index (TYPER.Processor_Number and affinity Aff0,
// equal to its VMPIDR so the guest's affinity walk finds its frame); `last` ends the walk.
struct RedistId {
  std::uint32_t number = 0;
  bool          last   = true;
};

[[nodiscard]] constexpr auto redist_typer(RedistId id) noexcept -> std::uint64_t {
  return (static_cast<std::uint64_t>(id.number) << 32U) | (static_cast<std::uint64_t>(id.number) << 8U) |
         (id.last ? kGicrTyperLast : 0U);
}

struct RedistFrameRef {
  std::size_t   vcpu   = 0; // frame index within the VM
  std::uint64_t offset = 0; // offset within the frame
  RedistId      id{};
};

// A GICR access selects a frame by stride; frames at or past the VM's
// vcpu count are unmapped (RAZ/WI).
[[nodiscard]] constexpr auto decode_redist_frame(std::uint64_t off, std::size_t vcpus) noexcept
    -> std::optional<RedistFrameRef> {
  const auto frame = static_cast<std::size_t>(off / kGicrFrameSize);
  if (frame >= vcpus) {
    return std::nullopt;
  }
  return RedistFrameRef{
      .vcpu   = frame,
      .offset = off % kGicrFrameSize,
      .id     = {.number = static_cast<std::uint32_t>(frame), .last = frame == vcpus - 1U},
  };
}

// GICR_WAKER bits.
inline constexpr std::uint32_t kWakerProcessorSleep = NOVA_GICR_WAKER_PROCESSOR_SLEEP;
inline constexpr std::uint32_t kWakerChildrenAsleep = NOVA_GICR_WAKER_CHILDREN_ASLEEP;

// --- Trapped ICC_SGI1R_EL1 (ICH_HCR_EL2.TC) ------------------------------------

// vCPU indices in the sender's VM a trapped SGI reaches. Flat topology (VMPIDR Aff0 = vCPU index): a
// nonzero upper affinity or range selector names a CPU outside this VM, so it selects nobody.
[[nodiscard]] constexpr auto sgi1r_targets(const arch::gicv3::Sgi1r& sgi, std::size_t sender,
                                           std::size_t vcpus) noexcept -> std::uint32_t {
  const auto all = static_cast<std::uint32_t>((1U << vcpus) - 1U);
  if (sgi.irm) {
    return all & ~(1U << sender);
  }
  if (sgi.aff1 != 0U || sgi.aff2 != 0U || sgi.aff3 != 0U || sgi.rs != 0U) {
    return 0;
  }
  return sgi.targets & all;
}

// --- State ------------------------------------------------------------------

// Distributor state, one per VM: SPI enable/pending/priority/route shared by its vCPUs, IROUTER Aff0 the
// target. Reset: Group 1, disabled, routed to vCPU 0. `spi_pending` is pending not yet in any LR.
struct DistState {
  std::uint32_t                      ctlr        = 0;
  std::uint32_t                      spi_group   = ~0U;
  std::uint32_t                      spi_enabled = 0;
  std::uint32_t                      spi_pending = 0;
  std::array<std::uint8_t, kNumSpis> spi_prio{};
  std::array<std::uint8_t, kNumSpis> spi_route{};
  // The physical INTID behind each pending SPI, which the guest's EOI re-arms; 0 when EL2 made it up.
  std::array<std::uint32_t, kNumSpis> spi_source{};
};

// The pending SPIs with a physical interrupt behind them: a guest ICPENDR1 clear must not drop one, since only
// its EOI re-arms the device's line.
[[nodiscard]] constexpr auto sourced_pending(const DistState& d) noexcept -> std::uint32_t {
  std::uint32_t mask = 0;
  for (std::size_t i = 0; i < kNumSpis; ++i) {
    mask |= (d.spi_source[i] != 0U ? 1U : 0U) << i;
  }
  return mask;
}

// Delivery target of an SPI within its VM: IROUTER Aff0 clamped to the
// VM's vCPU count (an out-of-range route falls back to vCPU 0).
[[nodiscard]] constexpr auto spi_target(const DistState& d, std::uint32_t intid, std::size_t vcpus) noexcept
    -> std::uint32_t {
  const std::uint32_t route = d.spi_route[intid - kNumPrivate];
  return route < vcpus ? route : 0U;
}

// Reset: private interrupts in Group 1, SGIs enabled so injected doorbells work before the guest touches its
// redistributor, PPIs disabled. `pending` is the ISPENDR0 view delivery drains.
struct RedistState {
  bool                                  asleep     = true;
  std::uint32_t                         igroupr0   = ~0U;
  std::uint32_t                         isenabler0 = 0xFFFFU;
  std::uint32_t                         pending    = 0; // software pending, not in any LR
  std::array<std::uint8_t, kNumPrivate> prio{};
};

// Outcome of a write or a post: `known` says the model has the register or INTID, `delivery` that an enable, pending
// or route bit moved. Only then does the owning core have anything to refill; whoever moved the bit asks it, once.
struct WriteResult {
  bool known    = false;
  bool delivery = false;

  [[nodiscard]] constexpr explicit operator bool() const noexcept { return known; }
};

namespace detail {

// Store `value` into a field refill() reads.
template <typename T>
[[nodiscard]] constexpr auto store(T& field, T value) noexcept -> WriteResult {
  return {.known = true, .delivery = std::exchange(field, value) != value};
}

} // namespace detail

// Latch a private INTID pending.
[[nodiscard]] constexpr auto pend_private(RedistState& r, std::uint32_t vintid) noexcept -> WriteResult {
  return vintid < kNumPrivate ? detail::store(r.pending, r.pending | (1U << vintid)) : WriteResult{};
}

// Latch an SPI pending; spi_target() names who takes it, read under the same lock.
[[nodiscard]] constexpr auto pend_spi(DistState& d, std::uint32_t vintid) noexcept -> WriteResult {
  return vintid >= kNumPrivate && vintid < kMaxIntid
             ? detail::store(d.spi_pending, d.spi_pending | (1U << (vintid - kNumPrivate)))
             : WriteResult{};
}

// --- Register emulation -------------------------------------------------------

namespace detail {

inline constexpr std::uint32_t kBitsPerByte = 8;

// Byte-lane read/write helpers for the byte-indexed IPRIORITYR block.
inline auto prio_read(const std::array<std::uint8_t, kNumPrivate>& prio, std::uint64_t first,
                      std::uint32_t size) noexcept -> std::uint64_t {
  std::uint64_t v = 0;
  for (std::uint32_t i = 0; i < size; ++i) {
    v |= static_cast<std::uint64_t>(prio[first + i]) << (kBitsPerByte * i);
  }
  return v;
}

inline void prio_write(std::array<std::uint8_t, kNumPrivate>& prio, std::uint64_t first, std::uint32_t size,
                       std::uint64_t value) noexcept {
  for (std::uint32_t i = 0; i < size; ++i) {
    prio[first + i] = static_cast<std::uint8_t>(value >> (kBitsPerByte * i));
  }
}

} // namespace detail

// Offsets the model does not keep (DS=1 configuration, active state living in the LRs): RAZ/WI, read by
// both directions from this one list.
inline constexpr std::array kDistIgnored{kGicdIcfgr2, kGicdIcfgr3, kGicdIgrpmodr1, kGicdIsactiver1, kGicdIcactiver1};
inline constexpr std::array kRedistIgnored{kGicrIcfgr0, kGicrIcfgr1, kGicrIgrpmodr0, kGicrIsactiver0, kGicrIcactiver0};

[[nodiscard]] constexpr auto is_ignored(std::span<const std::uint64_t> offsets, std::uint64_t off) noexcept -> bool {
  for (const std::uint64_t candidate : offsets) {
    if (candidate == off) {
      return true;
    }
  }
  return false;
}

// A read answers nothing for an offset the model does not cover.
[[nodiscard]] inline auto dist_read(const DistState& d, std::uint64_t off, std::uint32_t size) noexcept
    -> std::optional<std::uint64_t> {
  if (off >= kGicdIpriorityrSpi && off + size <= kGicdIpriorityrEnd) {
    return detail::prio_read(d.spi_prio, off - kGicdIpriorityrSpi, size);
  }
  if (off >= kGicdIrouterSpi && off < kGicdIrouterEnd) {
    // Aligned low word (or a full 64-bit read) sees the stored Aff0;
    // the high word is always zero in the flat virtual topology.
    return (off % 8U) == 0U ? d.spi_route[(off - kGicdIrouterSpi) / 8U] : 0U;
  }
  switch (off) {
  case kGicdCtlr:
    // DS is RO-set: one security state is all there is, and guest GIC
    // drivers pick their register view (and may refuse to boot) by it.
    return d.ctlr | kGicdCtlrDs;
  case kGicdTyper:
    return kGicdTyperValue;
  case kGicdTyper2:
    return 0; // no extended features (pre-GICv3.1 shape)
  case kGicdIidr:
    return kGicIidrValue;
  case kGicdPidr2:
    return kPidr2GicV3;
  case kGicdIgroupr1:
    return d.spi_group;
  case kGicdIsenabler1:
  case kGicdIcenabler1:
    return d.spi_enabled;
  case kGicdIspendr1:
  case kGicdIcpendr1:
    return d.spi_pending;
  default:
    return is_ignored(kDistIgnored, off) ? std::optional<std::uint64_t>{0} : std::nullopt;
  }
}

[[nodiscard]] inline auto dist_write(DistState& d, std::uint64_t off, std::uint32_t size, std::uint64_t value) noexcept
    -> WriteResult {
  if (off >= kGicdIpriorityrSpi && off + size <= kGicdIpriorityrEnd) {
    detail::prio_write(d.spi_prio, off - kGicdIpriorityrSpi, size, value);
    return {.known = true}; // priority orders delivery, never gates it
  }
  if (off >= kGicdIrouterSpi && off < kGicdIrouterEnd) {
    if ((off % 8U) == 0U) {
      return detail::store(d.spi_route[(off - kGicdIrouterSpi) / 8U],
                           static_cast<std::uint8_t>(value)); // Aff0 only, IRM ignored
    }
    return {.known = true}; // high word is WI in the flat topology
  }
  const auto word = static_cast<std::uint32_t>(value);
  switch (off) {
  case kGicdCtlr:
    d.ctlr = word;
    return {.known = true};
  case kGicdIgroupr1:
    d.spi_group = word;
    return {.known = true}; // stored for read-back, never gates delivery
  case kGicdIsenabler1:
    return detail::store(d.spi_enabled, d.spi_enabled | word);
  case kGicdIcenabler1:
    return detail::store(d.spi_enabled, d.spi_enabled & ~word);
  case kGicdIspendr1:
    return detail::store(d.spi_pending, d.spi_pending | word);
  case kGicdIcpendr1:
    return detail::store(d.spi_pending, d.spi_pending & (~word | sourced_pending(d)));
  default:
    // Accepted and dropped: fixed level/group, active state in the LRs.
    return is_ignored(kDistIgnored, off) ? WriteResult{.known = true} : WriteResult{};
  }
}

[[nodiscard]] inline auto redist_read(const RedistState& r, std::uint64_t off, std::uint32_t size,
                                      RedistId id = {}) noexcept -> std::optional<std::uint64_t> {
  if (off >= kGicrIpriorityr && off + size <= kGicrIpriorityEnd) {
    return detail::prio_read(r.prio, off - kGicrIpriorityr, size);
  }
  switch (off) {
  case kGicrCtlr:
    return 0;
  case kGicrIidr:
    return kGicIidrValue;
  case kGicrTyper:
    return redist_typer(id); // trap layer truncates 4-byte reads
  case kGicrTyperHi:
    return redist_typer(id) >> 32U;
  case kGicrWaker:
    // ChildrenAsleep mirrors ProcessorSleep — the wake handshake
    // completes immediately (there is no physical child to wait for).
    return r.asleep ? (kWakerProcessorSleep | kWakerChildrenAsleep) : 0U;
  case kGicrPidr2:
    return kPidr2GicV3;
  case kGicrIgroupr0:
    return r.igroupr0;
  case kGicrIsenabler0:
  case kGicrIcenabler0:
    return r.isenabler0;
  case kGicrIspendr0:
  case kGicrIcpendr0:
    return r.pending;
  default:
    return is_ignored(kRedistIgnored, off) ? std::optional<std::uint64_t>{0} : std::nullopt;
  }
}

[[nodiscard]] inline auto redist_write(RedistState& r, std::uint64_t off, std::uint32_t size,
                                       std::uint64_t value) noexcept -> WriteResult {
  if (off >= kGicrIpriorityr && off + size <= kGicrIpriorityEnd) {
    detail::prio_write(r.prio, off - kGicrIpriorityr, size, value);
    return {.known = true}; // priority orders delivery, never gates it
  }
  const auto word = static_cast<std::uint32_t>(value);
  switch (off) {
  case kGicrCtlr:
    return {.known = true}; // no LPI support — WI
  case kGicrWaker:
    r.asleep = (word & kWakerProcessorSleep) != 0U;
    return {.known = true};
  case kGicrIgroupr0:
    r.igroupr0 = word;
    return {.known = true}; // stored for read-back, never gates delivery
  case kGicrIsenabler0:
    return detail::store(r.isenabler0, r.isenabler0 | word);
  case kGicrIcenabler0:
    return detail::store(r.isenabler0, r.isenabler0 & ~word);
  case kGicrIspendr0:
    return detail::store(r.pending, r.pending | word);
  case kGicrIcpendr0:
    return detail::store(r.pending, r.pending & ~word);
  default:
    // Accepted and dropped: fixed config/group, active state in the LRs.
    return is_ignored(kRedistIgnored, off) ? WriteResult{.known = true} : WriteResult{};
  }
}

} // namespace nova::vgic
