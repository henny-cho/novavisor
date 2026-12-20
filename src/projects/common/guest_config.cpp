// Builds the runtime guest table from generated payload metadata and DTBs.

#include "guest_config.hpp"

#include "device_policy.hpp"
#include "dtb_parser/fdt_model.hpp"
#include "hal/board/active/board.hpp"
#include "hal/console.hpp"
#include "hal/panic.hpp"
#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/payload.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

// One generated record per configured guest. The binary pointer is null
// when the external loader compatibility mode is selected.
// Both symbols are emitted as assembly labels by the payload generator, so
// their spelling is a link-time contract rather than a naming choice.
// NOLINTBEGIN(readability-identifier-naming)
extern "C" {
extern const nova::payload::Metadata g_guest_payloads[];
extern const std::uint32_t           g_guest_payload_count;
}
// NOLINTEND(readability-identifier-naming)

namespace nova {
namespace {

// Entry [0] boots automatically; the rest stay off until a guest
// issues HVC_VM_START. Static affinity by slot: VMs 0/1 boot on
// core 0 (single-core demos unchanged), VMs 2/3 on core 1; VM 0's
// optional second vCPU lands on the other core so the boot slot can
// run SMP via PSCI CPU_ON.
constexpr std::array<std::array<std::uint8_t, kMaxVcpusPerVm>, kMaxGuests> kAffinity{{{0, 1}, {0, 0}, {1, 0}, {1, 1}}};
static_assert(kAffinity[0][0] == 0, "the boot guest belongs to the primary core");

std::array<GuestDescriptor, kMaxGuests> g_table{};
std::size_t                             g_count = 0;

// DMA-protected physical ranges, filled once the guest table is known
// (the pristine span depends on the configured window sizes). Zero
// count until then, so an early reader sees no claims rather than a
// half-built table.
std::array<dma::PhysicalRange, 3> g_protected_pa{};
std::size_t                       g_protected_pa_count = 0;

[[noreturn]] void panic_guest_config(std::size_t index) noexcept {
  panic::fail("embedded guest DTB ", console::Dec{index}, " invalid");
}

} // namespace

namespace project {

void init_guest_table() noexcept {
  const std::size_t count = g_guest_payload_count;
  if (count == 0 || count > kMaxGuests) {
    panic_guest_config(count);
  }
  // The generated authority table must describe exactly the configured guests, or nothing boots.
  if (generated::kGuestAuthority.size() != count) {
    panic::fail("guest authority table does not match the guest table");
  }
  const std::uint64_t configured = (std::uint64_t{1} << count) - 1U;
  std::uint64_t       load_pa    = board::active::kGuestPaBase;
  for (std::size_t i = 0; i < count; ++i) {
    const GuestAuthority& authority = generated::kGuestAuthority[i];
    if (((authority.manages | authority.ivc_peers) & ~configured) != 0U) {
      panic::fail("guest authority ", console::Dec{i}, " names an unconfigured VM");
    }
    const payload::Metadata&            metadata = g_guest_payloads[i];
    const std::span<const std::uint8_t> blob{metadata.dtb_start,
                                             static_cast<std::size_t>(metadata.dtb_end - metadata.dtb_start)};
    const fdt::GuestInfo                info = fdt::parse_guest(blob);
    // The DTB generator validated sizes and collisions at build time — a failure
    // here means the blob or the parser regressed, not the config.
    if (!info.ok || info.cpus > kMaxVcpusPerVm || info.mem_base != kGuestIpaBase || blob.size() > NOVA_GUEST_DTB_SIZE ||
        metadata.load_pa != load_pa || metadata.memory_size != info.mem_size || metadata.entry < kGuestIpaBase ||
        metadata.entry >= kGuestIpaBase + info.mem_size) {
      panic_guest_config(i);
    }
    g_table[i] = GuestDescriptor{
        .ipa_base         = kGuestIpaBase,
        .ipa_size         = info.mem_size,
        .load_pa          = metadata.load_pa,
        .entry_pc         = metadata.entry,
        .stack_top        = guest_dtb_ipa(info.mem_size),
        .vmid             = static_cast<std::uint16_t>(i + 1),
        .vcpus            = static_cast<std::uint8_t>(info.cpus),
        .cpu              = kAffinity[i],
        .uart             = info.has_uart ? UartKind::kVuart : UartKind::kNone,
        .auto_start       = info.autostart,
        .dtb              = blob.data(),
        .dtb_size         = static_cast<std::uint32_t>(blob.size()),
        .dtb_ipa          = guest_dtb_ipa(info.mem_size),
        .payload          = metadata.image,
        .payload_size     = metadata.image_size,
        .payload_checksum = metadata.checksum,
        .authority        = authority,
    };
    // Config-driven core assignment overrides the index-derived table. The DTB generator validated
    // the indices at build time; core_vcpu types each against the board at boot.
    if (info.has_affinity) {
      for (std::size_t v = 0; v < info.cpus; ++v) {
        g_table[i].cpu[v] = info.affinity[v];
      }
    }
    load_pa = align_up_pa(load_pa + info.mem_size);
  }
  g_count = count;

  // Everything below the guest window is hypervisor text/data; the IVC
  // page and the pristine snapshots are EL2-private reservations. The
  // pristine span uses the same packing rule as the snapshot copies.
  g_protected_pa = {
      dma::PhysicalRange{.base = 0, .size = NOVA_GUEST_IPA_BASE},
      dma::PhysicalRange{.base = board::active::kIvcShmPa, .size = NOVA_IVC_SHM_SIZE},
      dma::PhysicalRange{.base = board::active::kGuestPristinePa, .size = pristine_span(guest_table())},
  };
  g_protected_pa_count = g_protected_pa.size();
}

} // namespace project

auto guest_table() noexcept -> std::span<const GuestDescriptor> {
  return {g_table.data(), g_count};
}

auto guest_table_storage() noexcept -> std::span<const GuestDescriptor> {
  return g_table;
}

auto dma::assignment_table() noexcept -> std::span<const dma::Assignment> {
  return generated::kDmaAssignments;
}

auto dma::device_stream_table() noexcept -> std::span<const dma::DeviceStream> {
  return generated::kDeviceStreams;
}

auto dma::device_region_table() noexcept -> std::span<const dma::DeviceRegion> {
  return generated::kDeviceRegions;
}

auto dma::device_interrupt_table() noexcept -> std::span<const dma::DeviceInterrupt> {
  return generated::kDeviceInterrupts;
}

auto dma::device_capability_table() noexcept -> std::span<const dma::DeviceCapability> {
  return generated::kDeviceCapabilities;
}

auto dma::protected_pa_table() noexcept -> std::span<const dma::PhysicalRange> {
  return {g_protected_pa.data(), g_protected_pa_count};
}

} // namespace nova
