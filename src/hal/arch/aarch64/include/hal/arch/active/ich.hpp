#pragma once

// GICv3 EL2 virtual CPU interface (ICH_* system registers): the hardware half of virtual interrupt
// injection. nova/arch/gicv3/ich.hpp encodes them; injection policy lives in the vgic component's pure model.

#include "nova/arch/gicv3/ich.hpp"

#include <cstddef>
#include <cstdint>

namespace nova::arch::ich {

// vGIC maintenance interrupt (standard SBSA PPI assignment).
inline constexpr std::uint32_t kMaintenanceIntid = 25;

// ICH_HCR_EL2 bits. The base keeps SGI-generation writes trapping (vSGI routing) alongside the interface enable.
inline constexpr std::uint64_t kIchHcrEn   = 1ULL << 0;
inline constexpr std::uint64_t kIchHcrUie  = 1ULL << 1;  // underflow maintenance IRQ
inline constexpr std::uint64_t kIchHcrTc   = 1ULL << 10; // trap ICC_SGI*R/DIR (common regs)
inline constexpr std::uint64_t kIchHcrBase = kIchHcrEn | kIchHcrTc;

// Raw ICH_VTR_EL2; nova/arch/gicv3/ich.hpp decodes it.
inline auto vtr() noexcept -> std::uint64_t {
  std::uint64_t v = 0;
  __asm__ volatile("mrs %0, S3_4_C12_C11_1" : "=r"(v)); // ICH_VTR_EL2
  return v;
}

// Number of implemented list registers (ICH_VTR_EL2.ListRegs + 1).
inline auto lr_count() noexcept -> std::size_t {
  return gicv3::vtr_list_regs(vtr());
}

// Per-vCPU interface state (guests mutate VMCR through their ICV_* view).
inline auto read_vmcr() noexcept -> std::uint64_t {
  std::uint64_t v = 0;
  __asm__ volatile("mrs %0, S3_4_C12_C11_7" : "=r"(v)); // ICH_VMCR_EL2
  return v;
}

inline void write_vmcr(std::uint64_t value) noexcept {
  __asm__ volatile("msr S3_4_C12_C11_7, %0" ::"r"(value));
}

inline void write_hcr(std::uint64_t value) noexcept {
  __asm__ volatile("msr S3_4_C12_C11_0, %0" ::"r"(value)); // ICH_HCR_EL2
}

inline auto read_eisr() noexcept -> std::uint64_t {
  std::uint64_t v = 0;
  __asm__ volatile("mrs %0, S3_4_C12_C11_3" : "=r"(v)); // ICH_EISR_EL2
  return v;
}

// ICH_LR0..7 live in c12, ICH_LR8..15 in c13; out-of-range indices are ignored or read as zero. No
// barrier: the ERET back into the guest publishes them. A macro, since each is a distinct sysreg
// name in the asm template and `op` cannot be parenthesized inside an asm statement.
// NOLINTBEGIN(cppcoreguidelines-macro-usage, bugprone-macro-parentheses)
#define NOVA_GICV3_REG_CASE(n, op)                                                                                     \
  case (n):                                                                                                            \
    __asm__ volatile(op : "+r"(value));                                                                                \
    break;
// NOLINTEND(cppcoreguidelines-macro-usage, bugprone-macro-parentheses)

inline void write_lr(std::size_t index, std::uint64_t value) noexcept {
  switch (index) {
    NOVA_GICV3_REG_CASE(0, "msr S3_4_C12_C12_0, %0")
    NOVA_GICV3_REG_CASE(1, "msr S3_4_C12_C12_1, %0")
    NOVA_GICV3_REG_CASE(2, "msr S3_4_C12_C12_2, %0")
    NOVA_GICV3_REG_CASE(3, "msr S3_4_C12_C12_3, %0")
    NOVA_GICV3_REG_CASE(4, "msr S3_4_C12_C12_4, %0")
    NOVA_GICV3_REG_CASE(5, "msr S3_4_C12_C12_5, %0")
    NOVA_GICV3_REG_CASE(6, "msr S3_4_C12_C12_6, %0")
    NOVA_GICV3_REG_CASE(7, "msr S3_4_C12_C12_7, %0")
    NOVA_GICV3_REG_CASE(8, "msr S3_4_C12_C13_0, %0")
    NOVA_GICV3_REG_CASE(9, "msr S3_4_C12_C13_1, %0")
    NOVA_GICV3_REG_CASE(10, "msr S3_4_C12_C13_2, %0")
    NOVA_GICV3_REG_CASE(11, "msr S3_4_C12_C13_3, %0")
    NOVA_GICV3_REG_CASE(12, "msr S3_4_C12_C13_4, %0")
    NOVA_GICV3_REG_CASE(13, "msr S3_4_C12_C13_5, %0")
    NOVA_GICV3_REG_CASE(14, "msr S3_4_C12_C13_6, %0")
    NOVA_GICV3_REG_CASE(15, "msr S3_4_C12_C13_7, %0")
  default:
    break;
  }
}

inline auto read_lr(std::size_t index) noexcept -> std::uint64_t {
  std::uint64_t value = 0;
  switch (index) {
    NOVA_GICV3_REG_CASE(0, "mrs %0, S3_4_C12_C12_0")
    NOVA_GICV3_REG_CASE(1, "mrs %0, S3_4_C12_C12_1")
    NOVA_GICV3_REG_CASE(2, "mrs %0, S3_4_C12_C12_2")
    NOVA_GICV3_REG_CASE(3, "mrs %0, S3_4_C12_C12_3")
    NOVA_GICV3_REG_CASE(4, "mrs %0, S3_4_C12_C12_4")
    NOVA_GICV3_REG_CASE(5, "mrs %0, S3_4_C12_C12_5")
    NOVA_GICV3_REG_CASE(6, "mrs %0, S3_4_C12_C12_6")
    NOVA_GICV3_REG_CASE(7, "mrs %0, S3_4_C12_C12_7")
    NOVA_GICV3_REG_CASE(8, "mrs %0, S3_4_C12_C13_0")
    NOVA_GICV3_REG_CASE(9, "mrs %0, S3_4_C12_C13_1")
    NOVA_GICV3_REG_CASE(10, "mrs %0, S3_4_C12_C13_2")
    NOVA_GICV3_REG_CASE(11, "mrs %0, S3_4_C12_C13_3")
    NOVA_GICV3_REG_CASE(12, "mrs %0, S3_4_C12_C13_4")
    NOVA_GICV3_REG_CASE(13, "mrs %0, S3_4_C12_C13_5")
    NOVA_GICV3_REG_CASE(14, "mrs %0, S3_4_C12_C13_6")
    NOVA_GICV3_REG_CASE(15, "mrs %0, S3_4_C12_C13_7")
  default:
    break;
  }
  return value;
}

// ICH_AP1R<n>_EL2: the priorities of the Group 1 interrupts the guest has taken and not ended. Only the first
// gicv3::vtr_active_regs exist.
inline void write_active(std::size_t index, std::uint64_t value) noexcept {
  switch (index) {
    NOVA_GICV3_REG_CASE(0, "msr S3_4_C12_C9_0, %0")
    NOVA_GICV3_REG_CASE(1, "msr S3_4_C12_C9_1, %0")
    NOVA_GICV3_REG_CASE(2, "msr S3_4_C12_C9_2, %0")
    NOVA_GICV3_REG_CASE(3, "msr S3_4_C12_C9_3, %0")
  default:
    break;
  }
}

inline auto read_active(std::size_t index) noexcept -> std::uint64_t {
  std::uint64_t value = 0;
  switch (index) {
    NOVA_GICV3_REG_CASE(0, "mrs %0, S3_4_C12_C9_0")
    NOVA_GICV3_REG_CASE(1, "mrs %0, S3_4_C12_C9_1")
    NOVA_GICV3_REG_CASE(2, "mrs %0, S3_4_C12_C9_2")
    NOVA_GICV3_REG_CASE(3, "mrs %0, S3_4_C12_C9_3")
  default:
    break;
  }
  return value;
}

#undef NOVA_GICV3_REG_CASE

} // namespace nova::arch::ich
