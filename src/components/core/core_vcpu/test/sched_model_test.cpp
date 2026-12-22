// Host-side tests for the pure scheduler core.

#include "core_vcpu/sched_model.hpp"

#include <array>
#include <cstddef>
#include <gtest/gtest.h>
#include <optional>
#include <span>

namespace {

using nova::VcpuSlot;
using nova::sched::in_demand;
using nova::sched::pick_next;
using nova::sched::slice_needed;
using nova::sched::State;

constexpr auto kOff     = State::kOff;
constexpr auto kReady   = State::kReady;
constexpr auto kRunning = State::kRunning;
constexpr auto kBlocked = State::kBlocked;

template <std::size_t Raw>
constexpr VcpuSlot kVcpu = VcpuSlot::at<Raw>();

TEST(SchedModel, PickScansRingOrderFromCurrent) {
  const std::array s{kReady, kRunning, kReady, kReady};
  EXPECT_EQ(pick_next(s, kVcpu<1>), kVcpu<2>); // first ready after current
  EXPECT_EQ(pick_next(s, kVcpu<3>), kVcpu<0>); // wraps around
}

TEST(SchedModel, PickSkipsOffAndBlocked) {
  const std::array s{kRunning, kOff, kBlocked, kReady};
  EXPECT_EQ(pick_next(s, kVcpu<0>), kVcpu<3>);
}

TEST(SchedModel, ACoreIsInDemandWhileAnyVcpuRunsOrWaitsToRun) {
  EXPECT_TRUE(in_demand(std::array{kOff, kRunning}));
  EXPECT_TRUE(in_demand(std::array{kOff, kReady})); // the resident just retired; its successor waits for the exit
  EXPECT_FALSE(in_demand(std::array{kOff, kBlocked}));
}

TEST(SchedModel, PickConsidersCurrentLast) {
  // The current VCPU may have been woken while scheduling out (idle):
  // it is picked only when nothing else is ready.
  const std::array s{kReady, kOff, kOff, kOff};
  EXPECT_EQ(pick_next(s, kVcpu<0>), kVcpu<0>);

  const std::array two{kReady, kReady, kOff, kOff};
  EXPECT_EQ(pick_next(two, kVcpu<0>), kVcpu<1>); // the other one wins
}

TEST(SchedModel, PickFindsNothingWhenNothingRunnable) {
  const std::array s{kBlocked, kOff, kBlocked, kOff};
  EXPECT_EQ(pick_next(s, kVcpu<0>), std::nullopt);
}

TEST(SchedModel, IdleCoreScansFromTheTop) {
  const std::array s{kReady, kOff, kReady, kOff};
  EXPECT_EQ(pick_next(s, std::nullopt), kVcpu<0>);
}

TEST(SchedModel, EmptyRingPicksNothing) {
  EXPECT_EQ(pick_next(std::span<const State>{}, std::nullopt), std::nullopt);
  EXPECT_EQ(pick_next(std::span<const State>{}, kVcpu<0>), std::nullopt);
}

TEST(SchedModel, SwitchIntentOnlyRises) {
  using nova::sched::raise;
  using nova::sched::SwitchIntent;
  EXPECT_EQ(raise(SwitchIntent::kNone, SwitchIntent::kYield), SwitchIntent::kYield);
  EXPECT_EQ(raise(SwitchIntent::kYield, SwitchIntent::kScheduleOut), SwitchIntent::kScheduleOut);
  // A later, weaker request inside the same exit cannot undo a stronger one.
  EXPECT_EQ(raise(SwitchIntent::kScheduleOut, SwitchIntent::kYield), SwitchIntent::kScheduleOut);
  EXPECT_EQ(raise(SwitchIntent::kYield, SwitchIntent::kNone), SwitchIntent::kYield);
}

TEST(SchedModel, SliceNeededOnlyWithReadyCompetitor) {
  const std::array contended{kRunning, kReady};
  const std::array alone{kRunning, kBlocked, kOff, kOff};
  EXPECT_TRUE(slice_needed(contended));
  EXPECT_FALSE(slice_needed(alone));
}

TEST(SchedModel, ShadowDueOncePerPublishedTurn) {
  EXPECT_TRUE(nova::sched::shadow_due(kRunning, 700, 0));    // never taken
  EXPECT_FALSE(nova::sched::shadow_due(kRunning, 700, 700)); // already this turn
  EXPECT_TRUE(nova::sched::shadow_due(kRunning, 720, 700));  // the next one
}

TEST(SchedModel, ShadowNotDueBeforeTheFirstTurn) {
  // Nothing is reading yet, so no door pays for a refresh.
  EXPECT_FALSE(nova::sched::shadow_due(kRunning, 0, 0));
}

TEST(SchedModel, ShadowNeverDueOffARunningGuest) {
  // The reseed guard: every path that reseeds a slot demands kOff and
  // leaves kReady, so a fresh bank cannot be written over by a door
  // firing between the two — however many turns have passed.
  for (const auto state : {kOff, kReady, kBlocked}) {
    EXPECT_FALSE(nova::sched::shadow_due(state, 1'000'000, 0));
  }
  EXPECT_TRUE(nova::sched::shadow_due(kRunning, 1'000'000, 0));
}

} // namespace
