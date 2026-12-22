/* Telemetry region wire format: EL2 copies firmware globals into slots, each guarded by a sequence word (odd
 * while writing, 0 until the first copy, unchanged when a later one came out identical) and stamped with
 * CNTPCT_EL0, the trace clock.
 * A slot is identified by the address of the global it copies; the host's DWARF says what its bytes mean.
 * Plain #defines: the single source for the C++ publisher and the Python reader. */

#ifndef NOVA_TELEMETRY_H
#define NOVA_TELEMETRY_H

/* Macros are the point here (a non-C++ consumer parses this file) — the
 * usual constexpr guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

/* 'NVTLM\0\0\0' little-endian, and the version of everything below it. */
#define NOVA_TLM_MAGIC   0x0000004D4C54564E
#define NOVA_TLM_VERSION 1

/* Region header (one cache line). EL2 declares its period and per-turn budget, so a reader bounds staleness
 * as (bytes / budget) turns times the period. */
#define NOVA_TLM_MAGIC_OFF    0x00
#define NOVA_TLM_VERSION_OFF  0x08
#define NOVA_TLM_SLOTS_OFF    0x0C /* u32 slots declared at init */
#define NOVA_TLM_MAXSLOTS_OFF 0x10 /* u32 the ceiling this build offers */
#define NOVA_TLM_DESCSIZE_OFF 0x14 /* u32 descriptor stride */
#define NOVA_TLM_PERIOD_OFF   0x18 /* u32 microseconds between turns */
#define NOVA_TLM_BUDGET_OFF   0x1C /* u32 bytes one turn may copy */
#define NOVA_TLM_BYTES_OFF    0x20 /* u32 bytes all slots hold together */
#define NOVA_TLM_FREQ_OFF     0x24 /* u32 CNTFRQ_EL0: stamp -> seconds */
#define NOVA_TLM_HEADER_SIZE  0x40

/* One descriptor, at a fixed stride so a reader resolves a slot once at attach; `seq` sits beside the fields
 * it guards, so a change poll touches one line per slot. */
#define NOVA_TLM_DESC_SIZE       32
#define NOVA_TLM_DESC_SOURCE_OFF 0x00 /* u64 address of the global copied */
#define NOVA_TLM_DESC_SEQ_OFF    0x08 /* u64 odd while writing, else even; 0: never copied */
#define NOVA_TLM_DESC_STAMP_OFF  0x10 /* u64 CNTPCT_EL0 when it last moved */
#define NOVA_TLM_DESC_AT_OFF     0x18 /* u32 payload offset from region base */
#define NOVA_TLM_DESC_BYTES_OFF  0x1C /* u32 payload bytes */

/* The descriptor table shares the first page with the header; payloads start on the next one. */
#define NOVA_TLM_MAX_SLOTS   64
#define NOVA_TLM_PAYLOAD_OFF 0x1000

/* Room for today's spans (a little over 20 KiB) with margin; a slot that does not fit is not published. */
#define NOVA_TLM_PAYLOAD_BYTES 0x8000
#define NOVA_TLM_REGION_SIZE   (NOVA_TLM_PAYLOAD_OFF + NOVA_TLM_PAYLOAD_BYTES)

/* Payload alignment: copy_changed moves whole words while both sides are aligned. */
#define NOVA_TLM_ALIGN 8

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_TELEMETRY_H */
