#pragma once

// EL2's consumer of the host command ring over the nova/abi/command_ring.h layout, host-tested under real
// threads. It never interprets an opcode; each record is copied out of the shared page once before it is decoded.
//
// The producer is untrusted: slot indices stay inside the page, a drain stops at its entry index and the
// ring depth, and a producer that broke the protocol is resynchronised rather than obeyed.

#include "nova/abi/command_ring.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nova::command {

// Mirrors of the ABI layouts: a moved #define stops the build at these static_asserts.
struct Record {
  std::uint64_t op = 0;
  std::uint64_t a  = 0;
  std::uint64_t b  = 0;
};

static_assert(sizeof(Record) == NOVA_CMD_REC_SIZE);
static_assert(offsetof(Record, op) == NOVA_CMD_REC_OP_OFF);
static_assert(offsetof(Record, a) == NOVA_CMD_REC_A_OFF);
static_assert(offsetof(Record, b) == NOVA_CMD_REC_B_OFF);

struct Header {
  std::uint64_t magic       = 0;
  std::uint32_t version     = 0;
  std::uint32_t record_size = 0;
  std::uint32_t slots       = 0;
  std::uint32_t period_us   = 0;
  std::uint32_t rows        = 0;
  std::uint32_t row_size    = 0;
};

static_assert(offsetof(Header, magic) == NOVA_CMD_MAGIC_OFF);
static_assert(offsetof(Header, version) == NOVA_CMD_VERSION_OFF);
static_assert(offsetof(Header, record_size) == NOVA_CMD_RECSIZE_OFF);
static_assert(offsetof(Header, slots) == NOVA_CMD_SLOTS_OFF);
static_assert(offsetof(Header, period_us) == NOVA_CMD_PERIOD_OFF);
static_assert(offsetof(Header, rows) == NOVA_CMD_NROWS_OFF);
static_assert(offsetof(Header, row_size) == NOVA_CMD_ROWSZ_OFF);
static_assert(sizeof(Header) <= NOVA_CMD_WIDX_OFF);

// One published row: what an op accepts, mirrored from the ABI like Record and Header.
struct Row {
  std::uint16_t op     = 0;
  std::uint8_t  words  = 0;
  std::uint8_t  a_kind = 0;
  std::uint8_t  b_kind = 0;
  // No padding member: the alignment the bands need puts it there, and
  // the offsets below are what says where everything landed.
  std::uint32_t a_lo  = 0;
  std::uint32_t a_hi  = 0;
  std::uint32_t a_def = 0;
  std::uint32_t b_lo  = 0;
  std::uint32_t b_hi  = 0;
  std::uint32_t b_def = 0;
};

static_assert(sizeof(Row) == NOVA_CMD_OPS_ROW);
static_assert(offsetof(Row, op) == NOVA_CMD_ROW_OP_OFF);
static_assert(offsetof(Row, words) == NOVA_CMD_ROW_WORDS_OFF);
static_assert(offsetof(Row, a_kind) == NOVA_CMD_ROW_AKIND_OFF);
static_assert(offsetof(Row, b_kind) == NOVA_CMD_ROW_BKIND_OFF);
static_assert(offsetof(Row, a_lo) == NOVA_CMD_ROW_A_OFF);
static_assert(offsetof(Row, b_lo) == NOVA_CMD_ROW_B_OFF);
static_assert(NOVA_CMD_OPS_OFF + NOVA_CMD_OPS_CAP * NOVA_CMD_OPS_ROW == NOVA_CMD_RECORDS_OFF,
              "the rows end where the records begin");

// The depth is a power-of-two mask and the deepest the page allows.
static_assert((NOVA_CMD_SLOTS & (NOVA_CMD_SLOTS - 1)) == 0);
static_assert(NOVA_CMD_RECORDS_OFF + NOVA_CMD_SLOTS * NOVA_CMD_REC_SIZE <= NOVA_CMD_PAGE);
static_assert(NOVA_CMD_RECORDS_OFF + 2 * NOVA_CMD_SLOTS * NOVA_CMD_REC_SIZE > NOVA_CMD_PAGE,
              "the page holds more commands than this ring offers");

// The answering record's two halves, tied so they cannot overlap: the
// mask is exactly what fits below the shift.
static_assert(NOVA_CMD_ANSWER_MASK == (1U << NOVA_CMD_ANSWER_SHIFT) - 1);

// One argument word's meaning and band, declared by its reader. `kind` is a meaning, not a width (a VM index,
// a duration); lo > hi accepts any value.
struct Arg {
  std::uint8_t  kind = NOVA_CMD_ARG_PLAIN;
  std::uint32_t lo   = 1;
  std::uint32_t hi   = 0;
  std::uint32_t def  = 0;

  [[nodiscard]] constexpr auto admits(std::uint64_t value) const noexcept -> bool {
    return lo > hi || (value >= lo && value <= hi);
  }
};

// One op this build carries out, declared by one owner. A handler gets drain's private copy, each word the op gives
// meaning to already inside its declared band, and may request a vCPU switch but never performs one.
using Handler = std::uint64_t (*)(Record command) noexcept;

struct Op {
  std::uint16_t op    = 0;
  std::uint8_t  words = 0; // how many of a, b this op gives meaning to
  Arg           a{};
  Arg           b{};
  Handler       run = nullptr;
};

// The ops one build carries out: dispatch() refuses by it and format() projects it into the page, so what is
// advertised and what is accepted are one table.
class OpTable {
public:
  // False when the table is full or the opcode is already claimed; the caller counts refusals.
  [[nodiscard]] auto declare(const Op& entry) noexcept -> bool {
    if (count_ == row_.size() || entry.op == 0 || entry.run == nullptr || find(entry.op) != nullptr) {
      return false;
    }
    row_[count_++] = entry;
    return true;
  }

  [[nodiscard]] auto dispatch(Record command) const noexcept -> std::uint64_t {
    if (command.op > NOVA_CMD_ANSWER_MASK) {
      return NOVA_CMD_RESULT_UNKNOWN; // too wide to name, so nothing claims it
    }
    const Op* entry = find(static_cast<std::uint16_t>(command.op));
    if (entry == nullptr) {
      return NOVA_CMD_RESULT_UNKNOWN;
    }
    if ((entry->words > 0 && !entry->a.admits(command.a)) || (entry->words > 1 && !entry->b.admits(command.b))) {
      return NOVA_CMD_RESULT_RANGE;
    }
    return entry->run(command);
  }

  [[nodiscard]] auto entries() const noexcept -> std::span<const Op> { return {row_.data(), count_}; }

private:
  [[nodiscard]] auto find(std::uint16_t op) const noexcept -> const Op* {
    for (std::size_t i = 0; i < count_; ++i) {
      if (row_[i].op == op) {
        return &row_[i];
      }
    }
    return nullptr;
  }

  std::array<Op, NOVA_CMD_OPS_CAP> row_{}; // the page's capacity, not a second number
  std::size_t                      count_ = 0;
};

// The host maps exactly this object read-write, so its size bounds what a bridge reaches and `alignas` keeps
// anything else out of the mapping.
struct alignas(NOVA_CMD_PAGE) Page {
  std::array<unsigned char, NOVA_CMD_PAGE> byte{};
};

// One ring over one page. Default-constructed it is inert: a drain finds nothing rather than faulting.
class Ring {
public:
  Ring() = default;

  explicit Ring(void* base) noexcept
      : widx_(reinterpret_cast<std::uint64_t*>(static_cast<char*>(base) + NOVA_CMD_WIDX_OFF)),
        ridx_(reinterpret_cast<std::uint64_t*>(static_cast<char*>(base) + NOVA_CMD_RIDX_OFF)),
        records_(reinterpret_cast<Record*>(static_cast<char*>(base) + NOVA_CMD_RECORDS_OFF)) {}

  [[nodiscard]] auto placed() const noexcept -> bool { return widx_ != nullptr; }

  // Whether a host has ever written a command: with every vCPU off, could someone still start one? A lying
  // producer can only make the machine idle instead of halting, never run anything.
  [[nodiscard]] auto spoken_to() const noexcept -> bool {
    return placed() && std::atomic_ref{*widx_}.load(std::memory_order_relaxed) != 0;
  }

  // Hand each command written since the last drain to `consume`, oldest first, then free their slots in one
  // store. `write` is read once on entry and a producer past the depth is resynchronised with nothing run, so
  // a drain never exceeds one ring. Returns how many commands were handed over.
  template <typename Fn>
  [[nodiscard]] auto drain(Fn&& consume) noexcept -> std::size_t {
    if (!placed()) {
      return 0;
    }
    const std::uint64_t read  = std::atomic_ref{*ridx_}.load(std::memory_order_relaxed); // consumer-owned
    const std::uint64_t write = std::atomic_ref{*widx_}.load(std::memory_order_acquire); // publishes the bodies
    const auto          ahead = static_cast<std::int64_t>(write - read);
    if (ahead < 0 || ahead > NOVA_CMD_SLOTS) {
      std::atomic_ref{*ridx_}.store(write, std::memory_order_release);
      return 0;
    }
    for (std::uint64_t index = read; index != write; ++index) {
      consume(take(records_[index % NOVA_CMD_SLOTS]));
    }
    if (write != read) {
      std::atomic_ref{*ridx_}.store(write, std::memory_order_release); // frees the slots
    }
    return static_cast<std::size_t>(ahead);
  }

private:
  // One relaxed load per field; nothing downstream reads the host-writable page again.
  [[nodiscard]] static auto take(Record& slot) noexcept -> Record {
    return Record{.op = std::atomic_ref{slot.op}.load(std::memory_order_relaxed),
                  .a  = std::atomic_ref{slot.a}.load(std::memory_order_relaxed),
                  .b  = std::atomic_ref{slot.b}.load(std::memory_order_relaxed)};
  }

  std::uint64_t* widx_    = nullptr;
  std::uint64_t* ridx_    = nullptr;
  Record*        records_ = nullptr;
};

// Lay out the page with the magic still clear: geometry, this build's rows, and both indices back to zero.
// publish() sets the magic last, since a producer sampling it early would write into indices about to be cleared.
inline void format(void* base, std::uint32_t period_us, const OpTable& ops) noexcept {
  const std::span<const Op> entries = ops.entries();
  *reinterpret_cast<Header*>(base)  = Header{.version     = NOVA_CMD_VERSION,
                                             .record_size = NOVA_CMD_REC_SIZE,
                                             .slots       = NOVA_CMD_SLOTS,
                                             .period_us   = period_us,
                                             .rows        = static_cast<std::uint32_t>(entries.size()),
                                             .row_size    = NOVA_CMD_OPS_ROW};

  auto*       row   = reinterpret_cast<Row*>(static_cast<char*>(base) + NOVA_CMD_OPS_OFF);
  std::size_t count = 0;
  for (const Op& entry : entries) {
    row[count++] = Row{.op     = entry.op,
                       .words  = entry.words,
                       .a_kind = entry.a.kind,
                       .b_kind = entry.b.kind,
                       .a_lo   = entry.a.lo,
                       .a_hi   = entry.a.hi,
                       .a_def  = entry.a.def,
                       .b_lo   = entry.b.lo,
                       .b_hi   = entry.b.hi,
                       .b_def  = entry.b.def};
  }

  auto* write = reinterpret_cast<std::uint64_t*>(static_cast<char*>(base) + NOVA_CMD_WIDX_OFF);
  auto* read  = reinterpret_cast<std::uint64_t*>(static_cast<char*>(base) + NOVA_CMD_RIDX_OFF);
  std::atomic_ref{*write}.store(0, std::memory_order_relaxed);
  std::atomic_ref{*read}.store(0, std::memory_order_relaxed);
}

// Release the magic last, so a page caught mid-format reads as absent and no command is written before EL2
// can take it.
inline void publish(void* base) noexcept {
  auto* header = reinterpret_cast<Header*>(base);
  std::atomic_ref{header->magic}.store(NOVA_CMD_MAGIC, std::memory_order_release);
}

} // namespace nova::command
