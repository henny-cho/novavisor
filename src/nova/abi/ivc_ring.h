/* SPSC ring layout inside the IVC shared page, the single source for the guest helper guest_ring.h (also
 * host-tested). Two directional rings, each with one producer and one consumer and no read-modify-write, so
 * load-acquire/store-release suffices even on memory the guests map as Device:
 *
 *   ring 0 at +NOVA_IVC_RING0_OFF   (convention: lower VM index -> higher)
 *   ring 1 at +NOVA_IVC_RING1_OFF   (the reverse direction)
 *
 * Ring layout (per ring, offsets from the ring base):
 *   +0x00  widx (u32) — slots produced, mod-free monotonic; producer-owned
 *   +0x40  ridx (u32) — slots consumed;                     consumer-owned
 *   +0x80  slots[NOVA_IVC_RING_SLOTS] of u64 payloads
 *
 * widx and ridx sit on separate 64-byte lines; indices wrap naturally (power-of-two slots): empty when
 * widx == ridx, full when widx - ridx == NOVA_IVC_RING_SLOTS. The page tail (0xF80..) is demo scratch state.
 * Plain #defines only: this header must survive C and C++ alike. */

#ifndef NOVA_IVC_RING_H
#define NOVA_IVC_RING_H

/* Macros are the point here (C consumers) — the usual constexpr
 * guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_IVC_RING0_OFF 0x000
#define NOVA_IVC_RING1_OFF 0x800

#define NOVA_IVC_RING_WIDX_OFF  0x00
#define NOVA_IVC_RING_RIDX_OFF  0x40
#define NOVA_IVC_RING_SLOTS_OFF 0x80

#define NOVA_IVC_RING_SLOTS 16 /* power of two; capacity == SLOTS */

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_IVC_RING_H */
