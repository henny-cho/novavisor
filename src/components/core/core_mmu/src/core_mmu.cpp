// Stage 2: one table set per guest_table() entry built once, the guest regime each core activates, and the
// VTTBR switch the scheduler uses.

#include "core_mmu/core_mmu.hpp"

#include "core_mmu/stage2_builder.hpp"
#include "core_mmu/stage2_descriptor.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/mem.hpp"
#include "hal/panic.hpp"
#include "hal/stage2.hpp"
#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/arch/cpu_contract.hpp"
#include "nova/arch/el2_regs.hpp"
#include "nova/arch/granule.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace nova {
namespace {

// One page-aligned table set per possible guest in BSS; link-time addresses are the PAs descriptors carry.
// L3 tables serve the 2 MiB slots needing pages: guest window, IVC page, one passed-through MMIO region.
inline constexpr std::size_t kL2PoolSize = 2;
inline constexpr std::size_t kL3PoolSize = 3;

struct alignas(arch::kPageSize) TableSet {
  mmu::Table                          l1;
  std::array<mmu::Table, kL2PoolSize> l2_pool;
  std::array<mmu::Table, kL3PoolSize> l3_pool;
};

DomainArray<VmId, TableSet> g_stage2_sets;

// VTTBR_EL2 value per guest, made once for the switch path.
DomainArray<VmId, std::uint64_t> g_vttbr;

// The Stage 2 geometry every core activates; HCR_EL2 and MDCR_EL2 take the guest values.
inline constexpr std::uint64_t kVtcrEl2 =
    arch::vtcr::encode(mmu::kStage2T0sz, mmu::kStage2Sl0, mmu::kStage2Granule4k, mmu::kStage2PaSize);

[[noreturn]] void panic_stage2(VmId vm) noexcept {
  panic::fail("Stage 2 map failed for guest ", console::Dec{vm.raw()}, " (range/pool constraints)");
}

// Refuse to program VTCR_EL2 with parameters the silicon does not
// implement — a too-small PARange or a missing 4 KiB stage-2 granule
// is CONSTRAINED UNPREDICTABLE, not a reportable fault.
void enforce_cpu_contract() noexcept {
  const arch::CpuContractError error = arch::validate_cpu_contract(cpu::id_aa64mmfr0(), mmu::kStage2PaSize);
  if (error != arch::CpuContractError::kNone) {
    panic::fail("CPU contract: ", arch::to_string(error));
  }
}

// Populate one guest's table set: its window (IPA → PA slot) plus, when the config places it on the IVC page,
// that shared page (same IPA wherever mapped, RW non-executable).
void build_guest_tables(VmId vm, const GuestDescriptor& guest) noexcept {
  TableSet& set = g_stage2_sets[vm];

  std::array<std::uint64_t, kL2PoolSize> l2_pas{};
  for (std::size_t i = 0; i < kL2PoolSize; ++i) {
    l2_pas[i] = reinterpret_cast<std::uint64_t>(&set.l2_pool[i]);
  }
  std::array<std::uint64_t, kL3PoolSize> l3_pas{};
  for (std::size_t i = 0; i < kL3PoolSize; ++i) {
    l3_pas[i] = reinterpret_cast<std::uint64_t>(&set.l3_pool[i]);
  }

  mmu::Stage2Tables tables{
      .l1 = &set.l1, .l2_pool = set.l2_pool, .l2_pool_pas = l2_pas, .l3_pool = set.l3_pool, .l3_pool_pas = l3_pas};
  mmu::init_tables(tables);

  if (!mmu::map_range(tables, guest.ipa_base, guest.load_pa, guest.ipa_size, mmu::desc::kAttrNormalRwx) ||
      (guest.maps_ivc() &&
       !mmu::map_range(tables, NOVA_IVC_SHM_IPA, memory::kIvcShmPa, NOVA_IVC_SHM_SIZE, mmu::desc::kAttrNormalRwData))) {
    panic_stage2(vm);
  }
  for (const dma::DeviceRegion& region : dma::device_region_table()) {
    if (dma::owner_of(dma::assignment_table(), region.device_id) == vm &&
        !mmu::map_range(tables, region.ipa_base, region.pa_base, region.size, mmu::desc::kAttrDeviceRw)) {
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
  // The initial VTTBR is a placeholder; the first switch_vm retargets it.
  stage2::activate(g_vttbr[VmId::at<0>()], kVtcrEl2, arch::hcr::kGuest, arch::mdcr::kGuest);
}

void switch_vm(VmId vm) noexcept {
  stage2::switch_to(g_vttbr[vm]);
}

} // namespace mmu
} // namespace nova
