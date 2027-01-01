#pragma once

// SMMUv3 event records: the type, the stream and the addresses the hardware wrote.

#include <array>
#include <cstdint>
#include <optional>

namespace nova::arch::smmuv3 {

enum class EventType : std::uint8_t {
  kNone             = 0x00,
  kBadStreamId      = 0x02,
  kSteFetch         = 0x03,
  kBadSte           = 0x04,
  kCdFetch          = 0x09,
  kWalkAbort        = 0x0B,
  kTranslationFault = 0x10,
  kAddressSizeFault = 0x11,
  kAccessFault      = 0x12,
  kPermissionFault  = 0x13,
};

using EventRecord = std::array<std::uint64_t, 4>;

inline constexpr std::uint64_t kEventTypeMask  = 0xFF;
inline constexpr std::uint64_t kEventSidShift  = 32;
inline constexpr std::uint64_t kEventIpaMask   = 0x000F'FFFF'FFFF'F000ULL;
inline constexpr std::uint64_t kEventFetchMask = 0x000F'FFFF'FFFF'FFF8ULL;

[[nodiscard]] constexpr auto event_type(const EventRecord& event) noexcept -> EventType {
  return static_cast<EventType>(event[0] & kEventTypeMask);
}

[[nodiscard]] constexpr auto event_stream_id(const EventRecord& event) noexcept -> std::uint32_t {
  return static_cast<std::uint32_t>(event[0] >> kEventSidShift);
}

// The addresses are there when the event type carries them, zero included.
struct DecodedEvent {
  EventRecord                  raw{};
  EventType                    type      = EventType::kNone;
  std::uint32_t                stream_id = 0;
  bool                         known     = false;
  std::optional<std::uint64_t> input_address{};
  std::optional<std::uint64_t> ipa{};
  std::optional<std::uint64_t> fetch_address{};
};

[[nodiscard]] constexpr auto decode_event(const EventRecord& raw) noexcept -> DecodedEvent {
  DecodedEvent decoded{.raw = raw, .type = event_type(raw), .stream_id = event_stream_id(raw)};
  switch (decoded.type) {
  case EventType::kNone:
  case EventType::kBadStreamId:
  case EventType::kBadSte:
    decoded.known = true;
    break;
  case EventType::kSteFetch:
    decoded.known         = true;
    decoded.fetch_address = raw[3] & kEventFetchMask;
    break;
  case EventType::kCdFetch:
    decoded.known         = true;
    decoded.input_address = raw[2];
    break;
  case EventType::kWalkAbort:
    decoded.known         = true;
    decoded.input_address = raw[2];
    decoded.fetch_address = raw[3] & kEventFetchMask;
    break;
  case EventType::kTranslationFault:
  case EventType::kAddressSizeFault:
  case EventType::kAccessFault:
  case EventType::kPermissionFault:
    decoded.known         = true;
    decoded.input_address = raw[2];
    decoded.ipa           = raw[3] & kEventIpaMask;
    break;
  }
  return decoded;
}

} // namespace nova::arch::smmuv3
