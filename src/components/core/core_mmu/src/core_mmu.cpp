// Stage 2: one table set per guest_table() entry built once, the guest regime each core activates, and the
// VTTBR switch the scheduler uses.

#include "core_mmu/core_mmu.hpp"

#include "core_mmu/tlb_model.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/mem.hpp"
#include "hal/panic.hpp"
#include "hal/per_cpu.hpp"
#include "hal/stage2.hpp"
#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/arch/cpu_contract.hpp"
#include "nova/arch/el2_regs.hpp"
#include "nova/arch/vmsa/stage2_builder.hpp"
#include "nova/arch/vmsa/stage2_descriptor.hpp"

#include <cstddef>
#include <cstdint>

namespace nova {
namespace {

// One page-aligned table set per possible guest in BSS; link-time addresses are the PAs descriptors carry.
// L3 tables serve the 2 MiB slots needing pages: guest window, IVC page, one passed-through MMIO region.
inline constexpr std::size_t kL2PoolSize = 2;
inline constexpr std::size_t kL3PoolSize = 3;

using TableSet = arch::stage2::TableSet<kL2PoolSize, kL3PoolSize>;
DomainArray<VmId, TableSet> g_stage2_sets;

// VTTBR_EL2 value per guest, made once for the switch path.
DomainArray<VmId, std::uint64_t> g_vttbr;

PerCpu<mmu::TlbOwners> g_tlb_owners;

// The Stage 2 geometry every core activates; HCR_EL2 and MDCR_EL2 take the guest values.
inline constexpr std::uint64_t kVtcrEl2 =
    arch::vtcr::encode(arch::stage2::kT0sz, arch::stage2::kSl0, arch::stage2::kGranule4k, arch::stage2::kPaSize);

[[noreturn]] void panic_stage2(VmId vm) noexcept {
  panic::fail("Stage 2 map failed for guest ", vm, " (range/pool constraints)");
}

// Refuse to program VTCR_EL2 with parameters the silicon does not
// implement — a too-small PARange or a missing 4 KiB stage-2 granule
// is CONSTRAINED UNPREDICTABLE, not a reportable fault.
void enforce_cpu_contract() noexcept {
  const arch::CpuContractError error = arch::validate_cpu_contract(cpu::id_aa64mmfr0(), arch::stage2::kPaSize);
  if (error != arch::CpuContractError::kNone) {
    panic::fail("CPU contract: ", arch::to_string(error));
  }
}

// Populate one guest's table set: its window (IPA → PA slot) plus, when the config places it on the IVC page,
// that shared page (same IPA wherever mapped, RW non-executable).
void build_guest_tables(VmId vm, const GuestDescriptor& guest) noexcept {
  TableSet&                  set    = g_stage2_sets[vm];
  arch::stage2::Stage2Tables tables = arch::stage2::tables_of(set);
  arch::stage2::init_tables(tables);

  if (!arch::stage2::map_range(tables, guest.ipa_base, guest.load_pa, guest.ipa_size,
                               arch::stage2::desc::kAttrNormalRwx) ||
      (guest.maps_ivc() && !arch::stage2::map_range(tables, NOVA_IVC_SHM_IPA, memory::kIvcShmPa, NOVA_IVC_SHM_SIZE,
                                                    arch::stage2::desc::kAttrNormalRwData))) {
    panic_stage2(vm);
  }
  for (const dma::AssignedDevice& device : dma::device_table()) {
    if (device.owner == vm && !arch::stage2::map_range(tables, device.ipa_base, device.pa_base, device.size,
                                                       arch::stage2::desc::kAttrDeviceRw)) {
      panic_stage2(vm);
    }
  }

  g_vttbr[vm] =
      reinterpret_cast<std::uint64_t>(&set.l1) | (static_cast<std::uint64_t>(guest.vmid) << arch::vttbr::kVmidShift);
}

} // namespace

namespace mmu {

void build() noexcept {
  enforce_cpu_contract();
  for (std::size_t i = 0; const auto vm = vm_id(i); ++i) {
    const GuestDescriptor& guest = guest_of(*vm);
    build_guest_tables(*vm, guest);
    // Rendered from the descriptor, so the status line cannot drift from the installed mapping.
    console::line("Stage 2: VMID=", console::Dec{guest.vmid}, " IPA=0x", console::Hex{guest.ipa_base}, "..0x",
                  console::Hex{guest.ipa_base + guest.ipa_size}, " PA=0x", console::Hex{guest.load_pa},
                  i == 0 ? " (active)\n" : "\n");
  }
}

void activate_cpu() noexcept {
  // The initial VTTBR is a placeholder; the first switch_to retargets it.
  stage2::activate(g_vttbr[VmId::at<0>()], kVtcrEl2, arch::hcr::kGuest, arch::mdcr::kGuest);
}

void switch_to(VcpuSlot next) noexcept {
  stage2::switch_to(g_vttbr[vm_of(next)]);
  if (g_tlb_owners.local().claim(next)) {
    stage2::forget_vmid_before_eret();
  }
}

} // namespace mmu
} // namespace nova
