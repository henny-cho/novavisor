// Which vCPU a core runs next, and whose FP state it saves first.

#include "core_vcpu/fp_model.hpp"
#include "core_vcpu/sched_model.hpp"

#include <array>
#include <cstddef>
#include <gtest/gtest.h>
#include <optional>
#include <span>

namespace {

using namespace nova::fp;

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
  // The reseed guard: a slot is reseeded in kOff or kOnPending and leaves in kReady, so a door firing in
  // between cannot write over the fresh bank, however many turns have passed.
  for (const auto state : {kOff, State::kOnPending, kReady, kBlocked, State::kOffPending}) {
    EXPECT_FALSE(nova::sched::shadow_due(state, 1'000'000, 0));
  }
  EXPECT_TRUE(nova::sched::shadow_due(kRunning, 1'000'000, 0));
}

// One ownership walk: who traps, what each claim hands back to be saved,
// and what invalidation drops. The last line is the one that matters —
// saving a reseeded VCPU's registers would write a dead guest's state
// into the bank of whatever runs next.
TEST(FpModel, EveryClaimNamesTheStateToSaveFirst) {
  static_assert(
      [] {
        constexpr VcpuSlot kA = VcpuSlot::at<0>();
        constexpr VcpuSlot kB = VcpuSlot::at<1>();
        Ownership          fp;
        const bool         unowned  = fp.trap_needed(kA) && fp.trap_needed(kB); // no owner: every VCPU traps
        const bool         first    = fp.claim(kA) == std::nullopt && !fp.trap_needed(kA) && fp.trap_needed(kB);
        const bool         second   = fp.claim(kB) == kA && fp.trap_needed(kA) && !fp.trap_needed(kB);
        const bool         bounce   = fp.claim(kA) == kB && fp.claim(kB) == kA; // ownership follows preemption
        const bool         spurious = fp.claim(kB) == kB;                       // already owner: nothing to move
        fp.invalidate(kA);                                                      // not the owner: no effect
        const bool kept = !fp.trap_needed(kB);
        fp.invalidate(kB);
        return unowned && first && second && bounce && spurious && kept && fp.trap_needed(kB) &&
               fp.claim(kA) == std::nullopt;
      }(),
      "the FP register file has one owner, and every claim names the state that must be saved first");
}

TEST(SchedState, AReservedSiblingCarriesTheVmBeforeItTakesAnInterrupt) {
  EXPECT_TRUE(nova::sched::carries_vm(State::kOnPending)); // the caller's CPU_OFF claims no stop
  EXPECT_FALSE(nova::sched::started(State::kOnPending));   // its vGIC bank is reseeded before it runs
}

TEST(SchedState, OnlyAStartedVcpuTakesInterruptsAndALeavingOneCarriesNothing) {
  for (const State state : {State::kReady, State::kRunning, State::kBlocked}) {
    EXPECT_TRUE(nova::sched::started(state) && nova::sched::carries_vm(state));
  }
  for (const State state : {State::kOffPending, State::kOff}) {
    EXPECT_FALSE(nova::sched::started(state) || nova::sched::carries_vm(state));
  }
}

} // namespace
