#pragma once

// EL2 state snapshot, read by the fatal trap dump and the boot identity line, so a first failure can be
// compared against the state the image started in.

#include "hal/arch/active/diag.hpp"

namespace nova {

namespace diag = arch::diag;

} // namespace nova
