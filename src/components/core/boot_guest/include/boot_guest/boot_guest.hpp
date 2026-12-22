#pragma once

// Boots VM 0 once, for a tier without VM power: no restart, no second VM, no device to attach.

#include "contracts/phase.hpp"
#include "core_vcpu/core_vcpu.hpp"
#include "hal/panic.hpp"
#include "nova/abi/guest.hpp"

#include <cib/top.hpp>
#include <flow/flow.hpp>

namespace nova {

struct boot_guest_component {
  constexpr static auto START = flow::action<"boot_guest_start">([]() noexcept {
    constexpr VmId kVm = VmId::at<0>();
    if (vcpu::reseed_boot(kVm) == 0U || !vcpu::publish_boot(kVm)) {
      panic::fail("[boot_guest] VM 0 is not on the boot core");
    }
  });

  constexpr static auto config = cib::config(cib::extend<cib::RuntimeStart>(boot::kObservable >> *START));
};

} // namespace nova
