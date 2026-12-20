#pragma once

// FP/SIMD register bank and its trap control, the mechanism behind lazy guest FP switching.

#include "hal/arch/active/fp.hpp"

namespace nova {

namespace fpu = arch::fpu;

} // namespace nova
