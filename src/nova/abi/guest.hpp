#pragma once

// Static per-guest configuration: the project defines guest_table() in one TU and components read it,
// so components never include projects/ headers.

#include "nova/abi/guest_layout.h"
#include "nova/index.hpp"
#include "nova/range.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace nova {

// Guest PA windows pack at NOVA_GUEST_PA_ALIGN: window i+1 starts at
// the aligned end of window i. The live PA packing (projects/common)
// and the pristine snapshot layout (guest_image) share this single rule.
[[nodiscard]] constexpr auto align_up_pa(std::uint64_t addr) noexcept -> std::uint64_t {
  return (addr + NOVA_GUEST_PA_ALIGN - 1) & ~static_cast<std::uint64_t>(NOVA_GUEST_PA_ALIGN - 1);
}

// Compile-time upper bound on guest_table() entries; sizes the static per-VM stores.
inline constexpr std::size_t kMaxGuests = NOVA_MAX_GUESTS;

// VCPUs per VM, fixed stride.
inline constexpr std::size_t kMaxVcpusPerVm = NOVA_MAX_VCPUS_PER_VM;
inline constexpr std::size_t kMaxVcpus      = kMaxGuests * kMaxVcpusPerVm;

// A VM, and one flat vCPU slot (kMaxVcpusPerVm per VM); per-VM state keys on vm_of(slot).
using VmId     = Index<struct VmTag, kMaxGuests>;
using VcpuSlot = Index<struct VcpuSlotTag, kMaxVcpus>;

// The slot space is exactly VMs x stride, so these conversions never leave their domain.
[[nodiscard]] constexpr auto vm_of(VcpuSlot slot) noexcept -> VmId {
  return VmId::quotient<kMaxVcpusPerVm>(slot);
}
[[nodiscard]] constexpr auto vcpu_of(VcpuSlot slot) noexcept -> std::size_t {
  return slot.raw() % kMaxVcpusPerVm;
}
[[nodiscard]] constexpr auto boot_slot(VmId vm) noexcept -> VcpuSlot {
  return VcpuSlot::scaled<kMaxVcpusPerVm>(vm);
}

static_assert(kMaxGuests <= 32, "a VM set is one bit per guest_table index in a u32");

// Cross-VM authority, one bit per guest_table index; empty grants nothing.
struct GuestAuthority {
  std::uint32_t manages   = 0;     // VMs this one may start (HVC_VM_START)
  std::uint32_t ivc_peers = 0;     // other VMs it may ring, mutual; every peer is on the IVC page too
  bool          ivc_page  = false; // maps the one IVC page, which every VM on it can read and write
};

// Declarative per-VM device policy: which UART (if any) the VM sees.
// Passthrough of the physical UART is a future kind — it needs a
// second Stage 2 device region and costs EL2 its own console.
enum class UartKind : std::uint8_t { kNone, kVuart };

struct GuestDescriptor {
  std::uint64_t ipa_base  = 0; // Stage 2 IPA window base (guest view; same for every guest)
  std::uint64_t ipa_size  = 0; // IPA window length in bytes
  std::uint64_t load_pa   = 0; // PA slot backing the window (Stage 2 output address)
  std::uint64_t entry_pc  = 0; // initial ELR_EL2 — EL1 entry point (IPA)
  std::uint64_t stack_top = 0; // initial SP_EL1 (IPA)
  std::uint16_t vmid      = 0; // VTTBR_EL2 VMID tag (0 is reserved — never valid here)
  std::uint8_t  vcpus     = 1; // execution contexts sharing this VM's Stage 2 window

  // Static affinity per vCPU: the physical core each one runs on. A
  // vCPU executes only there; all its state is owned by that core.
  std::array<std::uint8_t, kMaxVcpusPerVm> cpu{};

  UartKind uart = UartKind::kNone; // vuart claims the PL011 frame only when set

  // Boot vCPU 0 at machine start without a guest-issued HVC_VM_START.
  // Entry [0] always boots regardless (it is the machine's reason to
  // exist); this flag brings up the other VMs of a multi-OS config.
  bool auto_start = false;

  // Configuration blob (FDT) embedded in the hypervisor image. Copied
  // to dtb_ipa before the pristine snapshot (so warm reset restores it
  // with the image) and handed to the boot vCPU in x0 — the Linux boot
  // protocol shape. Secondary vCPUs keep the PSCI context_id contract.
  const std::uint8_t* dtb      = nullptr;
  std::uint32_t       dtb_size = 0;
  std::uint64_t       dtb_ipa  = 0;

  // Optional binary embedded in the hypervisor image. A zero size keeps
  // compatibility with an external loader.
  const std::uint8_t* payload          = nullptr;
  std::uint64_t       payload_size     = 0;
  std::uint32_t       payload_checksum = 0;

  GuestAuthority authority{};

  [[nodiscard]] constexpr auto may_start(VmId vm) const noexcept -> bool {
    return ((authority.manages >> vm.raw()) & 1U) != 0U;
  }
  [[nodiscard]] constexpr auto may_ring(VmId vm) const noexcept -> bool {
    return ((authority.ivc_peers >> vm.raw()) & 1U) != 0U;
  }
  [[nodiscard]] constexpr auto maps_ivc() const noexcept -> bool { return authority.ivc_page; }

  // True when [ipa, ipa + len) lies fully inside the guest window. Any
  // len answers: one past the window is out of bounds however large the
  // request, so a guest cannot aim a buffer at hypervisor memory by
  // asking for more than the window holds.
  [[nodiscard]] constexpr auto contains(std::uint64_t ipa, std::uint64_t len) const noexcept -> bool {
    return range_contains(ipa_base, ipa_size, ipa, len);
  }

  // Translate a window IPA to the backing PA (EL2 runs with a flat view
  // of physical memory). Valid only for addresses inside the window.
  [[nodiscard]] constexpr auto to_pa(std::uint64_t ipa) const noexcept -> std::uint64_t {
    return ipa - ipa_base + load_pa;
  }
};

// The window bound, in every shape a caller reaches it by. This is the
// check that stops a guest from pointing an HVC_PUTS buffer at
// hypervisor memory and reading EL2 out through the UART.
static_assert(
    [] {
      const GuestDescriptor window{.ipa_base = 0x4000'0000, .ipa_size = 0x0010'0000};
      const std::uint64_t   base = window.ipa_base;
      const std::uint64_t   size = window.ipa_size;
      return window.contains(base, 16) && window.contains(base + size - 16, 16) &&
             window.contains(base + size - 1, 1) &&    // the exact last byte
             window.contains(base, size) &&            // the whole window, only from its base
             !window.contains(base + 1, size) &&       //
             !window.contains(base + size - 8, 16) &&  // straddling either end
             !window.contains(base - 8, 16) &&         //
             !window.contains(0, 16) &&                // the hypervisor's own low memory
             !window.contains(~std::uint64_t{0}, 1) && // no wrap into the window
             window.contains(base, 0) &&               // a zero-length buffer dereferences nothing, so
             window.contains(base + size, 0) &&        // it is in bounds up to one past the end
             !window.contains(base - 1, 0) &&          //
             !window.contains(base, size + 1) &&       // longer than the window: no address satisfies it
             !window.contains(base + 0x1000, size + 1);
    }(),
    "the guest window admits exactly the buffers that lie inside it");

// Authority is exactly the bits declared: nothing is implied by holding another grant or by being VM 0.
static_assert(
    [] {
      const GuestDescriptor manager{.authority = {.manages = 0b0100U, .ivc_peers = 0b0010U, .ivc_page = true}};
      const GuestDescriptor alone{.authority = {.ivc_page = true}};
      const GuestDescriptor none{};
      return manager.may_start(VmId::at<2>()) && !manager.may_start(VmId::at<1>()) &&
             !manager.may_start(VmId::at<0>()) && manager.may_ring(VmId::at<1>()) && !manager.may_ring(VmId::at<2>()) &&
             manager.maps_ivc() && alone.maps_ivc() && !alone.may_ring(VmId::at<0>()) &&
             !none.may_start(VmId::at<0>()) && !none.may_ring(VmId::at<0>()) && !none.maps_ivc();
    }(),
    "a VM may start and ring exactly the VMs its config grants, and maps the IVC page only when placed on it");

// A window ending at the last byte of the address space is ordinary:
// the bound never computes an address past its own end.
static_assert(
    [] {
      const GuestDescriptor top{.ipa_base = ~std::uint64_t{0} - 0xFFFU, .ipa_size = 0x1000};
      return top.contains(~std::uint64_t{0} - 7U, 8) && top.contains(top.ipa_base, 0x1000) &&
             !top.contains(top.ipa_base, 0x1001);
    }(),
    "a window at the top of memory needs no special case");

// Total bytes the pristine snapshot area spans for `guests`, packed
// with the same align_up_pa rule as the live windows. Consumers: the
// guest_image reservation check and the SMMU's DMA-protected range —
// both must see the exact layout the snapshot copies use.
[[nodiscard]] constexpr auto pristine_span(std::span<const GuestDescriptor> guests) noexcept -> std::uint64_t {
  std::uint64_t end = 0;
  for (std::size_t i = 0; i < guests.size(); ++i) {
    end += guests[i].ipa_size;
    if (i + 1 < guests.size()) {
      end = align_up_pa(end);
    }
  }
  return end;
}

// Defined by the composition root: never empty, at most kMaxGuests. Entry [0] boots (vcpu 0 on core 0); the
// rest start off until HVC_VM_START, and secondary vCPUs until the guest's PSCI CPU_ON.
auto guest_table() noexcept -> std::span<const GuestDescriptor>;

// The storage behind it, whole. guest_table() hands back the prefix in
// use and a copy of a prefix cannot say how long it was, so a reader
// that copies takes the array and tells the entries apart by vmid —
// zero is reserved, so an entry carrying one is one this machine built.
auto guest_table_storage() noexcept -> std::span<const GuestDescriptor>;

// Trust-boundary parsers: a raw value names a VM or vCPU only if this run configured it.
[[nodiscard]] inline auto vm_id(std::uint64_t raw) noexcept -> std::optional<VmId> {
  return raw < guest_table().size() ? VmId::from(static_cast<std::size_t>(raw)) : std::nullopt;
}
[[nodiscard]] inline auto vcpu_slot(VmId vm, std::uint64_t vcpu) noexcept -> std::optional<VcpuSlot> {
  if (vcpu >= guest_table()[vm.raw()].vcpus) {
    return std::nullopt;
  }
  return VcpuSlot::from(vm.raw() * kMaxVcpusPerVm + static_cast<std::size_t>(vcpu));
}

} // namespace nova
