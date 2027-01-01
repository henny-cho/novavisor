#include "smmu/fault_model.hpp"

#include <gtest/gtest.h>

namespace {

using nova::arch::smmuv3::EventType;
using nova::smmu::judge;
using nova::smmu::Verdict;

TEST(SmmuFault, ADeviceOutOfBoundsIsItsOwnersToAnswer) {
  for (const EventType type : {EventType::kTranslationFault, EventType::kAddressSizeFault, EventType::kAccessFault,
                               EventType::kPermissionFault}) {
    EXPECT_EQ(judge(type, true), Verdict::kQuarantine);
    EXPECT_EQ(judge(type, false), Verdict::kAudit); // nobody to block or restart
  }
}

TEST(SmmuFault, AnUnreadableTableIsNoGuestsDoing) {
  for (const EventType type : {EventType::kSteFetch, EventType::kCdFetch, EventType::kWalkAbort}) {
    EXPECT_EQ(judge(type, true), Verdict::kIntegrity);
    EXPECT_EQ(judge(type, false), Verdict::kIntegrity);
  }
}

// An unassigned stream keeps an invalid entry. An assigned one has a valid entry whenever its device may run.
TEST(SmmuFault, AnInvalidEntryIsWrongOnlyWhereAVmHasTheStream) {
  EXPECT_EQ(judge(EventType::kBadSte, true), Verdict::kIntegrity);
  EXPECT_EQ(judge(EventType::kBadSte, false), Verdict::kAudit);
}

TEST(SmmuFault, WhatADeviceMightRaiseAtWillNeverStopsTheMachine) {
  constexpr auto kBadSubstreamId = static_cast<EventType>(0x08);
  for (const EventType type : {EventType::kNone, EventType::kBadStreamId, kBadSubstreamId}) {
    EXPECT_EQ(judge(type, true), Verdict::kAudit);
    EXPECT_EQ(judge(type, false), Verdict::kAudit);
  }
}

} // namespace
