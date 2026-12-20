#pragma once

#include "hal/board/active/board.hpp"
#include "hal/drivers/gicv3.hpp"

#include <cstdint>

namespace nova::board::active {

struct GicConfig {
  inline static constexpr std::uintptr_t kDistributorBase   = kGicdBase;
  inline static constexpr std::uintptr_t kRedistributorBase = kGicrBase;
  inline static constexpr auto           kCpuAffinity       = active::kCpuAffinity;
};

using Gicv3 = drivers::Gicv3<GicConfig>;

} // namespace nova::board::active
