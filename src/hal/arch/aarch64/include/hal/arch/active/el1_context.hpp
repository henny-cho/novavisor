#pragma once

// The EL1 system-register bank: what a guest owns at EL1/EL0 outside the trap frame (exception plumbing,
// CNTV by its absolute CVAL, the Stage 1 regime, CPACR/TPIDR*, faults in flight, CSSELR). Debug state is
// not banked: MDCR_EL2 traps it. The writes land and synchronize at the ERET.

#include <cstdint>

// guest/vcpu_enter.S. x0 carries the guest's boot argument; every other GP register is zeroed.
extern "C" [[noreturn]] void nova_vcpu_enter(std::uint64_t pc, std::uint64_t sp_el1, std::uint64_t spsr_el2,
                                             std::uint64_t x0) noexcept;

namespace nova::arch::el1 {

// SCTLR_EL1 reset: RES1 bits only (ARMv8.0); MMU, caches and alignment checking off.
inline constexpr std::uint64_t kSctlrReset = 0x30D00800ULL;

struct Bank {
  std::uint64_t vbar      = 0;
  std::uint64_t elr       = 0;
  std::uint64_t spsr      = 0;
  std::uint64_t sp_el0    = 0;
  std::uint64_t cntv_ctl  = 0; // reset: timer disabled
  std::uint64_t cntv_cval = 0;
  std::uint64_t cntkctl   = 0; // EL0 access control for the virtual/physical counters
  // Stage 1 translation regime
  std::uint64_t sctlr      = kSctlrReset;
  std::uint64_t tcr        = 0;
  std::uint64_t ttbr0      = 0;
  std::uint64_t ttbr1      = 0;
  std::uint64_t mair       = 0;
  std::uint64_t amair      = 0;
  std::uint64_t contextidr = 0;
  // Access control + software thread IDs
  std::uint64_t cpacr     = 0; // reset: EL0/EL1 FP traps to the guest's EL1
  std::uint64_t tpidr_el0 = 0;
  std::uint64_t tpidrro   = 0;
  std::uint64_t tpidr_el1 = 0;
  // Fault reporting in flight at switch time
  std::uint64_t esr   = 0;
  std::uint64_t far   = 0;
  std::uint64_t afsr0 = 0;
  std::uint64_t afsr1 = 0;
  std::uint64_t par   = 0;
  // Cache-size selection
  std::uint64_t csselr = 0;
};

inline auto read_bank() noexcept -> Bank {
  Bank b;
  __asm__ volatile("mrs %0, vbar_el1" : "=r"(b.vbar));
  __asm__ volatile("mrs %0, elr_el1" : "=r"(b.elr));
  __asm__ volatile("mrs %0, spsr_el1" : "=r"(b.spsr));
  __asm__ volatile("mrs %0, sp_el0" : "=r"(b.sp_el0));
  __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(b.cntv_ctl));
  __asm__ volatile("mrs %0, cntv_cval_el0" : "=r"(b.cntv_cval));
  __asm__ volatile("mrs %0, cntkctl_el1" : "=r"(b.cntkctl));
  __asm__ volatile("mrs %0, sctlr_el1" : "=r"(b.sctlr));
  __asm__ volatile("mrs %0, tcr_el1" : "=r"(b.tcr));
  __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(b.ttbr0));
  __asm__ volatile("mrs %0, ttbr1_el1" : "=r"(b.ttbr1));
  __asm__ volatile("mrs %0, mair_el1" : "=r"(b.mair));
  __asm__ volatile("mrs %0, amair_el1" : "=r"(b.amair));
  __asm__ volatile("mrs %0, contextidr_el1" : "=r"(b.contextidr));
  __asm__ volatile("mrs %0, cpacr_el1" : "=r"(b.cpacr));
  __asm__ volatile("mrs %0, tpidr_el0" : "=r"(b.tpidr_el0));
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(b.tpidrro));
  __asm__ volatile("mrs %0, tpidr_el1" : "=r"(b.tpidr_el1));
  __asm__ volatile("mrs %0, esr_el1" : "=r"(b.esr));
  __asm__ volatile("mrs %0, far_el1" : "=r"(b.far));
  __asm__ volatile("mrs %0, afsr0_el1" : "=r"(b.afsr0));
  __asm__ volatile("mrs %0, afsr1_el1" : "=r"(b.afsr1));
  __asm__ volatile("mrs %0, par_el1" : "=r"(b.par));
  __asm__ volatile("mrs %0, csselr_el1" : "=r"(b.csselr));
  return b;
}

inline void write_bank(const Bank& b) noexcept {
  __asm__ volatile("msr vbar_el1, %0" ::"r"(b.vbar));
  __asm__ volatile("msr elr_el1, %0" ::"r"(b.elr));
  __asm__ volatile("msr spsr_el1, %0" ::"r"(b.spsr));
  __asm__ volatile("msr sp_el0, %0" ::"r"(b.sp_el0));
  // CVAL before CTL: a still-armed timer re-evaluates against the incoming guest's deadline.
  __asm__ volatile("msr cntv_cval_el0, %0" ::"r"(b.cntv_cval));
  __asm__ volatile("msr cntv_ctl_el0, %0" ::"r"(b.cntv_ctl));
  __asm__ volatile("msr cntkctl_el1, %0" ::"r"(b.cntkctl));
  __asm__ volatile("msr sctlr_el1, %0" ::"r"(b.sctlr));
  __asm__ volatile("msr tcr_el1, %0" ::"r"(b.tcr));
  __asm__ volatile("msr ttbr0_el1, %0" ::"r"(b.ttbr0));
  __asm__ volatile("msr ttbr1_el1, %0" ::"r"(b.ttbr1));
  __asm__ volatile("msr mair_el1, %0" ::"r"(b.mair));
  __asm__ volatile("msr amair_el1, %0" ::"r"(b.amair));
  __asm__ volatile("msr contextidr_el1, %0" ::"r"(b.contextidr));
  __asm__ volatile("msr cpacr_el1, %0" ::"r"(b.cpacr));
  __asm__ volatile("msr tpidr_el0, %0" ::"r"(b.tpidr_el0));
  __asm__ volatile("msr tpidrro_el0, %0" ::"r"(b.tpidrro));
  __asm__ volatile("msr tpidr_el1, %0" ::"r"(b.tpidr_el1));
  __asm__ volatile("msr esr_el1, %0" ::"r"(b.esr));
  __asm__ volatile("msr far_el1, %0" ::"r"(b.far));
  __asm__ volatile("msr afsr0_el1, %0" ::"r"(b.afsr0));
  __asm__ volatile("msr afsr1_el1, %0" ::"r"(b.afsr1));
  __asm__ volatile("msr par_el1, %0" ::"r"(b.par));
  __asm__ volatile("msr csselr_el1, %0" ::"r"(b.csselr));
}

// The one-way ERET into a guest; control comes back to EL2 only through a trap.
[[noreturn]] inline void enter(std::uint64_t pc, std::uint64_t sp_el1, std::uint64_t spsr_el2,
                               std::uint64_t x0) noexcept {
  nova_vcpu_enter(pc, sp_el1, spsr_el2, x0);
}

} // namespace nova::arch::el1
