#include "nova/arch/smmuv3/command.hpp"
#include "nova/arch/smmuv3/event.hpp"
#include "nova/arch/smmuv3/regs.hpp"
#include "nova/arch/smmuv3/ste.hpp"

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

// The exact words the runtime pushes into the command queue. The SMMU
// reads them out of memory with no acknowledgement per command, so a
// misplaced operand field is a silently ignored invalidation — stale
// translations for a VM that has already been torn down.
TEST(Smmuv3Command, CarriesItsOpcodeAndItsOperandWhereTheSmmuReadsThem) {
  static_assert(make_cfgi_ste(0x1234) == CommandEntry{0x0000'1234'0000'0003, 1}); // leaf: this STE, not a range
  static_assert(make_tlbi_s12_vmall(0x4567) == CommandEntry{0x0000'4567'0000'0028, 0});
  static_assert(make_tlbi_nsnh_all() == CommandEntry{0x30, 0});
  static_assert(make_command_sync() ==
                CommandEntry{0x0FC0'0046, 0}); // no completion interrupt: the consumer index says it
}

// A record as the device writes it, in literal words: pinned against the architecture, not the decoder's
// constants, since a moved shift would decode self-consistently and name an innocent VM's stream.
TEST(Smmuv3Event, NamesTheStreamAndTheIpaFromTheArchitecturesWords) {
  constexpr DecodedEvent fault =
      decode_event(EventRecord{0x0000'0025'0000'0710ULL, 0, 0x1234'5678'9ABC'DEF0ULL, 0x00FA'BCDE'F123'4FFFULL});
  constexpr DecodedEvent wide = decode_event(EventRecord{0xFFFF'FFFF'0000'0002ULL, 0, 0, 0});
  static_assert(fault.type == EventType::kTranslationFault); // bits 7:0, nothing above them
  static_assert(fault.stream_id == 0x25U);                   // bits 63:32
  static_assert(wide.stream_id == 0xFFFF'FFFFU);             // the whole StreamID, no bit lost
  static_assert(wide.type == EventType::kBadStreamId);
  static_assert(fault.input_address == 0x1234'5678'9ABC'DEF0ULL); // word 2, whole
  static_assert(fault.ipa == 0x000A'BCDE'F123'4000ULL);           // word 3, bits 51:12
  static_assert(!fault.fetch_address);
}

// Which word carries an address, and how much of it, is per event type: an STE fetch reports where the walk
// went with the low control bits dropped, a CD fetch the address the device asked for, whole.
TEST(Smmuv3Event, AFetchFailureReportsItsAddressAtItsOwnWidth) {
  constexpr DecodedEvent ste = decode_event(EventRecord{0x0000'0025'0000'0003ULL, 0, 0, 0x00FA'BCDE'F123'4FFFULL});
  constexpr DecodedEvent cd  = decode_event(EventRecord{0x0000'0025'0000'0009ULL, 0, 0x0000'0000'DEAD'BEEFULL, 0});
  static_assert(ste.type == EventType::kSteFetch);
  static_assert(ste.fetch_address == 0x000A'BCDE'F123'4FF8ULL); // word 3, bits 51:3
  static_assert(!ste.input_address);
  static_assert(!ste.ipa);
  static_assert(cd.type == EventType::kCdFetch);
  static_assert(cd.input_address == 0xDEAD'BEEFULL); // word 2, whole
  static_assert(!cd.fetch_address);
  static_assert(!cd.ipa);

  // A walk that met an external abort carries both: what the device asked for and the table entry out of reach.
  constexpr DecodedEvent walk =
      decode_event(EventRecord{0x0000'0025'0000'000BULL, 0, 0x0000'0000'DEAD'BEEFULL, 0x00FA'BCDE'F123'4FFFULL});
  static_assert(walk.type == EventType::kWalkAbort);
  static_assert(walk.input_address == 0xDEAD'BEEFULL);
  static_assert(walk.fetch_address == 0x000A'BCDE'F123'4FF8ULL);
  static_assert(!walk.ipa);
}

// The entry a configured stream gets, decoded field by field. The geometry fields are the load-bearing
// ones: they come from the Stage 2 definition and must survive the shifts.
TEST(Smmuv3Ste, AConfiguredStreamWalksItsVmsStage2WithTheCpusGeometry) {
  constexpr std::uint64_t    root    = 0x0000'0000'1234'5000;
  constexpr std::uint16_t    vmid    = 0x1234;
  constexpr StreamTableEntry ste_out = make_stage2_ste({.vmid = vmid, .root_pa = root});
  constexpr std::uint64_t    cfg     = ste_out[2];
  static_assert(ste_out[0] == 0xDULL); // V = 1, Config = 0b110 (Stage 2 only)
  static_assert((cfg & ste::kVmidMask) == vmid);
  static_assert(((cfg >> ste::kT0szShift) & 0x3FULL) == ste::kT0sz);
  static_assert(((cfg >> ste::kSl0Shift) & 0x3ULL) == ste::kSl0);
  static_assert(((cfg >> ste::kIrgn0Shift) & 0x3ULL) == ste::kWriteBack);
  static_assert(((cfg >> ste::kOrgn0Shift) & 0x3ULL) == ste::kWriteBack);
  static_assert(((cfg >> ste::kSh0Shift) & 0x3ULL) == ste::kInnerShareable);
  static_assert(((cfg >> ste::kTg0Shift) & 0x3ULL) == ste::kGranule4k);
  static_assert(((cfg >> ste::kPsShift) & 0x7ULL) == ste::kPhysicalSize);
  static_assert((cfg & ste::kAa64) != 0U);
  static_assert((cfg & ste::kProtectedTableWalk) != 0U); // a device walk may not reach hypervisor memory
  static_assert((cfg & ste::kRecordFault) != 0U);        // a refused transaction leaves a record behind
  static_assert(ste_out[3] == root);
  // Nothing for a stage 1 context descriptor, and the rest of the entry is reserved.
  static_assert(ste_out[1] == 0U);
  static_assert(ste_out[4] == 0U);
  static_assert(ste_out[5] == 0U);
  static_assert(ste_out[6] == 0U);
  static_assert(ste_out[7] == 0U);
}

TEST(Smmuv3Ste, TheAbortEntryTranslatesNothing) {
  static_assert(make_abort_ste()[0] == ste::kValid); // valid with Config = 0: every transaction refused
}

// A base register carries the address, the walk hint and (for a queue) the size in one word. A misplaced
// field points the device at memory nobody wrote while every capability check passes, so words are pinned.
TEST(Smmuv3Regs, ABaseRegisterCarriesAddressHintAndSizeInOneWord) {
  static_assert(stream_table_base(0x4000'0000) == 0x4000'0000'4000'0000); // address, plus read-allocate at bit 62
  static_assert(queue_base(0x4000'1000, 4) == 0x4000'0000'4000'1004);     // and log2 entries in the low bits
  static_assert(queue_base(0x4000'2000, 4) == 0x4000'0000'4000'2004);
  static_assert(stream_table_config(5) == 5); // linear table: LOG2SIZE is the whole word
}

} // namespace
