#include "smmu/smmu.hpp"

#include "console_mux/console_mux.hpp"
#include "contracts/dma_fault.hpp"
#include "core_mmu/stage2_builder.hpp"
#include "hal/console.hpp"
#include "hal/gic.hpp"
#include "hal/panic.hpp"
#include "hal/smmu.hpp"
#include "hal/trace.hpp"
#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/arch/granule.hpp"
#include "nova/arch/smmuv3/regs.hpp"
#include "nova/bounded_vec.hpp"
#include "nova/sync.hpp"
#include "smmu/command_model.hpp"
#include "smmu/dma_table_model.hpp"
#include "smmu/fault_model.hpp"
#include "smmu/hw_driver.hpp"
#include "smmu/runtime_model.hpp"
#include "smmu/ste_model.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace nova::smmu {
namespace {

using namespace std::literals;

inline constexpr std::uint8_t kCommandQueueLog2 = 4;
inline constexpr std::uint8_t kEventQueueLog2   = 4;
inline constexpr std::size_t  kStreamCount      = std::size_t{1} << dma::kStreamIdBits;
inline constexpr std::size_t  kCommandCount     = std::size_t{1} << kCommandQueueLog2;
inline constexpr std::size_t  kEventCount       = std::size_t{1} << kEventQueueLog2;
inline constexpr std::size_t  kDmaL3PoolSize    = 2;

// The ring pointers carry one wrap bit above the index; past that depth
// producer and consumer stop being distinguishable and every queue
// operation refuses, so a depth this large is refused here instead.
static_assert(kCommandQueueLog2 <= kMaxQueueLog2Entries && kEventQueueLog2 <= kMaxQueueLog2Entries,
              "the configured queue depths are representable by the ring pointers");

inline constexpr std::size_t kStreamTableAlign  = kStreamCount * kStreamTableEntryBytes;
inline constexpr std::size_t kCommandQueueAlign = kCommandCount * sizeof(CommandEntry);
inline constexpr std::size_t kEventQueueAlign   = kEventCount * sizeof(EventRecord);

struct alignas(arch::kPageSize) DmaTableSet {
  mmu::Table                             l1;
  std::array<mmu::Table, 1>              l2_pool;
  std::array<mmu::Table, kDmaL3PoolSize> l3_pool;
};
static_assert(sizeof(DmaTableSet) % arch::kPageSize == 0);

struct Charged {
  StreamFault  fault;
  DmaFaultCall call;
};
struct FaultBatch {
  BoundedVec<Charged, kEventCount> charged;
  std::size_t                      processed = 0;
};

alignas(kStreamTableAlign) std::array<StreamTableEntry, kStreamCount> g_stream_table{};
alignas(kCommandQueueAlign) std::array<CommandEntry, kCommandCount> g_command_queue{};
alignas(kEventQueueAlign) std::array<EventRecord, kEventCount> g_event_queue{};

DomainArray<VmId, DmaTableSet>        g_dma_tables;
DomainArray<VmId, TranslationContext> g_contexts;
// The instance each VM's streams translate for; none while they abort.
DomainArray<VmId, std::optional<std::uint64_t>> g_served;
// Serializes domain state AND the command queue producer: every
// g_commands.submit caller (attach, block) already holds it,
// and init() runs single-core before guests exist. A submit outside
// this lock would corrupt the ring producer silently.
sync::SpinLock g_domain_lock;
sync::SpinLock g_event_lock;
bool           g_enabled    = false;
std::uint32_t  g_event_cons = 0;

CommandRing<hw::Frame> g_commands{
    .entries = g_command_queue,
    .queue   = {.log2_entries = kCommandQueueLog2},
};

[[noreturn]] void fail_init(RuntimeError error, std::uint32_t idr0, std::uint32_t idr1, std::uint32_t idr5) noexcept {
  panic::fail("smmu initialization failed: ", runtime_error_name(error), " idr0=0x", console::Hex{idr0}, " idr1=0x",
              console::Hex{idr1}, " idr5=0x", console::Hex{idr5});
}

[[noreturn]] void fail_init(std::string_view reason) noexcept {
  panic::fail("smmu initialization failed: ", reason);
}

[[noreturn]] void fail_runtime(std::string_view reason) noexcept {
  panic::fail("smmu isolation failure: ", reason);
}

// Init diagnostics for every register step of the bring-up sequence.
[[nodiscard]] constexpr auto bring_up_reason(BringUpStep step) noexcept -> std::string_view {
  switch (step) {
  case BringUpStep::kNone:
    return "none"sv;
  case BringUpStep::kGbpa:
    return "GBPA timeout"sv;
  case BringUpStep::kDisable:
    return "disable timeout"sv;
  case BringUpStep::kCommandQueue:
    return "command queue timeout"sv;
  case BringUpStep::kStreamInvalidation:
    return "stream cache invalidation"sv;
  case BringUpStep::kTlbInvalidation:
    return "translation cache invalidation"sv;
  case BringUpStep::kEventQueue:
    return "event queue timeout"sv;
  case BringUpStep::kIrqEnable:
  case BringUpStep::kEnable:
    return "enable timeout"sv;
  }
  return "unknown"sv;
}

// Every guest's DMA tables and context; every assigned stream starts out refused.
[[nodiscard]] auto build_dma_contexts() noexcept -> bool {
  for (std::size_t i = 0; const auto vm = vm_id(i); ++i) {
    DmaTableSet& set = g_dma_tables[*vm];

    const std::array<std::uint64_t, 1> l2_pas{
        reinterpret_cast<std::uint64_t>(&set.l2_pool[0]),
    };
    std::array<std::uint64_t, kDmaL3PoolSize> l3_pas{};
    for (std::size_t page = 0; page < kDmaL3PoolSize; ++page) {
      l3_pas[page] = reinterpret_cast<std::uint64_t>(&set.l3_pool[page]);
    }
    mmu::Stage2Tables tables{
        .l1          = &set.l1,
        .l2_pool     = set.l2_pool,
        .l2_pool_pas = l2_pas,
        .l3_pool     = set.l3_pool,
        .l3_pool_pas = l3_pas,
    };
    if (!build_dma_table(tables, guest_of(*vm))) {
      return false;
    }
    g_contexts[*vm] = {.vmid = guest_of(*vm).vmid, .root_pa = reinterpret_cast<std::uint64_t>(&set.l1)};
  }

  for (const dma::Assignment& assignment : dma::assignment_table()) {
    g_stream_table[assignment.stream_id] = make_abort_ste();
  }
  hw::Frame::publish_memory();
  return true;
}

[[nodiscard]] auto abort_stream(std::uint32_t stream_id, std::uint16_t vmid) noexcept -> bool {
  // The stream losing its route, recorded before the write like the
  // attach below: the submit that follows can still fail, so what is
  // witnessed either way is the intent.
  trace_emit(NOVA_TRACE_EV_SMMU_ABORT, stream_id, vmid);

  g_stream_table[stream_id][0] = make_abort_ste()[0];
  hw::Frame::publish_memory();
  const std::array commands{make_cfgi_ste(stream_id), make_tlbi_s12_vmall(vmid)};
  return g_commands.submit(commands);
}

// SMMUv3 §3.21: a valid STE (the abort STE is one) is not rewritten in place. Take it invalid, invalidate
// the config cache, fill the body, then make it valid and invalidate again.
[[nodiscard]] auto install_stream(std::uint32_t stream_id, const TranslationContext& context) noexcept -> bool {
  const StreamTableEntry entry = make_stage2_ste(context);
  // The route from this stream to memory, as it is established. The
  // walk itself is the SMMU's, in hardware with no instruction to
  // record; this is the moment its tables become these.
  trace_emit(NOVA_TRACE_EV_SMMU_ATTACH, stream_id, context.root_pa, context.vmid);

  g_stream_table[stream_id][0] = 0; // V=0
  hw::Frame::publish_memory();
  const std::array<CommandEntry, 1> invalidate{make_cfgi_ste(stream_id)};
  if (!g_commands.submit(invalidate)) {
    return false;
  }

  for (std::size_t i = 1; i < entry.size(); ++i) {
    g_stream_table[stream_id][i] = entry[i];
  }
  hw::Frame::publish_memory();
  g_stream_table[stream_id][0] = entry[0];
  hw::Frame::publish_memory();

  const std::array commands{make_cfgi_ste(stream_id), make_tlbi_s12_vmall(context.vmid)};
  return g_commands.submit(commands);
}

// Under g_domain_lock: every stream of the VM aborts. The instance they served, none when they already did.
auto block_locked(VmId vm) noexcept -> std::optional<std::uint64_t> {
  const std::optional<std::uint64_t> served = std::exchange(g_served[vm], std::nullopt);
  for (const dma::Assignment& assignment : dma::assignment_table()) {
    if (served && assignment.vm == vm && !abort_stream(assignment.stream_id, g_contexts[vm].vmid)) {
      fail_runtime("block");
    }
  }
  return served;
}

// A fault is charged once: it blocks the VM it belongs to, and a blocked or unowned stream has no one to answer.
[[nodiscard]] auto charge(std::uint32_t stream_id) noexcept -> std::optional<DmaFaultCall> {
  const std::optional<VmId> vm = dma::stream_owner(dma::assignment_table(), stream_id);
  if (!vm) {
    return std::nullopt;
  }
  sync::Guard                        guard{g_domain_lock};
  const std::optional<std::uint64_t> instance = block_locked(*vm);
  return instance ? std::optional{DmaFaultCall{.vm = *vm, .instance = *instance, .stream_id = stream_id}}
                  : std::nullopt;
}

// A fault on a stream a VM owns is charged to that VM's diagnostic budget. SIDs are hardware-fixed and every
// device a guest reaches has an owner, so an unowned stream's fault is none a guest can cause: printed whole.
void log_fault(const DecodedEvent& event) noexcept {
  const auto                type   = console::Hex{static_cast<std::uint8_t>(event.type)};
  const auto                sid    = console::Dec{event.stream_id};
  const std::optional<VmId> vm     = dma::stream_owner(dma::assignment_table(), event.stream_id);
  const auto                report = [&](auto... where) noexcept {
    if (vm) {
      console_mux::guest_diag(*vm, "smmu", "fault type=0x", type, " sid=", sid, where...);
    } else {
      console::line("[smmu] unowned fault type=0x", type, " sid=", sid, where..., "\n");
    }
  };
  // The address the record carries, whichever one it is: a fault is only actionable if it says where.
  const auto address = console::Hex{stream_fault(event).address};
  if (event.has_input_address && event.has_ipa) {
    report(" iova=0x", address, " ipa=0x", console::Hex{event.ipa});
  } else if (event.has_input_address || event.has_fetch_address) {
    report(event.has_input_address ? " iova=0x" : " fetch=0x", address);
  } else if (!event.known) {
    report(" raw=", console::Hex{event.raw[0]}, ":", console::Hex{event.raw[1]}, ":", console::Hex{event.raw[2]}, ":",
           console::Hex{event.raw[3]});
  } else {
    report();
  }
}

// Under g_event_lock, charges included: an attach polls first, so no fault of an earlier instance is still on its
// way to be charged to the next one.
[[nodiscard]] auto drain_event_queue() noexcept -> FaultBatch {
  FaultBatch       batch{};
  const DrainStats stats = drain_events<hw::Frame>(
      g_event_queue, kEventQueueLog2, g_event_cons, [&batch](const EventRecord& record) noexcept {
        const DecodedEvent event = decode_event(record);
        log_fault(event);
        if (requires_quarantine(event)) {
          if (const std::optional<DmaFaultCall> call = charge(event.stream_id)) {
            static_cast<void>(batch.charged.push({.fault = stream_fault(event), .call = *call})); // one per queue slot
          }
        }
      });
  if (stats.corrupt) {
    console::line("[smmu] corrupt event queue pointers\n");
    return batch;
  }
  if (stats.overflow) {
    console::line("[smmu] event queue overflow\n");
  }
  batch.processed = stats.processed;
  return batch;
}

void dispatch_faults(const FaultBatch& batch) noexcept {
  for (auto [fault, call] : batch.charged.span()) {
    static_assert(kStreamCount - 1 <= NOVA_TRACE_PAIR_A_MASK, "an owned stream is one the table covers");
    trace_emit(NOVA_TRACE_EV_SMMU_FAULT,
               trace::pair_a(static_cast<std::uint16_t>(fault.stream_id), static_cast<std::uint16_t>(fault.type)),
               fault.address,
               trace::pair(static_cast<std::uint32_t>(call.vm.raw()), static_cast<std::uint32_t>(call.instance)));
    cib::service<DmaFaultService>(&call);
    if (!call.handled) {
      console::line("[smmu] DMA fault recovery unavailable\n");
    }
  }
}

void acknowledge_global_error() noexcept {
  const std::uint32_t error  = hw::Frame::read32(regs::kGerror);
  const std::uint32_t active = error ^ hw::Frame::read32(regs::kGerrorN);
  hw::Frame::write32(regs::kGerrorN, error);

  console::line("[smmu] global error=0x", console::Hex{active}, "\n");
}

} // namespace

void init() noexcept {
  const std::uint32_t idr0 = hw::Frame::read32(regs::kIdr0);
  const std::uint32_t idr1 = hw::Frame::read32(regs::kIdr1);
  const std::uint32_t idr5 = hw::Frame::read32(regs::kIdr5);
  if (idr0 == 0U && idr1 == 0U && idr5 == 0U) {
    fail_init("device unavailable");
  }

  if (const BringUpStep step = shut_down<hw::Frame>(); step != BringUpStep::kNone) {
    fail_init(bring_up_reason(step));
  }

  const RuntimeLayout layout{
      .stream_table_pa  = reinterpret_cast<std::uint64_t>(g_stream_table.data()),
      .command_queue_pa = reinterpret_cast<std::uint64_t>(g_command_queue.data()),
      .event_queue_pa   = reinterpret_cast<std::uint64_t>(g_event_queue.data()),
      .sid_bits         = dma::kStreamIdBits,
      .command_log2     = kCommandQueueLog2,
      .event_log2       = kEventQueueLog2,
  };
  const Capabilities caps  = decode_capabilities(idr0, idr1, idr5);
  const RuntimeError error = validate_capabilities(caps, layout);
  if (error != RuntimeError::kNone) {
    fail_init(error, idr0, idr1, idr5);
  }

  g_stream_table.fill(StreamTableEntry{});
  g_command_queue.fill(CommandEntry{});
  g_event_queue.fill(EventRecord{});
  g_commands.ready          = false;
  g_commands.queue.producer = 0;
  g_enabled                 = false;
  g_event_cons              = 0;
  if (!build_dma_contexts()) {
    fail_init("DMA contexts");
  }
  hw::Frame::publish_memory();

  if (const BringUpStep step = bring_up_translation(g_commands, layout, static_cast<std::uint32_t>(kStreamCount));
      step != BringUpStep::kNone) {
    fail_init(bring_up_reason(step));
  }

  if (!gic::enable_spi(hw::kEventIntid, cpu::kBootCpu, gic::SpiTrigger::kEdge) ||
      !gic::enable_spi(hw::kCommandIntid, cpu::kBootCpu, gic::SpiTrigger::kEdge) ||
      !gic::enable_spi(hw::kErrorIntid, cpu::kBootCpu, gic::SpiTrigger::kEdge)) {
    fail_init("interrupt routing");
  }

  if (const BringUpStep step = enable_faults<hw::Frame>(); step != BringUpStep::kNone) {
    fail_init(bring_up_reason(step));
  }

  g_enabled = true;
  console::line("[smmu] stage-2 isolation active\n");
}

void attach_vm(VmId vm, std::uint64_t instance) noexcept {
  sync::Guard guard{g_domain_lock};
  for (const dma::Assignment& assignment : dma::assignment_table()) {
    if (assignment.vm == vm && !install_stream(assignment.stream_id, g_contexts[vm])) {
      fail_runtime("attach");
    }
  }
  g_served[vm] = instance;
}

void block_vm(VmId vm) noexcept {
  sync::Guard guard{g_domain_lock};
  static_cast<void>(block_locked(vm)); // blocked already or just now: the caller's need is the same
}

auto poll_events() noexcept -> std::size_t {
  if (!g_enabled) {
    return 0;
  }
  FaultBatch batch{};
  {
    sync::Guard guard{g_event_lock};
    batch = drain_event_queue();
  }
  dispatch_faults(batch);
  return batch.processed;
}

// What each device stream is allowed to do. Published rather than read
// once with the tables it points at: a fault blocks a stream, and
// this entry is the one that changes.
void telemetry(TelemetryCall* call) noexcept {
  call->declare(&g_stream_table, sizeof g_stream_table);
}

namespace {

void on_event(const IrqCall& /*call*/) noexcept {
  static_cast<void>(poll_events()); // the count is the preflight probe's question, not the IRQ's
}

void on_command_sync(const IrqCall& /*call*/) noexcept {
} // completion is polled; the edge needs only its EOI

void on_global_error(const IrqCall& /*call*/) noexcept {
  if (g_enabled) {
    acknowledge_global_error();
  }
}

} // namespace

void irq_routes(RouteCall<IrqRoutes>* call) noexcept {
  call->declare(hw::kEventIntid, &on_event);
  call->declare(hw::kCommandIntid, &on_command_sync);
  call->declare(hw::kErrorIntid, &on_global_error);
}

} // namespace nova::smmu
