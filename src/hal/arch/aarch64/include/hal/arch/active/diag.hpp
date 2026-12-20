#pragma once

// EL2 state for fatal-trap dumps: what a serial log needs to attribute a first failure without a
// debugger, including the image base that turns a raw ELR into a text offset.

#include "hal/arch/active/stage2.hpp"

#include <cstdint>

extern "C" {
// NOLINTNEXTLINE(readability-identifier-naming) — linker-script symbol
extern char __text_start[];
}

namespace nova::arch::diag {

struct El2State {
  std::uint64_t hpfar;
  std::uint64_t vbar;
  std::uint64_t sctlr;
  std::uint64_t hcr;
  std::uint64_t text_base;
};

[[nodiscard]] inline auto snapshot() noexcept -> El2State {
  El2State s{};
  s.hpfar = stage2::read_hpfar();
  __asm__ volatile("mrs %0, vbar_el2" : "=r"(s.vbar));
  __asm__ volatile("mrs %0, sctlr_el2" : "=r"(s.sctlr));
  __asm__ volatile("mrs %0, hcr_el2" : "=r"(s.hcr));
  s.text_base = reinterpret_cast<std::uint64_t>(__text_start);
  return s;
}

} // namespace nova::arch::diag
