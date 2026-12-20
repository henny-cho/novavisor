#pragma once

// Guest EL1 register bank and the ERET into it; the active arch defines both under these names.

#include "hal/arch/active/el1_context.hpp"

namespace nova {

namespace el1 = arch::el1;

} // namespace nova
