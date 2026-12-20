// the core_mmu component
//
// Stage 2 MMU initialization and activation. Builds one table set per
// guest_table() entry (nova/abi/guest.hpp) during RuntimeStart, activates
// the boot guest's set, and provides the VTTBR switch used by the VCPU
// scheduler.
//
// References: ARM ARM DDI0487 §D13.2.138 (VTCR_EL2), §D13.2.137 (VTTBR_EL2),
// §D13.2.48 (HCR_EL2), MDCR_EL2.

#include "core_mmu/core_mmu.hpp"

#include "core_mmu/stage2_builder.hpp"
#include "core_mmu/stage2_descriptor.hpp"
#include "hal/cache.hpp"
#include "hal/console.hpp"
#include "hal/cpu.hpp"
#include "hal/mem.hpp"
#include "hal/panic.hpp"
#include "nova/abi/dma.hpp"
#include "nova/abi/guest.hpp"
#include "nova/abi/guest_layout.h"
#include "nova/abi/payload.hpp"
#include "nova/arch/cpu_contract.hpp"
#include "nova/range.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace nova {
namespace {

// Stage 2 page tables, one set per possible guest. 4 KiB-aligned tables
// live in BSS; their link-time addresses serve as the physical addresses
// written into Table descriptors (VTTBR points at l1; l1→l2 and l2→l3
// are populated by map_range).
//
// The L3 pool serves sub-2 MiB fragments only, one table per distinct
// 2 MiB slot that needs page granularity: the guest window, the IVC
// shared page, and one spare for a passed-through MMIO region.
inline constexpr std::size_t kL2PoolSize = 2;
inline constexpr std::size_t kL3PoolSize = 3;

struct TableSet {
  mmu::Table                          l1;
  std::array<mmu::Table, kL2PoolSize> l2_pool;
  std::array<mmu::Table, kL3PoolSize> l3_pool;
};

alignas(mmu::k4KiB) std::array<TableSet, kMaxGuests> g_stage2_sets;

// VTTBR_EL2 value per guest, precomputed at build time for the switch
// path. Index parallels guest_table().
std::array<std::uint64_t, kMaxGuests> g_vttbr{};

// VTCR_EL2 field encoding:
//   T0SZ  = 25    → 39-bit IPA (64 - 25)              bits 5:0
//   SL0   = 0b01  → start translation at L1            bits 7:6
//   IRGN0 = 0b11  → Normal WB RA WA (inner)            bits 9:8
//   ORGN0 = 0b11  → Normal WB RA WA (outer)            bits 11:10
//   SH0   = 0b11  → Inner Shareable                    bits 13:12
//   TG0   = 0b00  → 4 KiB granule                      bits 15:14
//   PS    = 0b010 → 40-bit physical address size       bits 18:16
//   VS    = 0     → 8-bit VMID                         bit 19
//   RES1                                               bit 31
//
// T0SZ must be 25, not 24: a 40-bit IPA starting at L1 would index IPA
// bits [39:30] — a 1024-entry (8 KiB, 8 KiB-aligned) concatenated L1 table,
// while the TableSet L1s and l1_index() provide single 512-entry 4 KiB
// tables. With T0SZ=24 the VTTBR alignment check raises an Address size
// fault (level 1) whenever the linker happens to place an L1 on a 4 KiB
// but not 8 KiB boundary.
inline constexpr std::uint64_t kVtcrEl2 = mmu::kStage2T0sz | (mmu::kStage2Sl0 << 6U) | (0b11ULL << 8U) |
                                          (0b11ULL << 10U) | (0b11ULL << 12U) | (mmu::kStage2Granule4k << 14U) |
                                          (mmu::kStage2Pa40 << 16U) | (1ULL << 31U);

// HCR_EL2:  VM=1  (Stage 2 translation enable, bit 0)
//           FMO=1 (route physical FIQ to EL2, bit 3)
//           IMO=1 (route physical IRQ to EL2, bit 4)
//           AMO=1 (route physical SError to EL2, bit 5)
//           TWI=1 (trap EL1/EL0 WFI to EL2, bit 13)
//           TWE=1 (trap EL1/EL0 WFE to EL2, bit 14)
//           TSC=1 (trap EL1 SMC to EL2, bit 19)
//           RW=1  (EL1 is AArch64, bit 31)
//           TEA=1 (route synchronous external aborts to EL2, bit 37)
// IMO/FMO make the hypervisor the sole owner of physical interrupts —
// guests see only vINTIDs injected via ICH_LR (the core_gic component) —
// and additionally expose the virtual interrupt registers (ICV_*) to
// EL1 in place of the physical ICC_* ones. TWI/TWE hand guest waits to
// the scheduler (the guest entry's WFx outcome) instead of stalling the physical core.
// TSC keeps guest SMCs inside the hypervisor: where EL3 exists an
// untrapped guest SMC would reach firmware directly, and where it does
// not the instruction is UNDEFINED. Either way we trap it and serve the
// same dispatch as HVC.
//
// AMO/TEA own the external-abort story (real silicon only — QEMU virt
// generates neither; TEA is RES0 without FEAT_RAS, so pre-v8.2 parts
// simply ignore it): a *synchronous* external abort on a guest access
// is precise and attributable, so it lands in the lower-EL abort
// router and isolates that VM like any other guest fault. An *SError*
// is imprecise — without FEAT_RAS syndrome evidence the faulting agent
// is unknowable, so the policy is to stop the whole machine through
// the fatal-vector path (vector el2h_serror / lower_serror) rather
// than blame whichever VM happened to be running.
inline constexpr std::uint64_t kHcrEl2 = (1ULL << 0U) | (1ULL << 3U) | (1ULL << 4U) | (1ULL << 5U) | (1ULL << 13U) |
                                         (1ULL << 14U) | (1ULL << 19U) | (1ULL << 31U) | (1ULL << 37U);

// MDCR_EL2: TPMCR(5) TPM(6) TDA(9) TDOSA(10) TDRA(11). Every guest debug and PMU access traps and
// core_vcpu answers RAZ/WI, so no VM reaches the shared hardware. TDE=0: BRK stays at EL1.
inline constexpr std::uint64_t kMdcrEl2 = (1ULL << 5U) | (1ULL << 6U) | (1ULL << 9U) | (1ULL << 10U) | (1ULL << 11U);

// VTTBR_EL2 layout:
//   bits 47:1  BADDR (L1 table PA; bit 0 is always 0 for 4K-aligned)
//   bits 55:48 VMID (8-bit when VTCR_EL2.VS == 0)
inline constexpr std::uint64_t kVttbrVmidShift = 48U;

// Pristine slot backing guest `index` — EL2's flat view of the PAs
// reserved by the board layout. Slots pack with the same alignment
// rule as the live guest windows (align_up_pa), so both layouts stay
// one algorithm.
auto pristine_offset(std::span<const GuestDescriptor> guests, std::size_t index) noexcept -> std::uint64_t {
  std::uint64_t offset = 0;
  for (std::size_t i = 0; i < index; ++i) {
    offset = align_up_pa(offset + guests[i].ipa_size);
  }
  return offset;
}

auto pristine_slot(std::size_t index) noexcept -> void* {
  return reinterpret_cast<void*>(memory::kGuestPristinePa + pristine_offset(guest_table(), index));
}

[[noreturn]] void panic_stage2(std::size_t guest_index) noexcept {
  panic::fail("Stage 2 map failed for guest ", console::Dec{guest_index}, " (range/pool constraints)");
}

[[noreturn]] void panic_payload(std::size_t guest_index) noexcept {
  panic::fail("embedded payload invalid for guest ", console::Dec{guest_index});
}

[[noreturn]] void panic_reservation(std::size_t guest_index) noexcept {
  panic::fail("guest window exceeds board reservation at guest ", console::Dec{guest_index});
}

[[noreturn]] void panic_vmid(std::size_t guest_index) noexcept {
  panic::fail("guest vmid exceeds the 8-bit VMID space (VTCR_EL2.VS=0) at guest ", console::Dec{guest_index});
}

// Refuse to program VTCR_EL2 with parameters the silicon does not
// implement — a too-small PARange or a missing 4 KiB stage-2 granule
// is CONSTRAINED UNPREDICTABLE, not a reportable fault.
void enforce_cpu_contract() noexcept {
  const arch::CpuContractError error = arch::validate_cpu_contract(cpu::id_aa64mmfr0(), mmu::kStage2Pa40);
  if (error != arch::CpuContractError::kNone) {
    panic::fail("CPU contract: ", arch::to_string(error));
  }
}

void validate_payloads(std::span<const GuestDescriptor> guests) noexcept {
  // Fail early when the packed windows or their pristine snapshots
  // outgrow the board's reserved regions — the copies below would
  // otherwise silently clobber whatever lies beyond.
  const std::uint64_t window_limit = memory::kGuestPaBase + memory::kGuestPaSize;
  for (std::size_t i = 0; i < guests.size(); ++i) {
    if (!range_well_formed(guests[i].load_pa, guests[i].ipa_size) || guests[i].load_pa < memory::kGuestPaBase ||
        guests[i].load_pa + guests[i].ipa_size > window_limit) {
      panic_reservation(i);
    }
    if (guests[i].vmid > 0xFFU) {
      panic_vmid(i); // bits above VTTBR[55:48] are RES0 — two VMs would alias one VMID
    }
  }
  if (pristine_span(guests) > memory::kPristineSize) {
    panic_reservation(guests.size() - 1);
  }

  for (std::size_t i = 0; i < guests.size(); ++i) {
    const GuestDescriptor& guest = guests[i];
    const payload::Layout  layout{
         .source     = reinterpret_cast<std::uintptr_t>(guest.payload),
         .image_size = guest.payload_size,
         .load_pa    = guest.load_pa,
         .ipa_base   = guest.ipa_base,
         .ipa_size   = guest.ipa_size,
         .entry      = guest.entry_pc,
         .dtb_ipa    = guest.dtb_ipa,
         .checksum   = guest.payload_checksum,
    };
    if (!payload::layout_valid(layout)) {
      panic_payload(i);
    }
    if (guest.payload_size != 0) {
      const std::span<const std::uint8_t> image{guest.payload, static_cast<std::size_t>(guest.payload_size)};
      if (!payload::contents_valid(layout, image)) {
        panic_payload(i);
      }
    }
    for (std::size_t other = 0; other < i; ++other) {
      if (ranges_overlap(guest.load_pa, guest.ipa_size, guests[other].load_pa, guests[other].ipa_size)) {
        panic_payload(i);
      }
    }
  }
}

// Populate one guest's table set: its window (IPA → PA slot) plus, when it declares an IVC peer, the IVC
// shared page (same IPA wherever mapped, RW non-executable).
void build_guest_tables(std::size_t index, const GuestDescriptor& guest) noexcept {
  TableSet& set = g_stage2_sets[index];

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
    panic_stage2(index);
  }
  for (const dma::DeviceRegion& region : dma::device_region_table()) {
    if (dma::owner_of(dma::assignment_table(), region.device_id) == index &&
        !mmu::map_range(tables, region.ipa_base, region.pa_base, region.size, mmu::desc::kAttrDeviceRw)) {
      panic_stage2(index);
    }
  }

  g_vttbr[index] =
      reinterpret_cast<std::uint64_t>(&set.l1) | (static_cast<std::uint64_t>(guest.vmid) << kVttbrVmidShift);
}

} // namespace

// activate writes VTTBR/VTCR/HCR/MDCR_EL2 with barriers and invalidates the Stage 1+2 TLB for all VMIDs;
// switch retargets VTTBR_EL2 only (VMID tags isolate the TLB and the tables never change after build).
extern "C" void nova_stage2_activate(std::uint64_t vttbr, std::uint64_t vtcr, std::uint64_t hcr,
                                     std::uint64_t mdcr) noexcept;
extern "C" void nova_stage2_switch(std::uint64_t vttbr) noexcept;

namespace mmu {

void init_and_activate() noexcept {
  enforce_cpu_contract();
  const auto guests = guest_table();
  if (guests.empty() || guests.size() > kMaxGuests) {
    panic::fail("guest_table size out of range");
  }
  validate_payloads(guests);

  for (std::size_t i = 0; i < guests.size(); ++i) {
    build_guest_tables(i, guests[i]);
  }

  nova_stage2_activate(g_vttbr[0], kVtcrEl2, kHcrEl2, kMdcrEl2);

  // Copy embedded binaries before the DTB and pristine snapshot.
  for (std::size_t i = 0; i < guests.size(); ++i) {
    const GuestDescriptor& guest = guests[i];
    if (guest.payload_size != 0) {
      void* destination = reinterpret_cast<void*>(guest.load_pa);
      std::memcpy(destination, guest.payload, static_cast<std::size_t>(guest.payload_size));
      const std::span<const std::uint8_t> copied{static_cast<const std::uint8_t*>(destination),
                                                 static_cast<std::size_t>(guest.payload_size)};
      if (payload::checksum32(copied) != guest.payload_checksum) {
        panic_payload(i);
      }
      // The guest executes what was just written: clean to PoU and
      // invalidate I-caches, the loader's half of the boot contract.
      cache::sync_guest_code(guest.load_pa, static_cast<std::size_t>(guest.payload_size));
    }
    if (guest.dtb_size != 0) {
      std::memcpy(reinterpret_cast<void*>(guest.to_pa(guest.dtb_ipa)), guest.dtb, guest.dtb_size);
      // The MMU-off guest parses this at the PoC on its first
      // instructions — the payload sync above does not cover it.
      cache::clean_guest_data(guest.to_pa(guest.dtb_ipa), static_cast<std::size_t>(guest.dtb_size));
    }
  }

  // Preserve every guest window for warm reset. The whole window is
  // copied (the hypervisor does not know the binary's size); at this
  // point it holds the loader's image plus zeroed RAM — exactly the
  // state a reboot must restore.
  for (std::size_t i = 0; i < guests.size(); ++i) {
    std::memcpy(pristine_slot(i), reinterpret_cast<const void*>(guests[i].load_pa),
                static_cast<std::size_t>(guests[i].ipa_size));
  }

  // Status line is rendered from the descriptors so it can never drift
  // from the mappings that were actually installed.
  for (std::size_t i = 0; i < guests.size(); ++i) {
    console::write("Stage 2: VMID=");
    console::write_dec64(guests[i].vmid);
    console::write(" IPA=0x");
    console::write_hex64(guests[i].ipa_base);
    console::write("..0x");
    console::write_hex64(guests[i].ipa_base + guests[i].ipa_size);
    console::write(" PA=0x");
    console::write_hex64(guests[i].load_pa);
    console::write(i == 0 ? " (active)\n" : "\n");
  }
}

void activate_cpu() noexcept {
  // VTCR/VTTBR/HCR/MDCR are banked per PE — a secondary programs its own
  // from the tables the primary built (immutable since). The initial
  // VTTBR is a placeholder; the first switch_vm retargets it.
  nova_stage2_activate(g_vttbr[0], kVtcrEl2, kHcrEl2, kMdcrEl2);
}

void switch_vm(std::size_t guest_index) noexcept {
  nova_stage2_switch(g_vttbr[guest_index]);
}

auto reload_guest_image(std::size_t guest_index) noexcept -> memory::RestoreStats {
  const GuestDescriptor& guest = guest_table()[guest_index];
  const auto stats = memory::restore_changed(reinterpret_cast<void*>(guest.load_pa), pristine_slot(guest_index),
                                             static_cast<std::size_t>(guest.ipa_size));
  // The restored window contains the code the rebooted guest will
  // execute. The whole window is synced — the sparse restore does not
  // report which blocks it rewrote; narrow this only if warm-reset
  // budgets ever demand it.
  cache::sync_guest_code(guest.load_pa, static_cast<std::size_t>(guest.ipa_size));
  return stats;
}

} // namespace mmu
} // namespace nova
