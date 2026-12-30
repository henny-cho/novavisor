/* Layout of the IVC shared page as the guests divide it: two SPSC rings and a scratch tail. No VM reset clears
 * the page. Each ring has one producer and one consumer and no read-modify-write, so acquire/release suffices
 * even on Device memory:
 *
 *   ring 0 at +NOVA_IVC_RING0_OFF    (convention: lower VM index -> higher)
 *   ring 1 at +NOVA_IVC_RING1_OFF    (the reverse direction)
 *   scratch at +NOVA_IVC_SCRATCH_OFF (to the page end)
 *
 * Ring layout (offsets from the ring base; widx and ridx on separate 64-byte lines; indices wrap naturally):
 *   +0x00  widx (u32) — slots produced, monotonic; producer-owned   empty when widx == ridx
 *   +0x40  ridx (u32) — slots consumed;            consumer-owned   full when widx - ridx == NOVA_IVC_RING_SLOTS
 *   +0x80  slots[NOVA_IVC_RING_SLOTS] of u64 payloads
 *
 * Plain #defines only: this header must survive C and C++ alike. */

#ifndef NOVA_IVC_RING_H
#define NOVA_IVC_RING_H

/* Macros are the point here (C consumers) — the usual constexpr
 * guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_IVC_RING0_OFF   0x000
#define NOVA_IVC_RING1_OFF   0x800
#define NOVA_IVC_SCRATCH_OFF 0xF80

#define NOVA_IVC_RING_WIDX_OFF  0x00
#define NOVA_IVC_RING_RIDX_OFF  0x40
#define NOVA_IVC_RING_SLOTS_OFF 0x80

#define NOVA_IVC_RING_SLOTS 16 /* power of two; capacity == SLOTS */

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_IVC_RING_H */
