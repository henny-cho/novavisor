// PSCI CPU_ON entry for secondary vCPUs: x0 = context_id carries the stack top (PSCI leaves SP undefined).
// BSS is left alone: the boot vCPU zeroed it, and re-zeroing would race the running primary.

#include "nova/abi/psci.h"

.section .text, "ax"
.global _secondary_start
_secondary_start:
    mov     sp, x0

    mov     x9, #(0x3 << 20)       // CPACR_EL1.FPEN = 0b11
    msr     cpacr_el1, x9
    isb

    bl      secondary_main

    // secondary_main returned: power this vCPU off (does not return).
    ldr     x0, =PSCI_FN_CPU_OFF
    hvc     #0
1:
    wfi
    b       1b

.size _secondary_start, . - _secondary_start
