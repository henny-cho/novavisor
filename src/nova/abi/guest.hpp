#pragma once

// Static per-guest configuration: the image generator emits and validates it, one TU serves it, and components
// read it from here, so they never include projects/ headers.

#include "nova/abi/guest_layout.h"
#include "nova/index.hpp"
#include "nova/range.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace nova {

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
static_assert(kMaxVcpus <= 32, "a vCPU set is one bit per slot, or per vCPU of a VM, in a u32");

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
  std::uint64_t ipa_base    = 0; // Stage 2 IPA window base (guest view; same for every guest)
  std::uint64_t ipa_size    = 0; // IPA window length in bytes
  std::uint64_t load_pa     = 0; // PA slot backing the window (Stage 2 output address)
  std::uint64_t pristine_pa = 0; // PA of the window's pristine copy, which a restart restores from
  std::uint64_t entry_pc    = 0; // initial ELR_EL2 — EL1 entry point (IPA)
  std::uint16_t vmid        = 0; // VTTBR_EL2 VMID tag (0 is reserved — never valid here)
  std::uint8_t  vcpus       = 1; // execution contexts sharing this VM's Stage 2 window

  // Static affinity per vCPU: the physical core each one runs on. A
  // vCPU executes only there; all its state is owned by that core.
  std::array<std::uint8_t, kMaxVcpusPerVm> cpu{};

  UartKind uart = UartKind::kNone; // vuart claims the PL011 frame only when set

  // Start at machine boot, without a guest-issued HVC_VM_START.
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

// The generated table: never empty, at most kMaxGuests. Every VM is off until
// it is started, and its secondary vCPUs until the guest's PSCI CPU_ON.
auto guest_table() noexcept -> std::span<const GuestDescriptor>;

// One configured guest's entry.
[[nodiscard]] inline auto guest_of(VmId vm) noexcept -> const GuestDescriptor& {
  return guest_table()[vm.raw()];
}

// Trust-boundary parsers: a raw value names a VM or vCPU only if this run configured it.
[[nodiscard]] inline auto vm_id(std::uint64_t raw) noexcept -> std::optional<VmId> {
  return raw < guest_table().size() ? VmId::from(static_cast<std::size_t>(raw)) : std::nullopt;
}
[[nodiscard]] inline auto vcpu_slot(VmId vm, std::uint64_t vcpu) noexcept -> std::optional<VcpuSlot> {
  if (vcpu >= guest_of(vm).vcpus) {
    return std::nullopt;
  }
  return VcpuSlot::from(vm.raw() * kMaxVcpusPerVm + static_cast<std::size_t>(vcpu));
}

} // namespace nova
