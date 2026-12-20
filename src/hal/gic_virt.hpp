#pragma once

// EL2 virtual CPU interface (ICH_*), used by vgic only; physical-side components bind through
// hal/gic.hpp. The active arch defines it under these names.

#include "hal/arch/active/ich.hpp"

namespace nova {

namespace gic_virt = arch::ich;

} // namespace nova
