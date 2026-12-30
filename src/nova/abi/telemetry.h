/* Telemetry region wire format: EL2 copies firmware globals into slots, each guarded by a sequence word (odd
 * while writing, 0 until the first copy, unchanged when a later one came out identical) and stamped with
 * CNTPCT_EL0, the trace clock.
 * A slot is identified by the address of the global it copies; the host's DWARF says what its bytes mean.
 * The structs of nova/telemetry.hpp and these #defines are the format. */

#ifndef NOVA_TELEMETRY_H
#define NOVA_TELEMETRY_H

/* Macros are the point here (a non-C++ consumer parses this file) — the
 * usual constexpr guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

/* 'NVTLM\0\0\0' little-endian, and the version of the whole format, its structs
 * included. */
#define NOVA_TLM_MAGIC   0x0000004D4C54564E
#define NOVA_TLM_VERSION 2

/* Region header (one cache line). EL2 declares its period and per-turn budget, so a reader bounds staleness
 * as (bytes / budget) turns times the period. The descriptors follow it, and each says where its payload is. */
#define NOVA_TLM_HEADER_SIZE 0x40

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_TELEMETRY_H */
