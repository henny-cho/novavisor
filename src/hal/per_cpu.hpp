#pragma once

#include "hal/cpu.hpp"
#include "nova/index.hpp"

#include <cstdint>

namespace nova {

// kShared slots are reached from other cores too, so T is atomic or guarded by its own lock.
enum class CpuAccess : std::uint8_t { kLocal, kShared };

// local() serves the running core; operator[] names a core and needs atomic T or a lock.
template <typename T, CpuAccess Access = CpuAccess::kLocal>
class PerCpu {
public:
  [[nodiscard]] auto local() noexcept -> T& { return slots_[cpu::id()]; }
  [[nodiscard]] auto operator[](cpu::CpuId core) noexcept -> T&
    requires(Access == CpuAccess::kShared)
  {
    return slots_[core];
  }
  [[nodiscard]] auto operator[](cpu::CpuId core) const noexcept -> const T&
    requires(Access == CpuAccess::kShared)
  {
    return slots_[core];
  }

private:
  DomainArray<cpu::CpuId, T> slots_{}; // one cache line per core
};

} // namespace nova
