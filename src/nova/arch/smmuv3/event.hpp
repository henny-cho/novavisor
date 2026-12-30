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

// A record as the device writes it, in literal words: pinned against the architecture, not the decoder's
// constants, since a moved shift would decode self-consistently and name an innocent VM's stream.
static_assert(
    [] {
      const DecodedEvent fault =
          decode_event(EventRecord{0x0000'0025'0000'0710ULL, 0, 0x1234'5678'9ABC'DEF0ULL, 0x00FA'BCDE'F123'4FFFULL});
      const DecodedEvent wide = decode_event(EventRecord{0xFFFF'FFFF'0000'0002ULL, 0, 0, 0});
      return fault.type == EventType::kTranslationFault &&      // bits 7:0, nothing above them
             fault.stream_id == 0x25U &&                        // bits 63:32
             wide.stream_id == 0xFFFF'FFFFU &&                  // the whole StreamID, no bit lost
             wide.type == EventType::kBadStreamId &&            //
             fault.input_address == 0x1234'5678'9ABC'DEF0ULL && // word 2, whole
             fault.ipa == 0x000A'BCDE'F123'4000ULL &&           // word 3, bits 51:12
             !fault.fetch_address;
    }(),
    "a fault names the StreamID and the IPA from the words and widths the architecture puts them in");

// Which word carries an address, and how much of it, is per event type: an STE fetch reports where the walk
// went with the low control bits dropped, a CD fetch the address the device asked for, whole.
static_assert(
    [] {
      const DecodedEvent ste = decode_event(EventRecord{0x0000'0025'0000'0003ULL, 0, 0, 0x00FA'BCDE'F123'4FFFULL});
      const DecodedEvent cd  = decode_event(EventRecord{0x0000'0025'0000'0009ULL, 0, 0x0000'0000'DEAD'BEEFULL, 0});
      return ste.type == EventType::kSteFetch && ste.fetch_address == 0x000A'BCDE'F123'4FF8ULL && // word 3, bits 51:3
             !ste.input_address && !ste.ipa &&                                                    //
             cd.type == EventType::kCdFetch && cd.input_address == 0xDEAD'BEEFULL &&              // word 2, whole
             !cd.fetch_address && !cd.ipa;
    }(),
    "each fetch failure reports its address from the word and with the width its event type gives it");

} // namespace nova::arch::smmuv3
