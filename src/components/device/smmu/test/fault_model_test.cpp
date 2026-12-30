#include "smmu/fault_model.hpp"

#include <cstdint>
#include <gtest/gtest.h>

namespace {

using namespace nova::arch::smmuv3;

// The words the hardware writes: type and stream ID in word 0, the
// addresses the record carries in words 2 and 3.
constexpr auto record(EventType type, std::uint32_t stream_id = 0) noexcept -> EventRecord {
  return {static_cast<std::uint64_t>(type) | (std::uint64_t{stream_id} << kEventSidShift), 0, 0, 0};
}

// The address the device asked for, the one the walk was fetching, or none: never one named as the other.
TEST(SmmuFault, SaysWhereItStruck) {
  EventRecord raw        = record(EventType::kTranslationFault, 0x10);
  raw[2]                 = 0x5010'0000;
  raw[3]                 = 0x6000'0000;
  const auto translation = nova::smmu::stream_fault(decode_event(raw));
  EXPECT_EQ(translation.stream_id, 0x10);
  EXPECT_EQ(translation.type, EventType::kTranslationFault);
  EXPECT_EQ(translation.address, 0x5010'0000);

  raw    = record(EventType::kSteFetch);
  raw[2] = 0x1111;
  raw[3] = 0x1234'5678;
  EXPECT_EQ(nova::smmu::stream_fault(decode_event(raw)).address, 0x1234'5678);

  raw    = record(EventType::kBadSte);
  raw[2] = 0x1111;
  raw[3] = 0x2222;
  EXPECT_EQ(nova::smmu::stream_fault(decode_event(raw)).address, 0);
}

TEST(SmmuFault, ClassifiesOwnerIsolationEvents) {
  for (const EventType type : {EventType::kTranslationFault, EventType::kAddressSizeFault, EventType::kAccessFault,
                               EventType::kPermissionFault}) {
    EXPECT_TRUE(nova::smmu::requires_quarantine(decode_event(record(type, 0x10))));
  }
  // None of these is the guest's doing.
  for (const EventType type :
       {EventType::kBadStreamId, EventType::kSteFetch, EventType::kBadSte, EventType::kCdFetch}) {
    EXPECT_FALSE(nova::smmu::requires_quarantine(decode_event(record(type, 0x10))));
  }
}

} // namespace
