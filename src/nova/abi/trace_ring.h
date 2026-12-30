/* Trace region wire format: per-CPU overwriting event rings (no cross-core atomic) written by EL2 and read by the
 * host, which keeps its own cursor, re-reads `head` after copying and drops whatever the writer lapped meanwhile:
 *
 *   window = [max(cursor, head - capacity + 1), head)   +1: the writer at H is inside record H - capacity's slot
 *   lost   = (head - cursor) - |window|
 *
 * CNTPCT_EL0 stamps merge rings by `ts`. Plain #defines: the single source for the C++ writer and Python reader. */

#ifndef NOVA_TRACE_RING_H
#define NOVA_TRACE_RING_H

/* Macros are the point here (a non-C++ consumer parses this file) — the
 * usual constexpr guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

/* 'NVTRACE\0' little-endian, and the version of everything below it. */
#define NOVA_TRACE_MAGIC   0x004543415254564E
#define NOVA_TRACE_VERSION 6

/* Region header (64 B, one cache line). */
#define NOVA_TRACE_MAGIC_OFF   0x00
#define NOVA_TRACE_VERSION_OFF 0x08
#define NOVA_TRACE_RECSIZE_OFF 0x0C
#define NOVA_TRACE_STRIDE_OFF  0x10
#define NOVA_TRACE_RINGS_OFF   0x14
#define NOVA_TRACE_CAP_OFF     0x18 /* records per ring, derived at placement */
#define NOVA_TRACE_FREQ_OFF    0x1C /* CNTFRQ_EL0: ts -> seconds, one source */
#define NOVA_TRACE_EARLY_OFF   0x20 /* u32 events emitted before placement */
#define NOVA_TRACE_HEADER_SIZE 0x40

/* Per-ring header, then the records. `head` sits alone on its line: it
 * is the only field both sides touch. */
#define NOVA_TRACE_HEAD_OFF    0x00
#define NOVA_TRACE_RECORDS_OFF 0x40

/* One record: a power of two, so indexing is a mask and no record straddles a cache line. Three argument
 * words let an event carry what it is about without a side table. */
#define NOVA_TRACE_REC_SIZE 32
#define NOVA_TRACE_TS_OFF   0x00 /* u64 CNTPCT_EL0 */
#define NOVA_TRACE_TYPE_OFF 0x08 /* u16 NOVA_TRACE_EV_* */
#define NOVA_TRACE_CPU_OFF  0x0A /* u8  physical core */
#define NOVA_TRACE_FLAG_OFF 0x0B /* u8  reserved */
#define NOVA_TRACE_A_OFF    0x0C /* u32 */
#define NOVA_TRACE_B_OFF    0x10 /* u64 */
#define NOVA_TRACE_C_OFF    0x18 /* u64 */

/* Ring capacity is not a constant: the writer divides a board's reservation by its real ring count and
 * publishes the result. A reservation must hold one ring's peak fill over the host stall the design survives;
 * the peak is a per-second ceiling above measured boots (Linux ~42k/s/ring, mixed recovery ~35k), and each
 * run publishes its own figure through the bridge's budget. */
#define NOVA_TRACE_PEAK_PER_SEC 133000
#define NOVA_TRACE_HORIZON_MS   1000

/* The smallest ring that rule permits, derived so reserving too little fails the build. */
#define NOVA_TRACE_MIN_CAPACITY (NOVA_TRACE_PEAK_PER_SEC * NOVA_TRACE_HORIZON_MS / 1000)

/* The ABI ceiling on the header's `rings` and the writer's inline ring storage; a reader vets `rings`
 * against it before sizing anything. */
#define NOVA_TRACE_MAX_RINGS 4

/* A word carrying two values (`x|y` in the catalogue): the first in the low half, the second above the
 * shift. `a` is half the width of the other two words, so its halves are too. */
#define NOVA_TRACE_PAIR_A_SHIFT 16
#define NOVA_TRACE_PAIR_A_MASK  0xFFFF
#define NOVA_TRACE_PAIR_SHIFT   32
#define NOVA_TRACE_PAIR_MASK    0xFFFFFFFF

/* Event kinds. The bridge's event catalogue names the same moments for
 * its breakpoints; a stop point and a trace hook are one fact about the
 * firmware, so the numbering here and the names there stay together. */
/* TRAP and MMIO pair `a` with the vCPU slot it happened on, in the high half: a core runs many. */
#define NOVA_TRACE_EV_TRAP         1
#define NOVA_TRACE_EV_VGIC_BIND    2
#define NOVA_TRACE_EV_VGIC_POST    3
#define NOVA_TRACE_EV_VGIC_PRIVATE 4
#define NOVA_TRACE_EV_VGIC_INJECT  5
#define NOVA_TRACE_EV_VGIC_EOI     6

/* A core changed hands. `a` is the incoming vCPU and `c` the outgoing
 * one; `b` is when that outgoing vCPU came in, so the record is a span
 * of its residency. An outgoing NOVA_TRACE_NO_VCPU means the core stood
 * empty since its last guest retired, or since it came up. */
#define NOVA_TRACE_EV_SCHED_SWITCH 7
#define NOVA_TRACE_NO_VCPU         0xFFFFFFFFFFFFFFFFULL

#define NOVA_TRACE_EV_MMIO         8
#define NOVA_TRACE_EV_GIC_ACK      9
#define NOVA_TRACE_EV_CROSS_CALL   10
#define NOVA_TRACE_EV_IVC_DOORBELL 11
#define NOVA_TRACE_EV_PSCI         12
#define NOVA_TRACE_EV_UART_LINE    13
/* A DMA fault charged to a VM. `a` pairs the stream with the SMMU event type, `b` is the address the device
 * asked for, and `c` pairs the VM with the generation that faulted: the epoch its lifecycle claimed, or all ones for
 * the boot check's own. */
#define NOVA_TRACE_EV_SMMU_FAULT  14
#define NOVA_TRACE_EV_SMMU_ATTACH 15
#define NOVA_TRACE_EV_DMA_START   16

/* A host command and what became of it: EL2's only answer to the host, on one clock with its effects. `a` pairs
 * the opcode, zero when it is too wide for its half, with the result; `b` and `c` are its two arguments. */
#define NOVA_TRACE_EV_COMMAND 17

/* A soft timer serviced late. `b` is the deadline it was armed for, `c` the
 * Timer's address (the host names it from the image), and `ts` is when the
 * drain reached it — a span from due to done whose width is the latency sample. */
#define NOVA_TRACE_EV_TIMER_LATE 18

/* How long a guest took to reach its interrupt handler. Both endpoints
 * are the guest's: `b` is the deadline it armed and `c` the counter it
 * read on entry, rebased to CNTPCT by EL2. `ts` stays the moment EL2
 * wrote the record, which is after both, so the ring stays sorted. */
#define NOVA_TRACE_EV_IRQ_LATENCY 19

/* A VM lifecycle that ended. `a` pairs the VM with who asked for it and `b` is when it began, so the record is a
 * span: how long a reset or stop kept the VM out, or how long a start took. `c` pairs how it ended with the
 * generation it left behind. */
#define NOVA_TRACE_EV_VM_LIFECYCLE 20

/* How a lifecycle ended, read as a name family by its prefix the way
 * NOVA_CMD_OP_* is, so the name is the same word on both sides. */
#define NOVA_TRACE_LC_STOPPED      0
#define NOVA_TRACE_LC_RESTARTED    1
#define NOVA_TRACE_LC_LEFT_STOPPED 2
#define NOVA_TRACE_LC_DMA_FAILED   3
#define NOVA_TRACE_LC_STARTED      4

/* Who asked for a VM's lifecycle, a name family like the one above. */
#define NOVA_TRACE_BY_NONE       0 /* no lifecycle has touched the VM */
#define NOVA_TRACE_BY_BOOT       1 /* the image starts it on its own */
#define NOVA_TRACE_BY_HOST       2 /* a host command */
#define NOVA_TRACE_BY_MANAGER    3 /* a VM granted authority over it */
#define NOVA_TRACE_BY_GUEST      4 /* the VM itself */
#define NOVA_TRACE_BY_WATCHDOG   5 /* it missed its heartbeat window */
#define NOVA_TRACE_BY_VCPU_FAULT 6 /* one of its vCPUs faulted */
#define NOVA_TRACE_BY_DMA_FAULT  7 /* a device of its own faulted */

/* A stream's STE set to abort: blocked by a fault, or as its VM goes down.
 * The counterpart of SMMU_ATTACH, and the other runtime writer of the
 * table. `a` is the stream, `b` the VMID it was serving. */
#define NOVA_TRACE_EV_SMMU_ABORT 21

/* The first failure claiming the machine. `b` is the return address of
 * the claimant, which is the one thing every fatal path has — what it
 * failed on follows in the console report. `a`, `c` unused. */
#define NOVA_TRACE_EV_PANIC 22

/* A vCPU's wait (WFI or CPU_SUSPEND) that ended. `a` pairs the vCPU slot with what ended it, and `b` is when it
 * began, so the record is a span. It ends where the vCPU may run again: the next SCHED_SWITCH says it did. */
#define NOVA_TRACE_EV_VCPU_WAIT 23

#define NOVA_TRACE_WAIT_TIMER 0 /* the virtual timer it left armed came due */
#define NOVA_TRACE_WAIT_VIRQ  1 /* an interrupt became deliverable first, a timer's own among them */
#define NOVA_TRACE_WAIT_OFF   2 /* it was switched off while it waited */

/* A guest exception nothing could emulate, before its VM's recovery is decided. `a` pairs the vCPU slot with the
 * exception class, `b` is the instruction it struck and `c` FAR_EL2, which not every class sets: an abort does,
 * a trapped register access does not. */
#define NOVA_TRACE_EV_GUEST_FAULT 24

/* Codes the host writes into the same stream, a separate family far above the firmware's. A drain knows both
 * ends of a hole, so it writes the hole as a record that sorts, decodes and lands in a lane like any other. */
#define NOVA_TRACE_HOST_CODE_BASE 0x8000

/* A stretch nothing watched: a ring lapped before a drain, or events before the region existed. `ts` closes
 * the hole at the first surviving record, `cpu` names the ring, `a` counts the loss, and `b` opens it at the
 * last record handed out before (zero when unknown). */
#define NOVA_TRACE_HOST_EV_GAP 0x8000

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_TRACE_RING_H */
