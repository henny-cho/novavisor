#pragma once

// FP/SIMD register bank and CPTR_EL2.TFP. The register file belongs to at most one vCPU; the others run
// trapped and claim it on first use (ownership policy is core_vcpu's). EL2 itself is built
// -mgeneral-regs-only and verified FP-free post-link, so the trap can stay set while it runs.

#include <array>
#include <cstdint>

namespace nova::arch::fpu {

// Q0–Q31 (128 bits each) plus FPSR/FPCR, at the fixed offsets fp.S addresses.
struct alignas(16) Bank {
  std::array<std::uint64_t, 64> q{}; // Q0–Q31
  std::uint64_t                 fpsr = 0;
  std::uint64_t                 fpcr = 0;
};

static_assert(sizeof(Bank) == 528, "fp.S offsets depend on this layout");

} // namespace nova::arch::fpu

// guest/fp.S: the only code in the EL2 image that touches FP registers. CPTR_EL2.TFP must be clear.
extern "C" void nova_fp_save(nova::arch::fpu::Bank* bank) noexcept;
extern "C" void nova_fp_restore(const nova::arch::fpu::Bank* bank) noexcept;

namespace nova::arch::fpu {

inline constexpr std::uint64_t kCptrTfp = 1ULL << 10U; // TFP (E2H = 0)

// CPTR_EL2 (E2H = 0) written whole: RES1 plus TZ, so an SVE part traps guest SVE (no SVE bank exists).
// Firmware-left TCPAC/TAM/TTA would trap guest CPACR/AMU/trace accesses nothing handles.
inline constexpr std::uint64_t kCptrEl2Res1 = 0x32FFULL;
inline constexpr std::uint64_t kCptrTz      = 1ULL << 8U;
inline constexpr std::uint64_t kCptrEl2Base = kCptrEl2Res1 | kCptrTz;

// Set or clear the EL0/EL1 FP-access trap (EC 0x07 to EL2). The ISB makes it effective at once, which a
// bank swap needs after clearing it.
inline void set_trap(bool trap) noexcept {
  const std::uint64_t v = kCptrEl2Base | (trap ? kCptrTfp : 0U);
  __asm__ volatile("msr cptr_el2, %0\n\tisb" ::"r"(v));
}

// The same without the ISB, for the switch-in path only: the following ERET synchronizes it.
inline void set_trap_before_eret(bool trap) noexcept {
  const std::uint64_t v = kCptrEl2Base | (trap ? kCptrTfp : 0U);
  __asm__ volatile("msr cptr_el2, %0" ::"r"(v));
}

inline void save(Bank& bank) noexcept {
  nova_fp_save(&bank);
}

inline void restore(const Bank& bank) noexcept {
  nova_fp_restore(&bank);
}

} // namespace nova::arch::fpu
