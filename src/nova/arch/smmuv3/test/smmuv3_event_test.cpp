#include "nova/arch/smmuv3/event.hpp"

#include <cstdint>
#include <gtest/gtest.h>

namespace {

using namespace nova::arch::smmuv3;

// The words the hardware writes: type and stream ID in word 0, the
// addresses the record carries in words 2 and 3.
constexpr auto record(EventType type, std::uint32_t stream_id = 0) noexcept -> EventRecord {
  return {static_cast<std::uint64_t>(type) | (std::uint64_t{stream_id} << kEventSidShift), 0, 0, 0};
}

TEST(Smmuv3Event, DecoderKeepsZeroAddressPresenceAndRawRecord) {
  EventRecord raw    = record(EventType::kTranslationFault, 0x10);
  raw[3]             = 0x1234'5000;
  const auto decoded = decode_event(raw);

  EXPECT_TRUE(decoded.known);
  EXPECT_EQ(decoded.stream_id, 0x10);
  EXPECT_EQ(decoded.input_address, 0); // present and zero, not absent
  EXPECT_EQ(decoded.ipa, 0x1234'5000);
  EXPECT_EQ(decoded.raw, raw);
}

TEST(Smmuv3Event, DecoderAppliesEventSpecificAddressSemantics) {
  EventRecord raw = record(EventType::kSteFetch);
  raw[3]          = 0x1234'567F;
  auto decoded    = decode_event(raw);
  EXPECT_EQ(decoded.fetch_address, 0x1234'5678); // the low control bits are not address
  EXPECT_FALSE(decoded.input_address);

  raw     = record(EventType::kCdFetch);
  decoded = decode_event(raw);
  EXPECT_EQ(decoded.input_address, 0);
  EXPECT_FALSE(decoded.fetch_address);
}

TEST(Smmuv3Event, DecoderPreservesUnknownEvents) {
  const EventRecord raw{{0x55, 0x1111, 0x2222, 0x3333}};
  const auto        decoded = decode_event(raw);
  EXPECT_FALSE(decoded.known);
  EXPECT_EQ(decoded.raw, raw);
  EXPECT_EQ(static_cast<std::uint8_t>(decoded.type), 0x55);
}

} // namespace
