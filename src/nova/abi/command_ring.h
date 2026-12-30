/* Host command ring over one page of hypervisor RAM: the workbench writes, EL2 drains. Unlike the trace ring
 * it refuses when full, so the producer learns at once. SPSC (the producer owns `widx`, the consumer `ridx`,
 * the release store on `widx` publishes a record); EL2 trusts none of it and answers with trace records.
 * The structs of nova/command.hpp and these #defines are the format. */

#ifndef NOVA_COMMAND_RING_H
#define NOVA_COMMAND_RING_H

/* Macros are the point here (a non-C++ consumer parses this file) — the
 * usual constexpr guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

/* 'NVCMD\0\0\0' little-endian, and the version of the whole format, its structs
 * included. */
#define NOVA_CMD_MAGIC 0x000000444D43564E
/* An older EL2's page has records where the rows now sit; the version is what refuses it. */
#define NOVA_CMD_VERSION 3

/* Header (one cache line), then the two indices on lines of their own, the only fields both sides touch.
 * EL2 drains on its own timer and declares the period, so a host reads how long a command may wait. */
#define NOVA_CMD_WIDX_OFF 0x40 /* u64, producer-owned: commands written */
#define NOVA_CMD_RIDX_OFF 0x80 /* u64, consumer-owned: commands taken */

/* One row per opcode this build carries out, written by its implementer: what a host reads to know what this
 * machine accepts. OPS_ keeps these out of the NOVA_CMD_OP_* name family. */
#define NOVA_CMD_OPS_OFF 0xC0
#define NOVA_CMD_OPS_CAP 16

/* An argument's meaning, so a reader offers it as such; lo > hi in a row's band accepts any value. */
#define NOVA_CMD_ARG_PLAIN  0
#define NOVA_CMD_ARG_VM     1 /* an index into this machine's guest table */
#define NOVA_CMD_ARG_MICROS 2 /* a duration */

/* The records begin where the rows end. */
#define NOVA_CMD_RECORDS_OFF 0x2C0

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
 * PSCI SYSTEM_OFF, SYSTEM_RESET, NOVA_HVC_FN_VM_START — so a reset the host
 * asks for and one a guest asks for are the same reset. */
#define NOVA_CMD_OP_STOP  4 /* a: VM index */
#define NOVA_CMD_OP_RESET 5 /* a: VM index */
#define NOVA_CMD_OP_START 6 /* a: VM index */

/* What became of a command, carried beside the opcode in the answering record. FULL is host-only: no slot, so EL2
 * never saw the command, but the numbers are one vocabulary. */
#define NOVA_CMD_RESULT_OK      0
#define NOVA_CMD_RESULT_UNKNOWN 1 /* an opcode this build does not implement */
#define NOVA_CMD_RESULT_RANGE   2 /* an argument outside what EL2 accepts */
#define NOVA_CMD_RESULT_STATE   3 /* well formed, but not something to do now */
#define NOVA_CMD_RESULT_FULL    4 /* host-only: no slot, never delivered */

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_COMMAND_RING_H */
