// One-way EL2 -> EL1 entry (nova::arch::el1::enter): x0 = guest PC -> ELR_EL2, x1 -> SP_EL1,
// x2 -> SPSR_EL2, x3 -> guest x0 (PSCI CPU_ON context_id; 0 at boot). Every other GP register is zeroed
// so no EL2 value leaks; control returns only through a trap, which reuses the same EL2 stack top.

.global nova_vcpu_enter
.type   nova_vcpu_enter, @function
.section .text.nova_vcpu_enter

nova_vcpu_enter:
    msr     sp_el1,   x1
    msr     spsr_el2, x2
    msr     elr_el2,  x0
    mov     x0, x3

    .irp reg, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, \
              16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30
    mov     x\reg, xzr
    .endr

    isb
    eret
.size nova_vcpu_enter, . - nova_vcpu_enter
