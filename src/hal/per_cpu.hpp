#pragma once

#include "hal/cpu.hpp"
#include "nova/index.hpp"
#include "nova/sync.hpp"

#include <cstdint>

namespace nova {

// kShared slots are reached from other cores too, so T is atomic or guarded by its own lock.
enum class CpuAccess : std::uint8_t { kLocal, kShared };

// local() serves the running core; operator[] names a core and needs atomic T or a lock.
template <typename T, CpuAccess Access = CpuAccess::kLocal>
class PerCpu {
public:
  [[nodiscard]] auto local() noexcept -> T& { return slots_[cpu::id()].value; }
  [[nodiscard]] auto operator[](cpu::CpuId core) noexcept -> T&
    requires(Access == CpuAccess::kShared)
  {
    return slots_[core].value;
  }
  [[nodiscard]] auto operator[](cpu::CpuId core) const noexcept -> const T&
    requires(Access == CpuAccess::kShared)
  {
    return slots_[core].value;
  }

private:
  // One cache line per core: a core's writes never invalidate another core's slot.
  struct alignas(sync::kCacheLine) Slot {
    T value{};
  };
  DomainArray<cpu::CpuId, Slot> slots_{};
};

} // namespace nova
