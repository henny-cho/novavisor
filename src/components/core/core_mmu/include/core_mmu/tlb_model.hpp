#pragma once

// Which vCPU of each VM one core's TLB still speaks for.

#include "nova/abi/guest.hpp"
#include "nova/index.hpp"

#include <array>
#include <optional>
#include <utility>

namespace nova::mmu {

// VMID and ASID tag a TLB entry, which tells two VMs apart but not two vCPUs of one VM: each may give the same ASID
// its own tables, as on a TLB of its own. Kept per VM, for another VM's turn in between removes no entry.
class TlbOwners {
public:
  // `next` runs on this core from now on. True when a sibling ran here last and left its entries behind.
  [[nodiscard]] constexpr auto claim(VcpuSlot next) noexcept -> bool {
    return std::exchange(owners_[vm_of(next).raw()], next).value_or(next) != next;
  }

private:
  std::array<std::optional<VcpuSlot>, VmId::kBound> owners_; // one core's, so all in one cache line
};

} // namespace nova::mmu
