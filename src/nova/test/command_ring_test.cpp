// The command ring's consumer against the host's producer, under real thread concurrency: an accepted command
// arrives exactly once and in order, a refused one is told so, and a producer off the protocol is not obeyed.

#include "nova/command.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <thread>
#include <vector>

namespace {

using nova::command::Page;
using nova::command::Record;
using nova::command::Ring;

// Any drain period: it only has to survive format().
constexpr std::uint32_t kPeriodUs = 10'000;

// The host's producer (the Python one mirrors it); EL2 only drains.
[[nodiscard]] auto push(void* base, Record command) -> bool {
  auto* const page    = static_cast<char*>(base);
  auto&       widx    = *reinterpret_cast<std::uint64_t*>(page + NOVA_CMD_WIDX_OFF);
  auto&       ridx    = *reinterpret_cast<std::uint64_t*>(page + NOVA_CMD_RIDX_OFF);
  auto* const records = reinterpret_cast<Record*>(page + NOVA_CMD_RECORDS_OFF);

  const std::uint64_t write = std::atomic_ref{widx}.load(std::memory_order_relaxed);
  if (write - std::atomic_ref{ridx}.load(std::memory_order_acquire) >= NOVA_CMD_SLOTS) {
    return false;
  }
  records[write % NOVA_CMD_SLOTS] = command;
  std::atomic_ref{widx}.store(write + 1, std::memory_order_release);
  return true;
}

// One page, formatted and published, with both indices reachable by address the way a broken producer writes them.
struct Fixture {
  Page page{};

  Fixture() {
    nova::command::format(base(), kPeriodUs, {});
    nova::command::publish(base());
  }

  auto base() noexcept -> void* { return page.byte.data(); }
  auto ring() noexcept -> Ring { return Ring{base()}; }
  auto at(std::size_t offset) noexcept -> std::uint64_t& {
    return *reinterpret_cast<std::uint64_t*>(page.byte.data() + offset);
  }
  auto widx() noexcept -> std::uint64_t& { return at(NOVA_CMD_WIDX_OFF); }
  auto ridx() noexcept -> std::uint64_t& { return at(NOVA_CMD_RIDX_OFF); }
};

// Everything a drain handed over, in order; the drain's tally must equal it, resynchronisation included.
auto take(Ring& ring) -> std::vector<Record> {
  std::vector<Record> got;
  const std::size_t   handed = ring.drain([&got](const Record& command) { got.push_back(command); });
  EXPECT_EQ(handed, got.size());
  return got;
}

auto command(std::uint64_t op, std::uint64_t a = 0, std::uint64_t b = 0) -> Record {
  return Record{op, a, b};
}

TEST(CommandRingFormat, GeometryIsPublishedAndTheMagicComesLast) {
  Page page{};
  nova::command::format(page.byte.data(), kPeriodUs, nova::command::OpTable{});

  auto* header = reinterpret_cast<nova::command::Header*>(page.byte.data());
  EXPECT_EQ(header->version, NOVA_CMD_VERSION);
  EXPECT_EQ(header->record_size, NOVA_CMD_REC_SIZE);
  EXPECT_EQ(header->slots, NOVA_CMD_SLOTS);
  EXPECT_EQ(header->period_us, kPeriodUs);
  // A page caught between the two reads as absent.
  EXPECT_EQ(header->magic, 0U);

  nova::command::publish(page.byte.data());
  EXPECT_EQ(header->magic, NOVA_CMD_MAGIC);
}

// Distinct non-zero values in every field, so a member written from the wrong source or not at all shows.
auto stub(Record /*command*/) noexcept -> std::uint64_t {
  return NOVA_CMD_RESULT_OK;
}

constexpr nova::command::Op kSpi{.op    = NOVA_CMD_OP_SPI,
                                 .words = 2,
                                 .a     = {.kind = NOVA_CMD_ARG_VM, .lo = 0, .hi = 3, .def = 1},
                                 .b     = {.kind = NOVA_CMD_ARG_PLAIN, .lo = 32, .hi = 991, .def = 33},
                                 .run   = &stub};

TEST(CommandRingFormat, WhatThisBuildCarriesOutReachesThePageAsRows) {
  nova::command::OpTable ops;
  ASSERT_TRUE(ops.declare(kSpi));

  Page page{};
  nova::command::format(page.byte.data(), kPeriodUs, ops);

  // Read at the ABI offsets, as the Python producer parses the page, not through the mirror structs.
  const auto* bytes = page.byte.data();
  const auto  u32   = [bytes](std::size_t offset) { return *reinterpret_cast<const std::uint32_t*>(bytes + offset); };
  EXPECT_EQ(u32(NOVA_CMD_NROWS_OFF), 1U);
  EXPECT_EQ(u32(NOVA_CMD_ROWSZ_OFF), std::uint32_t{NOVA_CMD_OPS_ROW});

  const auto* row = bytes + NOVA_CMD_OPS_OFF;
  EXPECT_EQ(*reinterpret_cast<const std::uint16_t*>(row + NOVA_CMD_ROW_OP_OFF), NOVA_CMD_OP_SPI);
  EXPECT_EQ(row[NOVA_CMD_ROW_WORDS_OFF], 2);
  EXPECT_EQ(row[NOVA_CMD_ROW_AKIND_OFF], NOVA_CMD_ARG_VM);
  EXPECT_EQ(row[NOVA_CMD_ROW_BKIND_OFF], NOVA_CMD_ARG_PLAIN);
  const auto band = [row](std::size_t at) {
    return std::array{*reinterpret_cast<const std::uint32_t*>(row + at),
                      *reinterpret_cast<const std::uint32_t*>(row + at + 4),
                      *reinterpret_cast<const std::uint32_t*>(row + at + 8)};
  };
  EXPECT_EQ(band(NOVA_CMD_ROW_A_OFF), (std::array<std::uint32_t, 3>{0, 3, 1}));
  EXPECT_EQ(band(NOVA_CMD_ROW_B_OFF), (std::array<std::uint32_t, 3>{32, 991, 33}));
  // The version is what stops a host from reading an older page's records as rows.
  EXPECT_EQ(u32(NOVA_CMD_VERSION_OFF), std::uint32_t{NOVA_CMD_VERSION});
}

TEST(CommandOpTable, AnOpNobodyClaimedIsUnknownRatherThanCarriedOut) {
  nova::command::OpTable ops;
  ASSERT_TRUE(ops.declare(kSpi));

  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_OP_SPI, 0, 32)), NOVA_CMD_RESULT_OK);
  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_OP_SLICE)), NOVA_CMD_RESULT_UNKNOWN);
  // Too wide to name in the answering record, so it cannot be claimed either.
  EXPECT_EQ(ops.dispatch(command(std::numeric_limits<std::uint16_t>::max() + 1ULL)), NOVA_CMD_RESULT_UNKNOWN);
}

TEST(CommandOpTable, AnArgumentOutsideTheBandItsRowOffersNeverReachesTheHandler) {
  nova::command::OpTable ops;
  ASSERT_TRUE(ops.declare(kSpi)); // a in 0..3, b in 32..991
  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_OP_SPI, 3, 991)), NOVA_CMD_RESULT_OK);
  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_OP_SPI, 4, 32)), NOVA_CMD_RESULT_RANGE);
  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_OP_SPI, 0, 31)), NOVA_CMD_RESULT_RANGE);
  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_OP_SPI, 0, (1ULL << 32) + 33)), NOVA_CMD_RESULT_RANGE); // before narrowing

  // A word the op gives no meaning to is not judged, and lo > hi admits anything.
  ASSERT_TRUE(ops.declare({.op = NOVA_CMD_OP_MARK, .words = 1, .run = &stub}));
  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_OP_MARK, ~0ULL, ~0ULL)), NOVA_CMD_RESULT_OK);
}

TEST(CommandOpTable, OneOpHasOneOwnerAndTheTableIsBoundedByThePage) {
  nova::command::OpTable ops;
  ASSERT_TRUE(ops.declare(kSpi));
  // A second claimant would make the handler depend on init order; the first keeps the op.
  EXPECT_FALSE(ops.declare(kSpi));
  // Nothing to run and nothing to name are both nothing to publish.
  EXPECT_FALSE(ops.declare({.op = NOVA_CMD_OP_SLICE, .run = nullptr}));
  EXPECT_FALSE(ops.declare({.op = 0, .run = &stub}));

  nova::command::Op filler{.op = 100, .run = &stub};
  for (std::uint16_t seat = 1; seat < NOVA_CMD_OPS_CAP; ++seat) {
    filler.op = static_cast<std::uint16_t>(100 + seat);
    EXPECT_TRUE(ops.declare(filler));
  }
  filler.op = 999;
  EXPECT_FALSE(ops.declare(filler)) << "the table outgrew the rows the page holds";
}

TEST(CommandRing, WhetherAnythingOutsideTheGuestsHasDrivenThisMachine) {
  // A machine a host has spoken to must not halt just because no guest runs; one never driven halts as before.
  Ring unplaced;
  EXPECT_FALSE(unplaced.spoken_to()) << "a profile without the ring must read false";

  Fixture fixture;
  Ring    ring = fixture.ring();
  EXPECT_FALSE(ring.spoken_to()) << "placed is not spoken to";

  ASSERT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_MARK)));
  EXPECT_TRUE(ring.spoken_to());

  // Still true once drained: whether anyone ever spoke, not whether anything waits.
  static_cast<void>(take(ring));
  EXPECT_TRUE(ring.spoken_to());
}

TEST(CommandRing, AnUnplacedRingRefusesRatherThanFaults) {
  Ring ring;
  EXPECT_FALSE(ring.placed());
  EXPECT_TRUE(take(ring).empty());
}

TEST(CommandRing, CommandsArriveOnceInOrderWithTheirArguments) {
  Fixture fixture;
  Ring    ring = fixture.ring();

  ASSERT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_MARK, 7, 9)));
  ASSERT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_SPI, 1, 42)));

  auto got = take(ring);
  ASSERT_EQ(got.size(), 2U);
  EXPECT_EQ(got[0].op, NOVA_CMD_OP_MARK);
  EXPECT_EQ(got[0].a, 7U);
  EXPECT_EQ(got[0].b, 9U);
  EXPECT_EQ(got[1].op, NOVA_CMD_OP_SPI);
  EXPECT_EQ(got[1].a, 1U);
  EXPECT_EQ(got[1].b, 42U);

  // Draining is not re-reading: a second pass finds nothing.
  EXPECT_TRUE(take(ring).empty());
}

TEST(CommandRing, AFullRingRefusesAndKeepsWhatItAlreadyHas) {
  Fixture fixture;
  Ring    ring = fixture.ring();

  for (std::uint64_t index = 0; index < NOVA_CMD_SLOTS; ++index) {
    ASSERT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_MARK, index)));
  }
  // At depth the command that did not fit is refused, never written over one that did.
  EXPECT_FALSE(push(fixture.base(), command(NOVA_CMD_OP_MARK, 0xDEAD)));

  auto got = take(ring);
  ASSERT_EQ(got.size(), std::size_t{NOVA_CMD_SLOTS});
  for (std::size_t index = 0; index < got.size(); ++index) {
    EXPECT_EQ(got[index].a, index);
  }
  // A drained ring accepts again: the refusal was about depth.
  EXPECT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_MARK, 0xBEEF)));
}

TEST(CommandRing, IndicesWrapWithoutDisturbingOrder) {
  Fixture fixture;
  Ring    ring = fixture.ring();

  // Several times the depth, so every slot is reused.
  std::uint64_t next = 0;
  for (int round = 0; round < 5; ++round) {
    for (std::uint64_t index = 0; index < NOVA_CMD_SLOTS; ++index) {
      ASSERT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_MARK, next++)));
    }
    auto got = take(ring);
    ASSERT_EQ(got.size(), std::size_t{NOVA_CMD_SLOTS});
    EXPECT_EQ(got.front().a, next - NOVA_CMD_SLOTS);
    EXPECT_EQ(got.back().a, next - 1);
  }
  EXPECT_EQ(fixture.widx(), next);
  EXPECT_EQ(fixture.ridx(), next);
}

// A handler holding a reference still sees the copy drain took: the page rewritten mid-handler changes
// nothing. The lambda takes a reference on purpose; against the page itself this would fail.
TEST(CommandRing, AHandlerSeesACopyTheProducerCannotRewrite) {
  Fixture fixture;
  Ring    ring = fixture.ring();
  ASSERT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_SPI, 1, 42)));
  const std::size_t handed = ring.drain([&](const Record& taken) {
    // A hostile producer between the handler's check and its use.
    fixture.at(NOVA_CMD_RECORDS_OFF + NOVA_CMD_REC_OP_OFF) = NOVA_CMD_OP_MARK;
    fixture.at(NOVA_CMD_RECORDS_OFF + NOVA_CMD_REC_A_OFF)  = 0xBAD;
    fixture.at(NOVA_CMD_RECORDS_OFF + NOVA_CMD_REC_B_OFF)  = 0xBAD;
    EXPECT_EQ(taken.op, NOVA_CMD_OP_SPI);
    EXPECT_EQ(taken.a, 1U);
    EXPECT_EQ(taken.b, 42U);
  });
  EXPECT_EQ(handed, 1U);
}

TEST(CommandRing, ADrainStopsAtTheIndexItReadOnEntry) {
  Fixture fixture;
  Ring    ring = fixture.ring();

  ASSERT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_MARK, 1)));
  std::vector<std::uint64_t> seen;
  const std::size_t          handed = ring.drain([&](const Record& taken) {
    seen.push_back(taken.a);
    // A producer racing this drain must not lengthen it.
    if (taken.a < 4) {
      EXPECT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_MARK, taken.a + 1)));
    }
  });
  EXPECT_EQ(handed, 1U); // the entry index, not whatever the ring grew to
  EXPECT_EQ(seen, std::vector<std::uint64_t>{1});
  // Not lost, only deferred to the next drain.
  auto got = take(ring);
  ASSERT_EQ(got.size(), 1U);
  EXPECT_EQ(got[0].a, 2U);
}

TEST(CommandRing, AProducerPastTheDepthIsResynchronisedNotObeyed) {
  Fixture fixture;
  Ring    ring = fixture.ring();

  // Only a broken or hostile writer gets past the depth; the pass runs nothing stale and catches up.
  fixture.widx() = NOVA_CMD_SLOTS + 1;
  EXPECT_TRUE(take(ring).empty());
  EXPECT_EQ(fixture.ridx(), fixture.widx());

  // A producer that goes backwards (a fresh bridge with its own count) is answered the same way.
  fixture.widx() = 1;
  EXPECT_TRUE(take(ring).empty());
  EXPECT_EQ(fixture.ridx(), 1U);

  // Recovered: the ring works from wherever the two agreed again.
  ASSERT_TRUE(push(fixture.base(), command(NOVA_CMD_OP_SLICE, 500)));
  auto got = take(ring);
  ASSERT_EQ(got.size(), 1U);
  EXPECT_EQ(got[0].op, NOVA_CMD_OP_SLICE);
  EXPECT_EQ(got[0].a, 500U);
}

TEST(CommandRing, EveryAcceptedCommandArrivesExactlyOnceUnderConcurrency) {
  // What push() accepted is delivered whole, once, in order; a refusal is retried, as a bridge does.
  constexpr std::uint64_t kCommands = 20000;

  Fixture           fixture;
  Ring              consumer = fixture.ring();
  std::atomic<bool> writing{true};

  std::thread writer([&] {
    for (std::uint64_t index = 0; index < kCommands; ++index) {
      while (!push(fixture.base(), command(NOVA_CMD_OP_MARK, index, index * 3))) {
        std::this_thread::yield();
      }
    }
    writing.store(false, std::memory_order_release);
  });

  std::vector<Record> got;
  got.reserve(kCommands);
  std::size_t handed = 0;
  while (writing.load(std::memory_order_acquire) || got.size() < kCommands) {
    handed += consumer.drain([&got](const Record& taken) { got.push_back(taken); });
  }
  writer.join();

  ASSERT_EQ(got.size(), kCommands);
  // Summed over every pass, the tallies count each record once.
  EXPECT_EQ(handed, got.size());
  for (std::uint64_t index = 0; index < kCommands; ++index) {
    EXPECT_EQ(got[index].op, NOVA_CMD_OP_MARK);
    EXPECT_EQ(got[index].a, index);
    // A torn record shows as a pair never written together.
    EXPECT_EQ(got[index].b, index * 3);
  }
}

} // namespace
