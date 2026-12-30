#pragma once

// Boots VM 0 once, for a tier without VM power: no restart, no second VM, no device to attach.

#include "contracts/phase.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "nova/abi/guest.hpp"

#include <cib/top.hpp>
#include <flow/flow.hpp>

namespace nova {

struct boot_guest_component {
  constexpr static auto START = flow::action<"boot_guest_start">([]() noexcept {
    constexpr VmId kVm = VmId::at<0>();
    vcpu::seed_boot(kVm);
    vcpu::publish_boot(kVm);
  });

  constexpr static auto config = cib::config(cib::extend<cib::RuntimeStart>(boot::kObservable >> *START));
};

} // namespace nova
