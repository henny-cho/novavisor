// EL2 exception vector table (AArch64).
//
// Layout: VBAR_EL2 must be 2048-byte (2^11) aligned.
// Each of the 16 entries occupies exactly 128 bytes (2^7).
//
// Offset  Level/Type (order per ARM ARM D1.10.2: SP0 group first, then SPx)
// +0x000  Current EL, SP_EL0 (EL2t) — Synchronous
// +0x080  Current EL, SP_EL0 (EL2t) — IRQ
// +0x100  Current EL, SP_EL0 (EL2t) — FIQ
// +0x180  Current EL, SP_EL0 (EL2t) — SError
// +0x200  Current EL, SP_EL2 (EL2h) — Synchronous  ← EL2 self-trap
// +0x280  Current EL, SP_EL2 (EL2h) — IRQ
// +0x300  Current EL, SP_EL2 (EL2h) — FIQ
// +0x380  Current EL, SP_EL2 (EL2h) — SError
// +0x400  Lower AArch64 — Synchronous  ← HVC / guest memory faults
// +0x480  Lower AArch64 — IRQ          ← physical IRQ routed to EL2
// +0x500  Lower AArch64 — FIQ
// +0x580  Lower AArch64 — SError
// +0x600  Lower AArch32 — Synchronous
// +0x680  Lower AArch32 — IRQ
// +0x700  Lower AArch32 — FIQ
// +0x780  Lower AArch32 — SError
//
// TrapContext offsets come from nova/arch/trap_context_offsets.h — the single
// source shared with nova/arch/trap_context.hpp (which static_asserts the
// struct layout against the same macros):
//   0..240   x0–x30
//   248      SP_EL1
//   256      ELR_EL2
//   264      SPSR_EL2
//   272      ESR_EL2
//   280      FAR_EL2

#include "hal/arch/aarch64/boot/el2_stack.h"
#include "nova/arch/trap_context_offsets.h"

.global _vector_table
.type   _vector_table, @function
.section .text.vec, "ax", @progbits

// ---------------------------------------------------------------------------
// TRAP_SAVE_REST — fills a TrapContext whose x0–x3 are saved. sp = the frame.
// On exit: x0 = sp, the handler's first argument. Clobbers x3; x1 and x2 are kept.
// ---------------------------------------------------------------------------

.macro TRAP_SAVE_REST
    stp x4,  x5,  [sp, #32]
    stp x6,  x7,  [sp, #48]
    stp x8,  x9,  [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x19, [sp, #144]
    stp x20, x21, [sp, #160]
    stp x22, x23, [sp, #176]
    stp x24, x25, [sp, #192]
    stp x26, x27, [sp, #208]
    stp x28, x29, [sp, #224]

    mrs x0, sp_el1
    stp x30, x0, [sp, #NOVA_CTX_OFF_X30]

    mrs x0, elr_el2
    mrs x3, spsr_el2
    stp x0, x3, [sp, #NOVA_CTX_OFF_ELR]

    mrs x0, esr_el2
    mrs x3, far_el2
    stp x0, x3, [sp, #NOVA_CTX_OFF_ESR]

    mov x0, sp
.endm

// ---------------------------------------------------------------------------
// TRAP_ENTRY — a trap from a guest: always at the same depth of this core's stack, so it has room.
// `b`, not `bl`: x30 still holds the guest's.
// ---------------------------------------------------------------------------

.macro TRAP_ENTRY handler
    .align 7                    // 128-byte slot boundary
    sub sp, sp, #NOVA_TRAP_CTX_SIZE
    stp x0, x1, [sp, #0]
    stp x2, x3, [sp, #16]
    b \handler
    .align 7                    // pad to fill the full 128-byte slot
.endm

// ---------------------------------------------------------------------------
// FATAL_ENTRY — an exception with no way back. Its sp may be what failed, so the frame goes to the top of this
// core's fatal stack, and a fault while reporting starts over there. SP_EL0 and TPIDR_EL0 hold x0 and x1 until
// there is a frame: they are a guest's, and no guest runs again.
// ---------------------------------------------------------------------------

.macro FATAL_ENTRY index
    .align 7
    msr sp_el0, x0
    msr tpidr_el0, x1
    mrs x0, tpidr_el2           // core index
    mov x1, #NOVA_EL2_STACK_STRIDE
    mul x0, x0, x1
    ldr x1, =(__stack_top - NOVA_EL2_STACK_FATAL_OFFSET - NOVA_TRAP_CTX_SIZE)
    sub x0, x1, x0              // x0 = the frame
    stp x2, x3, [x0, #16]
    mrs x2, sp_el0
    mrs x3, tpidr_el0
    stp x2, x3, [x0, #0]
    mov x1, #\index
    mov x2, sp                  // where the exception found it
    mov sp, x0
    b _handle_fatal
    .align 7
.endm

// ---------------------------------------------------------------------------
// Vector table — 16 entries × 128 bytes = 2048 bytes
// ---------------------------------------------------------------------------

    .align 11                   // 2^11 = 2048-byte alignment for VBAR_EL2

_vector_table:
    // --- Current EL with SP_EL0 (EL2t — unused, SPSel is never cleared) ---
    FATAL_ENTRY 0                     // +0x000 Synchronous
    FATAL_ENTRY 1                     // +0x080 IRQ
    FATAL_ENTRY 2                     // +0x100 FIQ
    FATAL_ENTRY 3                     // +0x180 SError

    // --- Current EL with SP_ELx (EL2h — EL2 self-trap path) ---
    FATAL_ENTRY 4                     // +0x200 Synchronous ← EL2 self-trap
    FATAL_ENTRY 5                     // +0x280 IRQ
    FATAL_ENTRY 6                     // +0x300 FIQ
    FATAL_ENTRY 7                     // +0x380 SError

    // --- Lower EL (AArch64) — primary guest trap path ---
    TRAP_ENTRY _handle_lower_sync     // +0x400 Synchronous ← HVC / data abort
    TRAP_ENTRY _handle_lower_irq      // +0x480 IRQ ← physical IRQ while guest runs
    FATAL_ENTRY 10                    // +0x500 FIQ
    FATAL_ENTRY 11                    // +0x580 SError

    // --- Lower EL (AArch32) --- (not used, but table must be complete)
    FATAL_ENTRY 12                    // +0x600 Synchronous
    FATAL_ENTRY 13                    // +0x680 IRQ
    FATAL_ENTRY 14                    // +0x700 FIQ
    FATAL_ENTRY 15                    // +0x780 SError
.size _vector_table, . - _vector_table

// ---------------------------------------------------------------------------
// _handle_lower_sync — Lower EL AArch64 synchronous exception
//
// Primary path for: HVC_AA64 (guest hypercalls), DATA_ABORT_LOWER (MMIO traps),
// INST_ABORT_LOWER.
// ---------------------------------------------------------------------------

.type _handle_lower_sync, @function
_handle_lower_sync:
    TRAP_SAVE_REST                  // x0 = TrapContext*
    bl el2_trap_lower_sync          // C++ guest entry (the core_vcpu component)
    b  _trap_restore_and_eret
.size _handle_lower_sync, . - _handle_lower_sync

// ---------------------------------------------------------------------------
// _handle_lower_irq — physical IRQ taken from the guest (HCR_EL2.IMO=1)
//
// The guest entry (core_vcpu) syncs, drains the GIC, commits any switch, and returns to the guest.
// ---------------------------------------------------------------------------

.type _handle_lower_irq, @function
_handle_lower_irq:
    TRAP_SAVE_REST                  // x0 = TrapContext*
    bl el2_trap_irq                 // C++ guest entry (the core_vcpu component)
    b  _trap_restore_and_eret
.size _handle_lower_irq, . - _handle_lower_irq

// ---------------------------------------------------------------------------
// _handle_fatal — every vector with no recovery path, on the fatal stack: EL2 self-traps, stray IRQ/FIQ/SError,
// AArch32. x1 = slot index (offset / 0x80), x2 = the sp the exception found. The self-loop, not an ERET, catches
// an accidental return from the handler.
// ---------------------------------------------------------------------------

.type _handle_fatal, @function
_handle_fatal:
    TRAP_SAVE_REST                  // x0 = TrapContext*
    bl el2_trap_fatal               // C++ handler (claims panic, dumps, halts)
    b .
.size _handle_fatal, . - _handle_fatal

// nova_guest_enter(x0 = frame): a core's first entry, with no trap to return from.
.global nova_guest_enter
.type nova_guest_enter, @function
nova_guest_enter:
    mov sp, x0
    // falls through into the trap-frame restore
.size nova_guest_enter, . - nova_guest_enter

// ---------------------------------------------------------------------------
// _trap_restore_and_eret — restore all guest registers and return to guest
//
// On entry: sp points to the TrapContext frame.
// Restores x0–x30, SP_EL1, ELR_EL2, SPSR_EL2, then issues ERET.
// Note: ESR_EL2 and FAR_EL2 are read-only system registers; not restored.
// ---------------------------------------------------------------------------

.type _trap_restore_and_eret, @function
_trap_restore_and_eret:
    // Restore ELR_EL2 and SPSR_EL2
    ldp x0, x1, [sp, #NOVA_CTX_OFF_ELR]
    msr elr_el2,  x0
    msr spsr_el2, x1

    // Restore SP_EL1 and x30
    ldp x30, x0, [sp, #NOVA_CTX_OFF_X30]
    msr sp_el1, x0

    // Restore x0–x29
    ldp x28, x29, [sp, #224]
    ldp x26, x27, [sp, #208]
    ldp x24, x25, [sp, #192]
    ldp x22, x23, [sp, #176]
    ldp x20, x21, [sp, #160]
    ldp x18, x19, [sp, #144]
    ldp x16, x17, [sp, #128]
    ldp x14, x15, [sp, #112]
    ldp x12, x13, [sp, #96]
    ldp x10, x11, [sp, #80]
    ldp x8,  x9,  [sp, #64]
    ldp x6,  x7,  [sp, #48]
    ldp x4,  x5,  [sp, #32]
    ldp x2,  x3,  [sp, #16]
    ldp x0,  x1,  [sp, #0]

    // Deallocate TrapContext frame
    add sp, sp, #NOVA_TRAP_CTX_SIZE

    eret
.size _trap_restore_and_eret, . - _trap_restore_and_eret
