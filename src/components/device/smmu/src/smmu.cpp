#include "smmu/smmu.hpp"

#include "console_mux/console_mux.hpp"
#include "contracts/dma_fault.hpp"
#include "hal/console.hpp"
#include "hal/gic.hpp"
#include "hal/panic.hpp"
#include "hal/smmu.hpp"
#include "hal/trace.hpp"
#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/arch/smmuv3/capabilities.hpp"
#include "nova/arch/smmuv3/command.hpp"
#include "nova/arch/smmuv3/event.hpp"
#include "nova/arch/smmuv3/queue.hpp"
#include "nova/arch/smmuv3/regs.hpp"
#include "nova/arch/smmuv3/ste.hpp"
#include "nova/arch/vmsa/stage2_builder.hpp"
#include "nova/bounded_vec.hpp"
#include "nova/sync.hpp"
#include "smmu/dma_table_model.hpp"
#include "smmu/fault_model.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace nova::smmu {
namespace {

using namespace std::literals;
using namespace arch::smmuv3;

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

using DmaTableSet = arch::stage2::TableSet<1, kDmaL3PoolSize>;

struct Charged {
  EventType     type;
  std::uint64_t address; // the one the device asked for
  DmaFaultCall  call;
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
std::uint32_t  g_event_cons = 0;

hw::CommandRing<hw::Frame> g_commands{
    .entries = g_command_queue,
    .queue   = {.log2_entries = kCommandQueueLog2},
};

[[noreturn]] void fail_init(hw::RuntimeError error, std::uint32_t idr0, std::uint32_t idr1,
                            std::uint32_t idr5) noexcept {
  panic::fail("smmu initialization failed: ", hw::runtime_error_name(error), " idr0=0x", console::Hex{idr0}, " idr1=0x",
              console::Hex{idr1}, " idr5=0x", console::Hex{idr5});
}

[[noreturn]] void fail_init(std::string_view reason) noexcept {
  panic::fail("smmu initialization failed: ", reason);
}

template <typename... Parts>
[[noreturn]] void fail_runtime(Parts... reason) noexcept {
  panic::fail("smmu isolation failure: ", reason...);
}

// Init diagnostics for every register step of the bring-up sequence.
[[nodiscard]] constexpr auto bring_up_reason(hw::BringUpStep step) noexcept -> std::string_view {
  switch (step) {
  case hw::BringUpStep::kNone:
    return "none"sv;
  case hw::BringUpStep::kGbpa:
    return "GBPA timeout"sv;
  case hw::BringUpStep::kDisable:
    return "disable timeout"sv;
  case hw::BringUpStep::kCommandQueue:
    return "command queue timeout"sv;
  case hw::BringUpStep::kStreamInvalidation:
    return "stream cache invalidation"sv;
  case hw::BringUpStep::kTlbInvalidation:
    return "translation cache invalidation"sv;
  case hw::BringUpStep::kEventQueue:
    return "event queue timeout"sv;
  case hw::BringUpStep::kIrqEnable:
  case hw::BringUpStep::kEnable:
    return "enable timeout"sv;
  }
  return "unknown"sv;
}

// Every guest's DMA tables and context; every assigned stream starts out refused.
[[nodiscard]] auto build_dma_contexts() noexcept -> bool {
  for (std::size_t i = 0; const auto vm = vm_id(i); ++i) {
    DmaTableSet&               set    = g_dma_tables[*vm];
    arch::stage2::Stage2Tables tables = arch::stage2::tables_of(set);
    if (!build_dma_table(tables, guest_of(*vm))) {
      return false;
    }
    g_contexts[*vm] = {.vmid = guest_of(*vm).vmid, .root_pa = reinterpret_cast<std::uint64_t>(&set.l1)};
  }

  for (const dma::Stream& stream : dma::stream_table()) {
    g_stream_table[stream.id] = make_abort_ste();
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
  for (const dma::Stream& stream : dma::stream_table()) {
    if (served && stream.owner == vm && !abort_stream(stream.id, g_contexts[vm].vmid)) {
      fail_runtime("block");
    }
  }
  return served;
}

// A fault is charged once: it blocks the VM it belongs to, and one blocked already has no instance to answer.
[[nodiscard]] auto charge(VmId vm, std::uint32_t stream_id) noexcept -> std::optional<DmaFaultCall> {
  sync::Guard                        guard{g_domain_lock};
  const std::optional<std::uint64_t> instance = block_locked(vm);
  return instance ? std::optional{DmaFaultCall{.vm = vm, .instance = *instance, .stream_id = stream_id}} : std::nullopt;
}

// A fault on a stream a VM owns is charged to that VM's diagnostic budget. SIDs are hardware-fixed and every
// device a guest reaches has an owner, so an unowned stream's fault is none a guest can cause: printed whole.
void log_fault(const DecodedEvent& event, std::optional<VmId> vm) noexcept {
  const auto type   = console::Hex{static_cast<std::uint8_t>(event.type)};
  const auto sid    = console::Dec{event.stream_id};
  const auto report = [&](auto... where) noexcept {
    if (vm) {
      console_mux::guest_diag(*vm, "smmu", "fault type=0x", type, " sid=", sid, where...);
    } else {
      console::line("[smmu] unowned fault type=0x", type, " sid=", sid, where..., "\n");
    }
  };
  if (event.input_address && event.ipa) {
    report(" iova=0x", console::Hex{*event.input_address}, " ipa=0x", console::Hex{*event.ipa});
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
  FaultBatch           batch{};
  const hw::DrainStats stats = hw::drain_events<hw::Frame>(
      g_event_queue, kEventQueueLog2, g_event_cons, [&batch](const EventRecord& record) noexcept {
        const DecodedEvent        event   = decode_event(record);
        const std::optional<VmId> owner   = dma::stream_owner(dma::stream_table(), event.stream_id);
        const Verdict             verdict = judge(event.type, owner.has_value());
        if (verdict == Verdict::kIntegrity) { // said whole: a guest's print budget must not hide it
          fail_runtime("event type=0x", console::Hex{static_cast<std::uint8_t>(event.type)},
                       " sid=", console::Dec{event.stream_id}, " iova=0x",
                       console::Hex{event.input_address.value_or(0)}, " fetch=0x",
                       console::Hex{event.fetch_address.value_or(0)});
        }
        log_fault(event, owner);
        if (owner && verdict == Verdict::kQuarantine) {
          if (const std::optional<DmaFaultCall> call = charge(*owner, event.stream_id)) {
            static_cast<void>(batch.charged.push(
                {.type = event.type, .address = event.input_address.value_or(0), .call = *call})); // one per queue slot
          }
        }
      });
  if (stats.corrupt) {
    fail_runtime("event queue pointers");
  }
  if (stats.overflow) {
    console::line("[smmu] event queue overflow\n");
  }
  batch.processed = stats.processed;
  return batch;
}

void dispatch_faults(const FaultBatch& batch) noexcept {
  for (auto [type, address, call] : batch.charged.span()) {
    static_assert(kStreamCount - 1 <= NOVA_TRACE_PAIR_A_MASK, "an owned stream is one the table covers");
    trace_emit(NOVA_TRACE_EV_SMMU_FAULT,
               trace::pair_a(static_cast<std::uint16_t>(call.stream_id), static_cast<std::uint16_t>(type)), address,
               trace::pair(static_cast<std::uint32_t>(call.vm.raw()), static_cast<std::uint32_t>(call.instance)));
    cib::service<DmaFaultService>(&call);
    if (!call.handled) {
      console::line("[smmu] DMA fault recovery unavailable\n");
    }
  }
}

} // namespace

void init() noexcept {
  const std::uint32_t idr0 = hw::Frame::read32(kIdr0);
  const std::uint32_t idr1 = hw::Frame::read32(kIdr1);
  const std::uint32_t idr5 = hw::Frame::read32(kIdr5);
  if (idr0 == 0U && idr1 == 0U && idr5 == 0U) {
    fail_init("device unavailable");
  }

  if (const hw::BringUpStep step = hw::shut_down<hw::Frame>(); step != hw::BringUpStep::kNone) {
    fail_init(bring_up_reason(step));
  }

  const hw::RuntimeLayout layout{
      .stream_table_pa  = reinterpret_cast<std::uint64_t>(g_stream_table.data()),
      .command_queue_pa = reinterpret_cast<std::uint64_t>(g_command_queue.data()),
      .event_queue_pa   = reinterpret_cast<std::uint64_t>(g_event_queue.data()),
      .sid_bits         = dma::kStreamIdBits,
      .command_log2     = kCommandQueueLog2,
      .event_log2       = kEventQueueLog2,
  };
  const Capabilities     caps  = decode_capabilities(idr0, idr1, idr5);
  const hw::RuntimeError error = hw::validate_capabilities(caps, layout);
  if (error != hw::RuntimeError::kNone) {
    fail_init(error, idr0, idr1, idr5);
  }

  g_stream_table.fill(StreamTableEntry{});
  g_command_queue.fill(CommandEntry{});
  g_event_queue.fill(EventRecord{});
  g_commands.queue.producer = 0;
  g_event_cons              = 0;
  if (!build_dma_contexts()) {
    fail_init("DMA contexts");
  }
  hw::Frame::publish_memory();

  if (const hw::BringUpStep step =
          hw::bring_up_translation(g_commands, layout, static_cast<std::uint32_t>(kStreamCount));
      step != hw::BringUpStep::kNone) {
    fail_init(bring_up_reason(step));
  }

  if (!gic::enable_spi(hw::kEventIntid, cpu::kBootCpu, gic::SpiTrigger::kEdge) ||
      !gic::enable_spi(hw::kErrorIntid, cpu::kBootCpu, gic::SpiTrigger::kEdge)) {
    fail_init("interrupt routing");
  }

  if (const hw::BringUpStep step = hw::enable_faults<hw::Frame>(); step != hw::BringUpStep::kNone) {
    fail_init(bring_up_reason(step));
  }

  console::line("[smmu] stage-2 isolation active\n");
}

void attach_vm(VmId vm, std::uint64_t instance) noexcept {
  sync::Guard guard{g_domain_lock};
  for (const dma::Stream& stream : dma::stream_table()) {
    if (stream.owner == vm && !install_stream(stream.id, g_contexts[vm])) {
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
  FaultBatch batch{};
  {
    sync::Guard guard{g_event_lock};
    batch = drain_event_queue();
  }
  dispatch_faults(batch);
  return batch.processed;
}

namespace {

void on_event(const IrqCall& /*call*/) noexcept {
  static_cast<void>(poll_events()); // the count is the preflight probe's question, not the IRQ's
}

// Every global error is about a queue or register EL2 programmed, so past it no fault is sure to be reported.
void on_global_error(const IrqCall& /*call*/) noexcept {
  const std::uint32_t active = hw::Frame::read32(kGerror) ^ hw::Frame::read32(kGerrorN);
  if (active != 0U) {
    fail_runtime("global error=0x", console::Hex{active});
  }
}

} // namespace

} // namespace nova::smmu

namespace nova {

// What each device stream is allowed to do. Published rather than read
// once with the tables it points at: a fault blocks a stream, and
// this entry is the one that changes.
void smmu_component::telemetry(TelemetryCall* call) noexcept {
  call->declare(smmu::g_stream_table);
}

void smmu_component::irq_routes(RouteCall<IrqRoutes>* call) noexcept {
  call->declare(smmu::hw::kEventIntid, &smmu::on_event);
  call->declare(smmu::hw::kErrorIntid, &smmu::on_global_error);
}

} // namespace nova
