// Pending bitmap to list-register multiplexing over the multi-step sequences that lost deliveries (a
// re-asserted timer behind an active copy, a duplicate INTID waiting on an EOI).

#include "vgic/vgic_delivery.hpp"

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>

using namespace nova::arch::gicv3;
using namespace nova::vgic;

namespace {
constexpr std::size_t kLrs = 4; // QEMU-like list register count

// A VM of one vCPU with no SPI pending: only the private bank delivers.
auto refill(CpuState& c, std::size_t lrs) -> Refill {
  DistState quiet{};
  return nova::vgic::refill(c, quiet, lrs, 0, 1);
}
} // namespace

TEST(VgicRefill, DeliversEnabledPendingIntid) {
  CpuState c{};
  c.redist.isenabler0 |= 1U << 27U;
  c.redist.pending = 1U << 27U;

  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(c.redist.pending, 0U);
  EXPECT_TRUE(lr_in_flight(c.lr[0]));
  EXPECT_EQ(lr_vintid(c.lr[0]), 27U);
}

TEST(VgicRefill, DisabledIntidStaysPendingWithoutMaintenance) {
  CpuState c{};
  c.redist.pending = 1U << 27U; // PPI 27 not enabled

  EXPECT_FALSE(refill(c, kLrs).overflow); // undeliverable — no maintenance spin
  EXPECT_EQ(c.redist.pending, 1U << 27U);
  EXPECT_FALSE(lr_in_flight(c.lr[0]));
}

TEST(VgicRefill, EnablingPendingPrivateIntidMakesItDeliverable) {
  CpuState c{};
  c.redist.pending = 1U << 20U;
  ASSERT_FALSE(refill(c, kLrs).overflow);

  c.redist.isenabler0 |= 1U << 20U;
  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(c.redist.pending, 0U);
  EXPECT_EQ(lr_vintid(c.lr[0]), 20U);
}

TEST(VgicRefill, GroupZeroConfigurationStillDelivers) {
  // A secure-convention guest programs its interrupts as Group 0
  // (Zephyr writes IGROUPR0 = 0). The enable bit is the single
  // delivery gate — the injected LR is Group 1 either way.
  CpuState c{};
  c.redist.igroupr0 = 0;
  c.redist.isenabler0 |= 1U << 27U;
  c.redist.pending = 1U << 27U;

  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(c.redist.pending, 0U);
  EXPECT_EQ(lr_vintid(c.lr[0]), 27U);
  EXPECT_NE(c.lr[0] & kLrGroup1, 0U);
}

TEST(VgicRefill, PriorityOrderThenIntidOrder) {
  CpuState c{};
  c.redist.isenabler0 = ~0U;
  c.redist.prio[3]    = 0x40;
  c.redist.prio[9]    = 0x20; // highest priority (lowest value)
  c.redist.prio[12]   = 0x40;
  c.redist.pending    = (1U << 3U) | (1U << 9U) | (1U << 12U);

  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(lr_vintid(c.lr[0]), 9U);
  EXPECT_EQ(lr_vintid(c.lr[1]), 3U); // tie: lowest INTID first
  EXPECT_EQ(lr_vintid(c.lr[2]), 12U);
}

TEST(VgicRefill, InFlightDuplicateStaysPendingAndArmsEoiMaintenance) {
  CpuState c{};
  c.redist.pending = 1U << 0U;
  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(lr_vintid(c.lr[0]), 0U);
  EXPECT_EQ(c.lr[0] & kLrEoi, 0U); // nothing queued behind it yet

  // Second edge while the first is still in flight stays queued without
  // underflow maintenance, and arms EOI maintenance on the LR holding
  // the first — its deactivate is the exit that retries the queued one.
  c.redist.pending = 1U << 0U;
  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(c.redist.pending, 1U << 0U);
  EXPECT_FALSE(lr_in_flight(c.lr[1]));
  EXPECT_NE(c.lr[0] & kLrEoi, 0U);

  // Guest consumed the first edge → LR freed → the queued one lands.
  c.lr[0] = 0;
  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(lr_vintid(c.lr[0]), 0U);
  EXPECT_EQ(c.redist.pending, 0U);
}

// A virtual timer re-asserting while its injected copy is active must not drop: EL2 masked CNTV, free LRs bring
// no underflow and a compute-bound guest no wfi, so the armed EOI maintenance is the only way back.
TEST(VgicRefill, ReassertedTimerSurvivesAnActiveInFlightCopy) {
  constexpr std::uint32_t kTimer = 27;
  CpuState                c{};
  c.redist.isenabler0 |= 1U << kTimer;
  c.redist.pending = 1U << kTimer;
  ASSERT_FALSE(refill(c, kLrs).overflow);
  ASSERT_EQ(lr_vintid(c.lr[0]), kTimer);

  c.lr[0] = (c.lr[0] & ~kLrStateMask) | kLrStateActive; // guest acknowledged it

  c.redist.pending = 1U << kTimer; // CNTV asserted again inside the handler
  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(c.redist.pending, 1U << kTimer);
  EXPECT_NE(c.lr[0] & kLrEoi, 0U);

  // Deactivate → EISR bit 0 → harvest frees the slot → the copy lands.
  c.lr[0] &= ~kLrStateMask;
  const EoiHarvest harvest = harvest_eois(c, 1U, kLrs);
  EXPECT_EQ(harvest.sourced.size(), 0U); // private INTID: no device EoI to settle
  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(lr_vintid(c.lr[0]), kTimer);
  EXPECT_EQ(c.redist.pending, 0U);
}

TEST(VgicRefill, DistinctIntidTakesAFreeLrWithoutArmingMaintenance) {
  CpuState c{};
  c.redist.pending = 1U << 5U;
  ASSERT_FALSE(refill(c, kLrs).overflow);
  ASSERT_EQ(lr_vintid(c.lr[0]), 5U);

  c.redist.pending = 1U << 9U; // different INTID — a free LR takes it
  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(lr_vintid(c.lr[1]), 9U);
  EXPECT_EQ(c.lr[0] & kLrEoi, 0U);
  EXPECT_EQ(c.lr[1] & kLrEoi, 0U);
}

// What ends a wfi: a vIRQ the guest would take, wherever it waits. An active copy alone is not one.
TEST(VgicRefill, SignalsWhileAnEnabledIntidIsPendingInAnLrOrBehindOne) {
  constexpr std::uint32_t kTimer = 27;
  CpuState                c{};
  c.redist.pending = 1U << kTimer;
  EXPECT_FALSE(refill(c, kLrs).signals); // disabled

  c.redist.isenabler0 |= 1U << kTimer;
  EXPECT_TRUE(refill(c, kLrs).signals); // moved into an LR
  EXPECT_TRUE(refill(c, kLrs).signals); // still pending there

  c.lr[0] = (c.lr[0] & ~kLrStateMask) | kLrStateActive;
  EXPECT_FALSE(refill(c, kLrs).signals);

  c.redist.pending = 1U << kTimer; // re-asserted behind the active copy
  EXPECT_TRUE(refill(c, kLrs).signals);

  c.redist.isenabler0   = ~0U;
  c.redist.pending      = 0x3F; // more than the free LRs hold
  const auto overflowed = refill(c, kLrs);
  EXPECT_TRUE(overflowed.overflow);
  EXPECT_TRUE(overflowed.signals);
}

TEST(VgicRefill, LrExhaustionRequestsMaintenance) {
  CpuState c{};
  c.redist.isenabler0 = ~0U;
  c.redist.pending    = 0x3F; // 6 pending, 4 LRs

  EXPECT_TRUE(refill(c, kLrs).overflow);
  for (std::size_t i = 0; i < kLrs; ++i) {
    EXPECT_TRUE(lr_in_flight(c.lr[i]));
  }
  EXPECT_EQ(c.redist.pending, 0x30U); // INTIDs 4 and 5 still queued
}

// The guest masks an interrupt expecting not to see it, wherever EL2 has already put it.
TEST(VgicRefill, DisablingTakesBackWhatTheGuestHasNotAcknowledged) {
  constexpr std::uint32_t kTimer = 27;
  CpuState                c{};
  c.redist.isenabler0 |= 1U << kTimer;
  c.redist.pending = 1U << kTimer;
  ASSERT_FALSE(refill(c, kLrs).overflow);
  ASSERT_EQ(lr_vintid(c.lr[0]), kTimer);

  c.redist.isenabler0 &= ~(1U << kTimer);
  EXPECT_FALSE(refill(c, kLrs).signals); // nothing left to end a wfi
  EXPECT_FALSE(lr_in_flight(c.lr[0]));
  EXPECT_EQ(c.redist.pending, 1U << kTimer);

  c.redist.isenabler0 |= 1U << kTimer;
  EXPECT_TRUE(refill(c, kLrs).signals);
  EXPECT_EQ(lr_vintid(c.lr[0]), kTimer);
}

TEST(VgicRefill, DisablingLeavesAnAcknowledgedInterruptToItsEoi) {
  CpuState c{};
  c.redist.isenabler0 = 1U << 27U;
  c.lr[0]             = (make_lr(27, 0x80) & ~kLrStateMask) | kLrStateActive;
  const auto active   = c.lr[0];

  c.redist.isenabler0 = 0;
  EXPECT_FALSE(refill(c, kLrs).signals);
  EXPECT_EQ(c.lr[0], active);
  EXPECT_EQ(c.redist.pending, 0U);
}

TEST(VgicSpiRefill, DisablingTakesBackTheSourceToo) {
  CpuState  c{};
  DistState d{};
  d.spi_enabled   = 1U << 5U; // INTID 37
  d.spi_pending   = 1U << 5U;
  d.spi_source[5] = 106;
  ASSERT_FALSE(refill(c, d, kLrs, 0, 1).overflow);
  ASSERT_EQ(c.lr_source[0], 106U);

  d.spi_enabled = 0;
  EXPECT_FALSE(refill(c, d, kLrs, 0, 1).signals);
  EXPECT_FALSE(lr_in_flight(c.lr[0]));
  EXPECT_EQ(c.lr_source[0], 0U);
  EXPECT_EQ(d.spi_pending, 1U << 5U);
  EXPECT_EQ(d.spi_source[5], 106U) << "only its EOI re-arms the device's line";
}

TEST(VgicSpiRefill, DeliversRoutedEnabledSpi) {
  CpuState  c{};
  DistState d{};
  d.spi_enabled = 1U << 1U; // INTID 33
  d.spi_pending = 1U << 1U;
  d.spi_prio[1] = 0x40;

  EXPECT_FALSE(refill(c, d, kLrs, 0, 2).overflow);
  EXPECT_EQ(d.spi_pending, 0U);
  EXPECT_EQ(lr_vintid(c.lr[0]), 33U);
  EXPECT_EQ((c.lr[0] >> kLrPriorityShift) & 0xFFU, 0x40U);
}

TEST(VgicSpiRefill, RouteGatesTheTakingVcpu) {
  CpuState  c{};
  DistState d{};
  d.spi_enabled  = 1U << 1U;
  d.spi_pending  = 1U << 1U;
  d.spi_route[1] = 1; // IROUTER(33) → vCPU 1

  // vCPU 0 must not take it — and must not spin maintenance on it.
  EXPECT_FALSE(refill(c, d, kLrs, 0, 2).overflow);
  EXPECT_EQ(d.spi_pending, 1U << 1U);
  EXPECT_FALSE(lr_in_flight(c.lr[0]));

  EXPECT_FALSE(refill(c, d, kLrs, 1, 2).overflow);
  EXPECT_EQ(lr_vintid(c.lr[0]), 33U);
}

TEST(VgicSpiRefill, ReroutingPendingSpiChangesItsDeliverableTarget) {
  CpuState  target{};
  DistState dist{};
  dist.spi_enabled = 1U << 8U; // INTID 40
  dist.spi_pending = 1U << 8U;

  EXPECT_NE(spi_deliverable(dist, 0, 2), 0U);
  EXPECT_EQ(spi_deliverable(dist, 1, 2), 0U);

  dist.spi_route[8] = 1;
  EXPECT_EQ(spi_deliverable(dist, 0, 2), 0U);
  EXPECT_NE(spi_deliverable(dist, 1, 2), 0U);
  EXPECT_FALSE(refill(target, dist, kLrs, 1, 2).overflow);
  EXPECT_EQ(lr_vintid(target.lr[0]), 40U);
}

TEST(VgicSpiRefill, DisabledSpiStaysPending) {
  CpuState  c{};
  DistState d{};
  d.spi_pending = 1U << 1U;

  EXPECT_FALSE(refill(c, d, kLrs, 0, 1).overflow);
  EXPECT_EQ(d.spi_pending, 1U << 1U);
  EXPECT_FALSE(lr_in_flight(c.lr[0]));
}

TEST(VgicSpiRefill, InFlightDuplicateArmsEoiMaintenance) {
  CpuState  c{};
  DistState d{};
  d.spi_enabled = 1U << 1U; // INTID 33
  d.spi_pending = 1U << 1U;
  ASSERT_FALSE(refill(c, d, kLrs, 0, 1).overflow);
  ASSERT_EQ(lr_vintid(c.lr[0]), 33U);
  EXPECT_EQ(c.lr[0] & kLrEoi, 0U); // untracked SPI: nothing to re-arm

  d.spi_pending = 1U << 1U; // re-asserted before the guest retired it
  EXPECT_FALSE(refill(c, d, kLrs, 0, 1).overflow);
  EXPECT_EQ(d.spi_pending, 1U << 1U);
  EXPECT_NE(c.lr[0] & kLrEoi, 0U);
}

TEST(VgicSpiRefill, PrioritiesInterleaveWithPrivate) {
  CpuState  c{};
  DistState d{};
  c.redist.isenabler0 = ~0U;
  c.redist.prio[27]   = 0x80;
  c.redist.pending    = 1U << 27U;
  d.spi_enabled       = 1U << 1U;
  d.spi_pending       = 1U << 1U;
  d.spi_prio[1]       = 0x20; // SPI 33 outranks PPI 27

  EXPECT_FALSE(refill(c, d, kLrs, 0, 1).overflow);
  EXPECT_EQ(lr_vintid(c.lr[0]), 33U);
  EXPECT_EQ(lr_vintid(c.lr[1]), 27U);
}

TEST(VgicSpiRefill, MovesTheSourceIntoAnEoiMaintenanceLr) {
  CpuState  c{};
  DistState d{};
  d.spi_enabled   = 1U << 5U;
  d.spi_pending   = 1U << 5U;
  d.spi_source[5] = 106;

  EXPECT_FALSE(refill(c, d, kLrs, 0, 1).overflow);
  EXPECT_EQ(lr_vintid(c.lr[0]), 37U);
  EXPECT_NE(c.lr[0] & kLrEoi, 0U);
  EXPECT_EQ(c.lr_source[0], 106U);
  EXPECT_EQ(d.spi_source[5], 0U) << "the source moves with the interrupt";
}

// ---------------------------------------------------------------------------
// EoI harvest
// ---------------------------------------------------------------------------

namespace {

// A resident vCPU with `count` in-flight LRs, each with a physical interrupt behind it.
auto make_tracked_cpu(std::size_t count) -> CpuState {
  CpuState c{};
  for (std::size_t i = 0; i < count; ++i) {
    const auto intid = static_cast<std::uint32_t>(kNumPrivate + i);
    c.lr[i]          = make_lr(intid, 0x40, true);
    c.lr_source[i]   = 100U + intid;
  }
  return c;
}

} // namespace

TEST(VgicHarvestEois, HarvestsOnlyTheEisrMarkedSlots) {
  CpuState   c       = make_tracked_cpu(kLrs);
  const auto harvest = harvest_eois(c, 0b0101U, kLrs);

  ASSERT_EQ(harvest.sourced.size(), 2);
  EXPECT_EQ(harvest.sourced.span()[0].virtual_intid, kNumPrivate);
  EXPECT_EQ(harvest.sourced.span()[1].virtual_intid, kNumPrivate + 2);
  EXPECT_EQ(harvest.cleared, 0b0101U);

  // Marked slots are emptied in the shadow and their sources consumed;
  // the untouched slots keep both.
  EXPECT_EQ(c.lr[0], 0U);
  EXPECT_EQ(c.lr[2], 0U);
  EXPECT_EQ(c.lr_source[0], 0U);
  EXPECT_EQ(c.lr_source[2], 0U);
  EXPECT_TRUE(lr_in_flight(c.lr[1]));
  EXPECT_NE(c.lr_source[1], 0U);
  EXPECT_TRUE(lr_in_flight(c.lr[3]));
  EXPECT_NE(c.lr_source[3], 0U);
}

TEST(VgicHarvestEois, UntrackedSlotIsClearedWithoutASource) {
  CpuState c     = make_tracked_cpu(2);
  c.lr_source[1] = 0; // an untracked (guest-only) interrupt

  const auto harvest = harvest_eois(c, 0b11U, kLrs);
  ASSERT_EQ(harvest.sourced.size(), 1);
  EXPECT_EQ(harvest.sourced.span()[0].virtual_intid, kNumPrivate);
  EXPECT_EQ(harvest.cleared, 0b11U); // both slots freed regardless
  EXPECT_EQ(c.lr[1], 0U);
}

TEST(VgicHarvestEois, IdleEisrLeavesTheShadowUntouched) {
  CpuState   c       = make_tracked_cpu(kLrs);
  const auto before  = c;
  const auto harvest = harvest_eois(c, 0U, kLrs);

  EXPECT_EQ(harvest.sourced.size(), 0);
  EXPECT_EQ(harvest.cleared, 0U);
  EXPECT_EQ(c.lr, before.lr);
  EXPECT_NE(c.lr_source[0], 0U);
}

TEST(VgicHarvestEois, IgnoresBitsBeyondTheImplementedLrCount) {
  CpuState c = make_tracked_cpu(kMaxLrs);
  // EISR bits for slots the implementation does not have must not
  // consume the shadow entries sitting at those indices.
  const auto harvest = harvest_eois(c, ~0ULL, kLrs);

  EXPECT_EQ(harvest.sourced.size(), kLrs);
  EXPECT_EQ(harvest.cleared, (1ULL << kLrs) - 1U);
  EXPECT_TRUE(lr_in_flight(c.lr[kLrs]));
  EXPECT_NE(c.lr_source[kLrs], 0U);
}

TEST(VgicHarvestEois, LrCountIsClampedToTheShadowSize) {
  CpuState   c       = make_tracked_cpu(kMaxLrs);
  const auto harvest = harvest_eois(c, ~0ULL, kMaxLrs + 8);

  EXPECT_EQ(harvest.sourced.size(), kMaxLrs);
  EXPECT_EQ(harvest.cleared, (1ULL << kMaxLrs) - 1U);
}

TEST(VgicHarvestEois, HarvestedSlotIsReusableByTheNextRefill) {
  CpuState  c{};
  DistState d{};
  d.spi_enabled   = 1U << 5U;
  d.spi_pending   = 1U << 5U;
  d.spi_source[5] = 106;
  ASSERT_FALSE(refill(c, d, kLrs, 0, 1).overflow);
  ASSERT_EQ(lr_vintid(c.lr[0]), 37U);

  const auto harvest = harvest_eois(c, 0b1U, kLrs);
  ASSERT_EQ(harvest.sourced.size(), 1);
  EXPECT_EQ(harvest.sourced.span()[0].physical_intid, 106U);

  // The freed slot takes the next candidate.
  d.spi_pending = 1U << 5U;
  EXPECT_FALSE(refill(c, d, kLrs, 0, 1).overflow);
  EXPECT_EQ(lr_vintid(c.lr[0]), 37U);
  EXPECT_EQ(c.lr_source[0], 0U); // already consumed by the harvest
}

TEST(VgicPend, RepeatedPrivatePostsDeliverOnce) {
  CpuState   c{};
  int        asked = 0;
  const auto post  = [&] {
    const WriteResult pend = pend_private(c.redist, 0); // SGI 0: the IVC doorbell
    EXPECT_TRUE(pend);
    asked += pend.delivery ? 1 : 0;
  };
  for (int i = 0; i < 1000; ++i) {
    post();
  }
  EXPECT_EQ(asked, 1); // a flood is one pending bit, and one request to the owning core
  EXPECT_FALSE(refill(c, kLrs).overflow);
  EXPECT_EQ(lr_vintid(c.lr[0]), 0U);
  EXPECT_FALSE(lr_in_flight(c.lr[1]));

  // The bit left for a list register, so the next post pends anew behind the copy the guest still holds.
  post();
  post();
  EXPECT_EQ(asked, 2);
}

TEST(VgicPend, PendRejectsTheOtherBand) {
  RedistState r{};
  DistState   d{};
  EXPECT_FALSE(pend_private(r, kNumPrivate));
  EXPECT_FALSE(pend_spi(d, kNumPrivate - 1));
  EXPECT_FALSE(pend_spi(d, kMaxIntid));
  EXPECT_EQ(r.pending | d.spi_pending, 0U);
}

TEST(VgicPend, AnSpiGoesWhereItsRouteSaysNow) {
  DistState d{};
  d.spi_route[1] = 1;
  d.spi_route[2] = 5; // beyond the VM's vCPUs: clamps to vCPU 0
  EXPECT_TRUE(pend_spi(d, kNumPrivate + 1).delivery);
  EXPECT_TRUE(pend_spi(d, kNumPrivate + 2).delivery);
  EXPECT_EQ(spi_target(d, kNumPrivate + 1, 2), 1U);
  EXPECT_EQ(spi_target(d, kNumPrivate + 2, 2), 0U);
  EXPECT_EQ(d.spi_pending, 0b110U);
}

// ---------------------------------------------------------------------------
// A vCPU going off
// ---------------------------------------------------------------------------

TEST(VgicReturnSpis, AnUntakenSpiGoesBackWithItsSource) {
  CpuState  c{};
  DistState d{};
  d.spi_enabled   = 1U << 5U;
  d.spi_pending   = 1U << 5U;
  d.spi_source[5] = 106;
  ASSERT_FALSE(refill(c, d, kLrs, 0, 2).overflow);
  ASSERT_EQ(d.spi_pending, 0U);

  EXPECT_TRUE(return_spis(c, d));
  EXPECT_EQ(d.spi_pending, 1U << 5U);
  EXPECT_EQ(d.spi_source[5], 106U);
  EXPECT_FALSE(lr_in_flight(c.lr[0]));

  d.spi_route[5] = 1;
  CpuState sibling{};
  EXPECT_FALSE(refill(sibling, d, kLrs, 1, 2).overflow);
  EXPECT_EQ(lr_vintid(sibling.lr[0]), 37U);
  EXPECT_EQ(sibling.lr_source[0], 106U);
}

// Taken but never ended, and taken with the next one already pending: only an EOI reopens the source behind either.
TEST(VgicReturnSpis, AnAcknowledgedOneIsHandedBackToo) {
  for (const std::uint64_t state : {kLrStateActive, kLrStateActive | kLrStatePending}) {
    CpuState  c{};
    DistState d{};
    c.lr[0]        = (make_lr(37, 0) & ~kLrStateMask) | state;
    c.lr_source[0] = 106;
    EXPECT_TRUE(return_spis(c, d));
    EXPECT_EQ(d.spi_pending, 1U << 5U);
    EXPECT_EQ(d.spi_source[5], 106U);
    EXPECT_FALSE(lr_in_flight(c.lr[0]));
  }
}

TEST(VgicReturnSpis, AnUnsourcedCopyKeepsTheSourcePostedBehindIt) {
  CpuState  c{};
  DistState d{};
  c.lr[0]         = make_lr(37, 0); // EL2 made this one up; the device then posted the same INTID
  d.spi_pending   = 1U << 5U;
  d.spi_source[5] = 106;
  EXPECT_TRUE(return_spis(c, d));
  EXPECT_EQ(d.spi_source[5], 106U);
}

TEST(VgicReturnSpis, PrivateInterruptsStayWithTheVcpu) {
  CpuState  c{};
  DistState d{};
  c.lr[0] = make_lr(27, 0);
  EXPECT_FALSE(return_spis(c, d));
  EXPECT_EQ(d.spi_pending, 0U);
  EXPECT_FALSE(lr_in_flight(c.lr[0]));
  EXPECT_EQ(c.redist.pending, 1U << 27U);
}
