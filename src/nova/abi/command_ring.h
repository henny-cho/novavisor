/* Host command ring over one page of hypervisor RAM: the workbench writes, EL2 drains. Unlike the trace ring
 * it refuses when full, so the producer learns at once. SPSC (the producer owns `widx`, the consumer `ridx`,
 * the release store on `widx` publishes a record); EL2 trusts none of it and answers with trace records.
 * Plain #defines: the single source for the C++ consumer and the Python producer. */

#ifndef NOVA_COMMAND_RING_H
#define NOVA_COMMAND_RING_H

/* Macros are the point here (a non-C++ consumer parses this file) — the
 * usual constexpr guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

/* 'NVCMD\0\0\0' little-endian, and the version of everything below it. */
#define NOVA_CMD_MAGIC 0x000000444D43564E
/* An older EL2's page has records where the rows now sit; the version is what refuses it. */
#define NOVA_CMD_VERSION 3

/* Header (one cache line), then the two indices on lines of their own, the only fields both sides touch.
 * EL2 drains on its own timer and declares the period, so a host reads how long a command may wait. */
#define NOVA_CMD_MAGIC_OFF   0x00
#define NOVA_CMD_VERSION_OFF 0x08
#define NOVA_CMD_RECSIZE_OFF 0x0C
#define NOVA_CMD_SLOTS_OFF   0x10
#define NOVA_CMD_PERIOD_OFF  0x14 /* u32 microseconds between drains */
/* Row count and width, checked like the record size: a change means a different build. */
#define NOVA_CMD_NROWS_OFF 0x18 /* u32, rows this build filled */
#define NOVA_CMD_ROWSZ_OFF 0x1C /* u32, bytes per row */

#define NOVA_CMD_WIDX_OFF 0x40 /* u64, producer-owned: commands written */
#define NOVA_CMD_RIDX_OFF 0x80 /* u64, consumer-owned: commands taken */

/* One row per opcode this build carries out, written by its implementer: what a host reads to know what this
 * machine accepts. ROW_ and OPS_ (like REC_) keep these offsets out of the NOVA_CMD_OP_* name family. */
#define NOVA_CMD_OPS_OFF 0xC0
#define NOVA_CMD_OPS_CAP 16
#define NOVA_CMD_OPS_ROW 32

#define NOVA_CMD_ROW_OP_OFF    0x00 /* u16, the opcode this row describes */
#define NOVA_CMD_ROW_WORDS_OFF 0x02 /* u8, how many of a, b this op reads */
#define NOVA_CMD_ROW_AKIND_OFF 0x03 /* u8 NOVA_CMD_ARG_* */
#define NOVA_CMD_ROW_BKIND_OFF 0x04 /* u8 NOVA_CMD_ARG_* */
#define NOVA_CMD_ROW_A_OFF     0x08 /* u32 lo, hi, def */
#define NOVA_CMD_ROW_B_OFF     0x14 /* u32 lo, hi, def */

/* An argument's meaning, so a reader offers it as such; lo > hi in a row's band accepts any value. */
#define NOVA_CMD_ARG_PLAIN  0
#define NOVA_CMD_ARG_VM     1 /* an index into this machine's guest table */
#define NOVA_CMD_ARG_MICROS 2 /* a duration */

#define NOVA_CMD_RECORDS_OFF 0x2C0

/* One command: an opcode and two argument words, the pair the answering trace record carries in `b` and `c`,
 * so neither side repacks. REC_ keeps these offsets out of the NOVA_CMD_OP_* name family. */
#define NOVA_CMD_REC_SIZE   24
#define NOVA_CMD_REC_OP_OFF 0x00 /* u64 NOVA_CMD_OP_* */
#define NOVA_CMD_REC_A_OFF  0x08 /* u64 */
#define NOVA_CMD_REC_B_OFF  0x10 /* u64 */

/* One page, the host's whole read-write mapping, and the largest power-of-two depth it holds: a page by
 * choice, unlike the trace ring's board reservation. */
#define NOVA_CMD_PAGE  4096
#define NOVA_CMD_SLOTS 128

/* The vocabulary: every opcode runs EL2 code, the one place that validates; the rows say which a build
 * carries out. Opcodes stay small and dense because the answer packs one into 16 bits. */
#define NOVA_CMD_OP_MARK  1 /* a: free tag — records the moment and nothing else */
#define NOVA_CMD_OP_SPI   2 /* a: VM index, b: virtual INTID */
#define NOVA_CMD_OP_SLICE 3 /* a: scheduler slice, in microseconds */
/* VM power. Each runs the path its guest-facing twin already runs —
 * PSCI SYSTEM_OFF, SYSTEM_RESET, HVC_VM_START — so a reset the host
 * asks for and one a guest asks for are the same reset. */
#define NOVA_CMD_OP_STOP  4 /* a: VM index */
#define NOVA_CMD_OP_RESET 5 /* a: VM index */
#define NOVA_CMD_OP_START 6 /* a: VM index */

/* The answering trace record's first word: opcode in the low half, result in the high half, declared once for
 * writer and reader. An opcode too wide for its half is reported as zero, which no opcode is. */
#define NOVA_CMD_ANSWER_SHIFT 16
#define NOVA_CMD_ANSWER_MASK  0xFFFF

/* What became of a command, carried beside the opcode in the answering record. FULL is producer-side: no slot,
 * so EL2 never saw the command, but it shares the vocabulary. */
#define NOVA_CMD_RESULT_OK      0
#define NOVA_CMD_RESULT_UNKNOWN 1 /* an opcode this build does not implement */
#define NOVA_CMD_RESULT_RANGE   2 /* an argument outside what EL2 accepts */
#define NOVA_CMD_RESULT_STATE   3 /* well formed, but not something to do now */
#define NOVA_CMD_RESULT_FULL    4 /* producer-side: no slot, never delivered */

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_COMMAND_RING_H */
