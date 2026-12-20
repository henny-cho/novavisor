#ifndef NOVA_EL2_STACK_H
#define NOVA_EL2_STACK_H

#include "nova/arch/granule.h"

/* Per-core EL2 stacks, stacked down from __stack_top with one unmapped guard page below each. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_EL2_STACK_SIZE   0x4000 /* 16 KiB per core */
#define NOVA_EL2_STACK_GUARD  NOVA_PAGE_SIZE
#define NOVA_EL2_STACK_STRIDE (NOVA_EL2_STACK_SIZE + NOVA_EL2_STACK_GUARD)

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_EL2_STACK_H */
