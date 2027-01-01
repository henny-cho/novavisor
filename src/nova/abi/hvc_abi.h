/* Guest <-> hypervisor HVC IDs, shared with the guest stubs and guest assembly (plain #defines only).
 * SMCCC: ID in x0, arguments in x1..x6, result in x0, `hvc #0`. The server beside each ID claims it in
 * the HVC route table at boot, a second claim stops the boot; an ID whose server the composition leaves
 * out answers NOT_SUPPORTED (-1). */

#ifndef NOVA_HVC_ABI_H
#define NOVA_HVC_ABI_H

// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)
#define NOVA_HVC_FN_PUTS  0x1000 /* guest_console */
#define NOVA_HVC_FN_PUTC  0x1001 /* guest_console */
#define NOVA_HVC_FN_EXIT  0x1002 /* guest_console */
#define NOVA_HVC_FN_YIELD 0x1003 /* core_vcpu */

/* HEARTBEAT: x1 = window in ms; re-arms the caller's watchdog to now + window, 0 disarms.
 * A missed window warm-resets the VM. Returns 0. */
#define NOVA_HVC_FN_HEARTBEAT 0x1004 /* watchdog */

/* VM_START: x1 = guest_table index of a VM that is not running; it runs at the next yield.
 * Returns 0 once accepted: a boot that then fails is told on the console and in its lifecycle record. Returns -1 for
 * an invalid index, a running or isolated VM, or a VM the caller's config does not manage. */
#define NOVA_HVC_FN_VM_START 0x1005 /* vm_power */

/* IVC_DOORBELL: x1 = target guest_table index (an IVC peer, or the caller); injects
 * NOVA_IVC_DOORBELL_VINTID (an SGI) into the target VM. Returns 0, or -1 when the target is invalid,
 * not running, or not a peer. */
#define NOVA_HVC_FN_IVC_DOORBELL 0x1100 /* ivc */
#define NOVA_IVC_DOORBELL_VINTID 0

/* TIMER_SET: x1 = delay in counter ticks; the calling vCPU's own one-shot (re-arming moves it), injects
 * NOVA_TIMER_VINTID on expiry. Returns 0. */
#define NOVA_HVC_FN_TIMER_SET 0x1200 /* core_timer */

/* DMA_FAULT_INJECT: the EL2-owned test device DMAs just past the caller's window; owner VM only.
 * Returns 0, or -1 without an active assignment. */
#define NOVA_HVC_FN_DMA_FAULT_INJECT 0x1300 /* dma_probe */

/* DIAG_EL2_FAULT: fault EL2 itself (W^X write into its .rodata) so the panic path runs in CI.
 * Never returns where served. */
#define NOVA_HVC_FN_DIAG_EL2_FAULT 0x1400 /* diag_hvc */

/* DIAG_IRQ_SAMPLE: x1 = acked vINTID, x2 = armed deadline, x3 = counter at handler entry, in
 * the guest's virtual time; EL2 rebases them into one trace record. Returns nothing where served. */
#define NOVA_HVC_FN_DIAG_IRQ_SAMPLE 0x1401 /* diag_hvc */

/* DIAG_UNBOUND_SERVICE: call a cib service no component exports, so cib's uninitialized stub panics through
 * stdx in CI. Never returns where served. */
#define NOVA_HVC_FN_DIAG_UNBOUND_SERVICE 0x1402 /* diag_hvc */

/* DIAG_EL2_OVERFLOW: recurse until EL2's stack meets its guard page, so the report is made without that stack
 * in CI. Never returns where served. */
#define NOVA_HVC_FN_DIAG_EL2_OVERFLOW 0x1403 /* diag_hvc */

/* Virtual timer PPI as the guest sees it, for TIMER_SET and native CNTV expiry alike. The guest
 * must enable it at its redistributor first. */
#define NOVA_TIMER_VINTID 27
// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_HVC_ABI_H */
