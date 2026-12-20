// Host-side tests for nova/command.hpp — the refusing ring, under real
// thread concurrency.
//
// The trace ring's contract turned around: there the writer must never
// be stopped by the reader and loss is the price, here a command that
// was accepted must arrive exactly once and in order and one that
// cannot be accepted must be told so. So these cases are about what the
// ring refuses as much as what it carries — and about what a consumer
// does when the producer is not following the protocol at all.

#include "nova/command.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

namespace {

using nova::command::Page;
using nova::command::Record;
using nova::command::Ring;

// The drain period a placed page would carry. Any value: these tests
// are about the protocol, and the number only has to survive format().
constexpr std::uint32_t kPeriodUs = 10'000;

// One page, formatted and published, with the two indices reachable —
// the tests that break the protocol need to write `widx` the way a
// broken producer would, which is by address and not through push().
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

// Everything a drain handed over, in the order it arrived. The tally the
// drain returns is checked here rather than in each case: it is a count
// of the records the caller was handed, so it has to be exactly that —
// including on the resynchronisation path, which moves the read index
// and hands over nothing.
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
  // The wait EL2 promises, read by the host rather than assumed.
  EXPECT_EQ(header->period_us, kPeriodUs);
  // A page caught between the two reads as absent, so nothing can write
  // a command into indices that are about to be cleared.
  EXPECT_EQ(header->magic, 0U);

  nova::command::publish(page.byte.data());
  EXPECT_EQ(header->magic, NOVA_CMD_MAGIC);
}

// One op with distinct non-zero values in every field: a member written
// from the wrong source, or not written at all, shows up as a different
// number rather than as the same default the rest of the page has.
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

  // Read at the ABI offsets rather than through the mirror structs,
  // because what the Python producer parses is the page and not these.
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
  // The version the rows arrived in. A host that read an older page's
  // records as rows would offer whatever those bytes happened to be, so
  // the version is what has to refuse it.
  EXPECT_EQ(u32(NOVA_CMD_VERSION_OFF), std::uint32_t{NOVA_CMD_VERSION});
}

TEST(CommandOpTable, AnOpNobodyClaimedIsUnknownRatherThanCarriedOut) {
  nova::command::OpTable ops;
  ASSERT_TRUE(ops.declare(kSpi));

  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_OP_SPI)), NOVA_CMD_RESULT_OK);
  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_OP_SLICE)), NOVA_CMD_RESULT_UNKNOWN);
  // Too wide to name in the answering record, so it cannot be claimed
  // either — otherwise the answer would carry some other op's name.
  EXPECT_EQ(ops.dispatch(command(NOVA_CMD_ANSWER_MASK + 1)), NOVA_CMD_RESULT_UNKNOWN);
}

TEST(CommandOpTable, OneOpHasOneOwnerAndTheTableIsBoundedByThePage) {
  nova::command::OpTable ops;
  ASSERT_TRUE(ops.declare(kSpi));
  // A second claimant would make which handler runs depend on init
  // order; the first keeps it and the loser is counted by its caller.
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
  // What the halt decision asks. Halting is irreversible and takes the
  // drain with it, so a machine a host has spoken to must not end just
  // because no guest is running — and one nothing ever drove must end
  // exactly as it did before.
  Ring unplaced;
  EXPECT_FALSE(unplaced.spoken_to()) << "a profile without the ring must read false";

  Fixture fixture;
  Ring    ring = fixture.ring();
  EXPECT_FALSE(ring.spoken_to()) << "placed is not spoken to";

  ASSERT_TRUE(ring.push(command(NOVA_CMD_OP_MARK)));
  EXPECT_TRUE(ring.spoken_to());

  // Still true once drained: the question is whether anyone ever
  // spoke, not whether anything is waiting.
  static_cast<void>(take(ring));
  EXPECT_TRUE(ring.spoken_to());
}

TEST(CommandRing, AnUnplacedRingRefusesRatherThanFaults) {
  Ring ring;
  EXPECT_FALSE(ring.placed());
  EXPECT_FALSE(ring.push(command(NOVA_CMD_OP_MARK)));
  auto got = take(ring);
  EXPECT_TRUE(got.empty());
}

TEST(CommandRing, CommandsArriveOnceInOrderWithTheirArguments) {
  Fixture fixture;
  Ring    ring = fixture.ring();

  ASSERT_TRUE(ring.push(command(NOVA_CMD_OP_MARK, 7, 9)));
  ASSERT_TRUE(ring.push(command(NOVA_CMD_OP_SPI, 1, 42)));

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
    ASSERT_TRUE(ring.push(command(NOVA_CMD_OP_MARK, index)));
  }
  // The refusal is the contract: the ring is at depth, and the command
  // that did not fit does not silently replace one that did.
  EXPECT_FALSE(ring.push(command(NOVA_CMD_OP_MARK, 0xDEAD)));

  auto got = take(ring);
  ASSERT_EQ(got.size(), std::size_t{NOVA_CMD_SLOTS});
  for (std::size_t index = 0; index < got.size(); ++index) {
    EXPECT_EQ(got[index].a, index);
  }
  // And a drained ring accepts again — the refusal was about depth, not
  // about the ring being spent.
  EXPECT_TRUE(ring.push(command(NOVA_CMD_OP_MARK, 0xBEEF)));
}

TEST(CommandRing, IndicesWrapWithoutDisturbingOrder) {
  Fixture fixture;
  Ring    ring = fixture.ring();

  // Several times the depth, so every slot is reused and the modulo is
  // exercised rather than assumed.
  std::uint64_t next = 0;
  for (int round = 0; round < 5; ++round) {
    for (std::uint64_t index = 0; index < NOVA_CMD_SLOTS; ++index) {
      ASSERT_TRUE(ring.push(command(NOVA_CMD_OP_MARK, next++)));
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
  ASSERT_TRUE(ring.push(command(NOVA_CMD_OP_SPI, 1, 42)));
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

  ASSERT_TRUE(ring.push(command(NOVA_CMD_OP_MARK, 1)));
  std::vector<std::uint64_t> seen;
  const std::size_t          handed = ring.drain([&](const Record& taken) {
    seen.push_back(taken.a);
    // What a producer racing this drain does. The bound is what keeps a
    // timer callback from being lengthened by a host that keeps writing.
    if (taken.a < 4) {
      EXPECT_TRUE(ring.push(command(NOVA_CMD_OP_MARK, taken.a + 1)));
    }
  });
  EXPECT_EQ(handed, 1U); // the entry index, not whatever the ring grew to
  EXPECT_EQ(seen, std::vector<std::uint64_t>{1});
  // Not lost, only deferred: the next drain takes what arrived during
  // this one.
  auto got = take(ring);
  ASSERT_EQ(got.size(), 1U);
  EXPECT_EQ(got[0].a, 2U);
}

TEST(CommandRing, AProducerPastTheDepthIsResynchronisedNotObeyed) {
  Fixture fixture;
  Ring    ring = fixture.ring();

  // push() cannot produce this; only a broken or hostile writer can.
  // Executing what the slots happen to hold would be acting on stale
  // records, so the pass consumes nothing and catches up instead.
  fixture.widx() = NOVA_CMD_SLOTS + 1;
  EXPECT_TRUE(take(ring).empty());
  EXPECT_EQ(fixture.ridx(), fixture.widx());

  // A producer that goes backwards — a fresh bridge that kept its own
  // count — reads the same way and is answered the same way.
  fixture.widx() = 1;
  EXPECT_TRUE(take(ring).empty());
  EXPECT_EQ(fixture.ridx(), 1U);

  // Recovered: the ring works from wherever the two agreed again.
  ASSERT_TRUE(ring.push(command(NOVA_CMD_OP_SLICE, 500)));
  auto got = take(ring);
  ASSERT_EQ(got.size(), 1U);
  EXPECT_EQ(got[0].op, NOVA_CMD_OP_SLICE);
  EXPECT_EQ(got[0].a, 500U);
}

TEST(CommandRing, EveryAcceptedCommandArrivesExactlyOnceUnderConcurrency) {
  // The property the ordering protocol exists for, checked against a
  // producer and a consumer on separate cores: what push() said yes to
  // is delivered whole, once, in the order it was accepted. A refusal
  // is not a loss — it is retried, which is what a bridge does.
  constexpr std::uint64_t kCommands = 20000;

  Fixture           fixture;
  Ring              producer = fixture.ring();
  Ring              consumer = fixture.ring();
  std::atomic<bool> writing{true};

  std::thread writer([&] {
    for (std::uint64_t index = 0; index < kCommands; ++index) {
      while (!producer.push(command(NOVA_CMD_OP_MARK, index, index * 3))) {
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
  // Summed over however many passes it took: the tallies account for
  // every record and count none of them twice.
  EXPECT_EQ(handed, got.size());
  for (std::uint64_t index = 0; index < kCommands; ++index) {
    EXPECT_EQ(got[index].op, NOVA_CMD_OP_MARK);
    EXPECT_EQ(got[index].a, index);
    // The second word travels with the first. A torn record would show
    // up here as a pair that was never written together.
    EXPECT_EQ(got[index].b, index * 3);
  }
}

} // namespace
