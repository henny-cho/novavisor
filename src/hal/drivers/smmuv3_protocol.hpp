#pragma once

// Register-level SMMUv3 protocol: handshakes, command submission, bring-up and event draining. Every access
// goes through the `Hw` seam, so the whole sequence runs against a fake device on the host.

#include "nova/arch/smmuv3/capabilities.hpp"
#include "nova/arch/smmuv3/command.hpp"
#include "nova/arch/smmuv3/event.hpp"
#include "nova/arch/smmuv3/queue.hpp"
#include "nova/arch/smmuv3/regs.hpp"
#include "nova/arch/vmsa/stage2_descriptor.hpp"
#include "nova/poll.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace nova::drivers::smmuv3 {

namespace regs = arch::smmuv3;

enum class RuntimeError : std::uint8_t {
  kNone,
  kMissingStage2,
  kMissingAarch64,
  kNonCoherent,
  kPresetStructures,
  kMissingGranule4k,
  kInsufficientOutputSize,
  kInsufficientSidBits,
  kInsufficientQueues,
};

[[nodiscard]] constexpr auto runtime_error_name(RuntimeError error) noexcept -> std::string_view {
  switch (error) {
  case RuntimeError::kNone:
    return "none";
  case RuntimeError::kMissingStage2:
    return "missing-stage2";
  case RuntimeError::kMissingAarch64:
    return "missing-aarch64";
  case RuntimeError::kNonCoherent:
    return "non-coherent";
  case RuntimeError::kPresetStructures:
    return "preset-structures";
  case RuntimeError::kMissingGranule4k:
    return "missing-4k-granule";
  case RuntimeError::kInsufficientOutputSize:
    return "insufficient-output-size";
  case RuntimeError::kInsufficientSidBits:
    return "insufficient-sid-bits";
  case RuntimeError::kInsufficientQueues:
    return "insufficient-queues";
  }
  return "unknown";
}

struct RuntimeLayout {
  std::uint64_t stream_table_pa  = 0;
  std::uint64_t command_queue_pa = 0;
  std::uint64_t event_queue_pa   = 0;
  std::uint8_t  sid_bits         = 0;
  std::uint8_t  command_log2     = 0;
  std::uint8_t  event_log2       = 0;
};

[[nodiscard]] constexpr auto validate_capabilities(const arch::smmuv3::Capabilities& caps,
                                                   const RuntimeLayout&              layout) noexcept -> RuntimeError {
  if (!caps.stage2) {
    return RuntimeError::kMissingStage2;
  }
  if (!caps.aarch64_tables) {
    return RuntimeError::kMissingAarch64;
  }
  if (!caps.coherent_access) {
    return RuntimeError::kNonCoherent;
  }
  if (caps.queues_preset || caps.tables_preset) {
    return RuntimeError::kPresetStructures;
  }
  if (!caps.granule4k) {
    return RuntimeError::kMissingGranule4k;
  }
  if (caps.output_size < arch::stage2::kPaSize) {
    return RuntimeError::kInsufficientOutputSize;
  }
  if (caps.sid_bits < layout.sid_bits) {
    return RuntimeError::kInsufficientSidBits;
  }
  if (caps.cmdq_max_log2 < layout.command_log2 || caps.eventq_max_log2 < layout.event_log2) {
    return RuntimeError::kInsufficientQueues;
  }
  return RuntimeError::kNone;
}

// Upper bound on the stack chunk used for the bring-up stream invalidation
// batch; the effective batch is min(this, ring capacity - 1), so a queue
// deeper than this trades a few extra syncs for a bounded init frame.
inline constexpr std::size_t kMaxCommandBatch = 32;

// Every register step is acked asynchronously. A device silent for this long is not coming back, and each caller
// treats that as fatal.
inline constexpr std::uint64_t kAckTimeoutUs = 1'000'000;

template <typename Hw>
[[nodiscard]] auto write_synced(std::uint32_t offset, std::uint32_t ack_offset, std::uint32_t value) noexcept -> bool {
  Hw::write32(offset, value);
  return poll_until(typename Hw::Budget{kAckTimeoutUs}, [&] { return Hw::read32(ack_offset) == value; });
}

// Force unmatched streams to abort instead of bypassing translation. GBPA
// takes an update only while its UPDATE bit is clear, and the write is
// applied asynchronously, so both edges are polled.
template <typename Hw>
[[nodiscard]] auto block_bypass() noexcept -> bool {
  std::uint32_t current = 0;
  const auto    settled = [&] {
    current = Hw::read32(regs::kGbpa);
    return (current & regs::kGbpaUpdate) == 0U;
  };
  if (!poll_until(typename Hw::Budget{kAckTimeoutUs}, settled)) {
    return false;
  }
  Hw::write32(regs::kGbpa, current | regs::kGbpaUpdate | regs::kGbpaAbort);
  return poll_until(typename Hw::Budget{kAckTimeoutUs}, settled);
}

// Producer side of the device-shared command queue: `entries` is the ring (1 << queue.log2_entries) and `queue`
// mirrors CMDQ_PROD under the caller's lock; its consumer field is a per-submit CMDQ_CONS snapshot.
template <typename Hw>
struct CommandRing {
  std::span<arch::smmuv3::CommandEntry> entries;
  arch::smmuv3::QueueState              queue{};

  // Wait for the device to consume everything published so far. A consumer
  // error latches the queue, so it is a failure rather than a retry.
  [[nodiscard]] auto wait_idle() noexcept -> bool {
    std::uint32_t consumer = 0;
    const bool    answered = poll_until(typename Hw::Budget{kAckTimeoutUs}, [&] {
      consumer = Hw::read32(regs::kCmdqCons);
      return (consumer & regs::kCmdqConsErrorMask) != 0U || (consumer & queue.pointer_mask()) == queue.producer;
    });
    if (!answered || (consumer & regs::kCmdqConsErrorMask) != 0U) {
      return false;
    }
    Hw::acquire_memory();
    return true;
  }

  // Append `commands` plus a trailing CMD_SYNC and wait for completion, so
  // the caller may assume the effects are visible on return. The whole batch
  // is staged first, so a refused one leaves the mirror where the device
  // still sees it.
  [[nodiscard]] auto submit(std::span<const arch::smmuv3::CommandEntry> commands) noexcept -> bool {
    if (commands.size() + 1U > entries.size() || !wait_idle()) {
      return false;
    }

    arch::smmuv3::QueueState staged = queue;
    staged.consumer                 = Hw::read32(regs::kCmdqCons) & queue.pointer_mask();
    for (const arch::smmuv3::CommandEntry& command : commands) {
      entries[staged.producer_index()] = command;
      if (!staged.try_produce()) {
        return false;
      }
    }
    entries[staged.producer_index()] = arch::smmuv3::make_command_sync();
    if (!staged.try_produce()) {
      return false;
    }

    Hw::publish_memory();
    queue = staged;
    Hw::write32(regs::kCmdqProd, queue.producer);
    return wait_idle();
  }
};

// Which bring-up step failed; the glue maps this onto its own diagnostics.
enum class BringUpStep : std::uint8_t {
  kNone,
  kGbpa,
  kDisable,
  kCommandQueue,
  kStreamInvalidation,
  kTlbInvalidation,
  kEventQueue,
  kIrqEnable,
  kEnable,
};

// Park the device before its structures are (re)built: no bypass, no
// interrupts, translation off.
template <typename Hw>
[[nodiscard]] auto shut_down() noexcept -> BringUpStep {
  if (!block_bypass<Hw>()) {
    return BringUpStep::kGbpa;
  }
  if (!write_synced<Hw>(regs::kIrqCtrl, regs::kIrqAck, 0) || !write_synced<Hw>(regs::kCr0, regs::kCr0Ack, 0)) {
    return BringUpStep::kDisable;
  }
  return BringUpStep::kNone;
}

// Publish the stream table and both queues, then invalidate every stale
// configuration and translation the device may still hold. Stops short of
// enabling faults so the caller can route the GIC SPIs first.
template <typename Hw>
[[nodiscard]] auto bring_up_translation(CommandRing<Hw>& ring, const RuntimeLayout& layout,
                                        std::uint32_t stream_count) noexcept -> BringUpStep {
  Hw::write32(regs::kCr1, regs::kCr1Cacheable);
  Hw::write32(regs::kCr2, regs::kCr2Protected);
  Hw::write64(regs::kStrtabBase, regs::stream_table_base(layout.stream_table_pa));
  Hw::write32(regs::kStrtabBaseCfg, regs::stream_table_config(layout.sid_bits));
  Hw::write64(regs::kCmdqBase, regs::queue_base(layout.command_queue_pa, layout.command_log2));
  Hw::write32(regs::kCmdqProd, 0);
  Hw::write32(regs::kCmdqCons, 0);

  std::uint32_t enables = regs::kCr0CmdqEnable;
  if (!write_synced<Hw>(regs::kCr0, regs::kCr0Ack, enables)) {
    return BringUpStep::kCommandQueue;
  }
  // Batched invalidation: the queue holds capacity-1 commands plus the
  // trailing CMD_SYNC, so all streams take a few sync round-trips instead of
  // one per SID.
  const std::size_t batch_limit = std::min(kMaxCommandBatch, ring.entries.size() - 1U);
  std::array<arch::smmuv3::CommandEntry, kMaxCommandBatch> invalidations{};
  for (std::uint32_t sid = 0; sid < stream_count;) {
    std::size_t batch = 0;
    for (; batch < batch_limit && sid < stream_count; ++batch, ++sid) {
      invalidations[batch] = arch::smmuv3::make_cfgi_ste(sid);
    }
    if (!ring.submit(std::span{invalidations.data(), batch})) {
      return BringUpStep::kStreamInvalidation;
    }
  }
  const std::array<arch::smmuv3::CommandEntry, 1> initial_tlb_invalidation{arch::smmuv3::make_tlbi_nsnh_all()};
  if (!ring.submit(initial_tlb_invalidation)) {
    return BringUpStep::kTlbInvalidation;
  }

  Hw::write64(regs::kEvtqBase, regs::queue_base(layout.event_queue_pa, layout.event_log2));
  Hw::write32(regs::kEvtqProd, 0);
  Hw::write32(regs::kEvtqCons, 0);
  enables |= regs::kCr0EvtqEnable;
  if (!write_synced<Hw>(regs::kCr0, regs::kCr0Ack, enables) || !write_synced<Hw>(regs::kIrqCtrl, regs::kIrqAck, 0)) {
    return BringUpStep::kEventQueue;
  }

  // Errors raised while the device was still unconfigured are stale; ack
  // them so the first real GERROR interrupt is meaningful.
  const std::uint32_t stale_error = Hw::read32(regs::kGerror);
  Hw::write32(regs::kGerrorN, stale_error);
  return BringUpStep::kNone;
}

// Final step: arm the fault interrupts and turn translation on.
template <typename Hw>
[[nodiscard]] auto enable_faults() noexcept -> BringUpStep {
  if (!write_synced<Hw>(regs::kIrqCtrl, regs::kIrqAck, regs::kFaultIrqs)) {
    return BringUpStep::kIrqEnable;
  }
  if (!write_synced<Hw>(regs::kCr0, regs::kCr0Ack, regs::kEnabledCr0)) {
    return BringUpStep::kEnable;
  }
  return BringUpStep::kNone;
}

struct DrainStats {
  std::size_t processed = 0;
  bool        corrupt   = false;
  bool        overflow  = false;
};

// Walk every event the device published, handing each raw record to
// `on_event`, then release the consumed slots. `consumer` is the caller's
// mirror of EVTQ_CONS and is only advanced once the walk finished.
template <typename Hw, typename OnEvent>
[[nodiscard]] auto drain_events(std::span<const arch::smmuv3::EventRecord> queue_memory, std::uint8_t log2_entries,
                                std::uint32_t& consumer, OnEvent&& on_event) noexcept -> DrainStats {
  DrainStats               stats{};
  arch::smmuv3::QueueState queue{
      .log2_entries = log2_entries,
      .producer     = Hw::read32(regs::kEvtqProd),
      .consumer     = consumer,
  };
  if (!queue.consistent()) {
    stats.corrupt = true;
    return stats;
  }

  Hw::acquire_memory();
  while (!queue.empty()) {
    ++stats.processed;
    on_event(queue_memory[queue.consumer_index()]);
    if (!queue.try_consume()) {
      break;
    }
  }

  if (arch::smmuv3::event_overflow_pending(queue)) {
    stats.overflow = true;
    arch::smmuv3::acknowledge_event_overflow(queue);
  }
  consumer = queue.consumer;
  // Advancing EVTQ_CONS frees those slots for the SMMU to overwrite:
  // the reads above must be complete first. The mirror of the barrier
  // submit() uses before publishing CMDQ_PROD.
  Hw::publish_memory();
  Hw::write32(regs::kEvtqCons, consumer);
  return stats;
}

} // namespace nova::drivers::smmuv3
