#pragma once

// DMA-only Stage-2 tables map guest RAM and exclude shared CPU mappings.

#include "nova/abi/guest.hpp"
#include "nova/arch/vmsa/stage2_builder.hpp"
#include "nova/arch/vmsa/stage2_descriptor.hpp"

namespace nova::smmu {

[[nodiscard]] inline auto build_dma_table(arch::stage2::Stage2Tables& tables, const GuestDescriptor& guest) noexcept
    -> bool {
  arch::stage2::init_tables(tables);
  return arch::stage2::map_range(tables, guest.ipa_base, guest.load_pa, guest.ipa_size,
                                 arch::stage2::desc::kAttrNormalRwData);
}

} // namespace nova::smmu
