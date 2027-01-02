"""Address translation: descriptor encodings read from the hypervisor's headers, and the walk over them.

Stage 2 carries the memory type in the descriptor; Stage 1 indexes the MAIR of whoever owns the tables.
A guest's Stage 1 takes its geometry from TCR_EL1, its memory types from MAIR_EL1 and its tables from IPA space,
read via `GuestReader`.
"""

from __future__ import annotations

import struct
from collections.abc import Callable
from dataclasses import dataclass, replace
from functools import partial
from typing import NamedTuple, Protocol

from ..core import config
from ..image import abi

_VMSA = config.REPO / "src" / "nova" / "arch" / "vmsa"
STAGE2_DESCRIPTOR = _VMSA / "stage2_descriptor.hpp"
STAGE1_TABLES = _VMSA / "stage1_tables.hpp"
STE_MODEL = config.REPO / "src" / "nova" / "arch" / "smmuv3" / "ste.hpp"

# The granule seeds the readers that spell kPageShift/kPageSize.
_GRANULE = abi.read_constexprs(abi.GRANULE, abi.read_defines(abi.GRANULE_H, ["NOVA_PAGE_SHIFT"]))
_S2 = abi.read_constexprs(STAGE2_DESCRIPTOR, _GRANULE)
_S2.update(abi.read_constexprs(abi.STAGE2_BUILDER, _GRANULE | _S2))
_S1 = abi.read_constexprs(STAGE1_TABLES, _GRANULE)
# Which table set a device stream walks. Its geometry fields come from
# the Stage 2 definition, so that dictionary seeds the read.
STE = abi.read_constexprs(STE_MODEL, _S2)

# A descriptor is one 64-bit word at every level of both regimes.
DESCRIPTOR_BYTES = 8
# What TBI takes out of an input address: the architecture's top byte.
_TAG_BITS = 8
_ADDRESS_BITS = 64
# The level whose entries are one granule; coarser levels count down.
_GRANULE_LEVEL = 3
# ARM ARM DDI0487 §D8.2.6: for a 4 KiB granule VTCR_EL2.SL0 names the
# level a Stage 2 walk starts at. Here to hold T0SZ and SL0 — two
# declarations of one geometry — against each other.
_SL0_START_LEVEL = {0b00: 2, 0b01: 1, 0b10: 0, 0b11: 3}


@dataclass(frozen=True)
class Geometry:
    """How a walk descends: each level's index shift (coarsest first) and its architectural level number.

    `fill` is what the bits above `address_bits` must be (0 low half or Stage 2, all ones high half);
    `tagged` drops the top byte first (TBI).
    """

    name: str
    shifts: tuple[int, ...]
    levels: tuple[int, ...]
    entries: int
    address_bits: int
    fill: int = 0
    tagged: bool = False

    @property
    def top(self) -> int:
        """How many bits of the input this regime reads at all."""
        return _ADDRESS_BITS - (_TAG_BITS if self.tagged else 0)

    def holds(self, address: int) -> bool:
        """Is this address in this regime's half?"""
        above = (address & ((1 << self.top) - 1)) >> self.address_bits
        return above == (((1 << (self.top - self.address_bits)) - 1) if self.fill else 0)

    def within(self, address: int) -> int:
        """The part of the address a walk indexes with."""
        return address & ((1 << self.address_bits) - 1)

    @property
    def table_bytes(self) -> int:
        return self.entries * DESCRIPTOR_BYTES

    @property
    def depth(self) -> int:
        return len(self.shifts)

    def index(self, address: int, depth: int) -> int:
        """Which slot of the table at `depth` this address selects."""
        return (address >> self.shifts[depth]) & (self.entries - 1)

    def span(self, depth: int) -> int:
        """How much address space one entry at `depth` covers."""
        return 1 << self.shifts[depth]


def _geometry(
    name: str,
    shifts: tuple[int, ...],
    entries: int,
    address_bits: int,
    starts_at: int | None = None,
    fill: int = 0,
    tagged: bool = False,
) -> Geometry:
    """Build one regime's geometry; `ValueError` when its declarations disagree.

    The finest level indexes the granule, so its shift is the granule and the coarser levels count down from there.
    """
    if not shifts:
        raise ValueError(f"{name}: a {address_bits}-bit input leaves no level to index")
    index_bits = entries.bit_length() - 1
    if 1 << index_bits != entries:
        raise ValueError(f"{name} has {entries} entries per table, not a power of two")
    levels = tuple(_GRANULE_LEVEL - (shift - shifts[-1]) // index_bits for shift in shifts)
    # The top level's index has to reach the top of the input address and
    # no further; one bit either way starts the walk at a different level
    # than the tables were built for.
    if not shifts[0] < address_bits <= shifts[0] + index_bits:
        raise ValueError(
            f"{name} indexes from bit {shifts[0]} but its input is {address_bits} bits"
        )
    if starts_at is not None and starts_at != levels[0]:
        raise ValueError(
            f"{name} is configured to walk from L{starts_at}, "
            f"but a {address_bits}-bit input starts at L{levels[0]}"
        )
    built = Geometry(name, shifts, levels, entries, address_bits, fill, tagged)
    # The bits above the input are what says which half an address is in,
    # so a regime that reads none of them can answer neither half.
    if built.top <= address_bits:
        raise ValueError(f"{name} reads {built.top} bits but indexes {address_bits} of them")
    return built


def _declared(name: str, *shape, **bits) -> Geometry:
    """A geometry this build's headers declare: one that contradicts itself is a broken build and ends the program."""
    try:
        return _geometry(name, *shape, **bits)
    except ValueError as error:
        raise SystemExit(f"nova workbench: {error}") from error


STAGE2 = _declared(
    "stage2",
    (_S2["kL1Shift"], _S2["kL2Shift"], _S2["kL3Shift"]),
    _S2["kTableEntries"],
    64 - _S2["kT0sz"],
    starts_at=_SL0_START_LEVEL[_S2["kSl0"]],
)

# The EL2 builder names its levels by what one entry covers rather than
# by where the index sits, so the shifts come back out of the sizes.
STAGE1 = _declared(
    "el2-stage1",
    tuple(
        block.bit_length() - 1 for block in (_S1["kBlockL1"], _S1["kBlockL2"], _GRANULE["kPageSize"])
    ),
    _S1["kEntries"],
    _S1["kVaLimit"].bit_length() - 1,
)


# TCR_EL1.TG0 and TG1 encode the same three granules differently, so
# each half reads its own table. ARM ARM DDI0487 §D8.2.9.
_TG0_GRANULE = {0b00: 12, 0b01: 16, 0b10: 14}
_TG1_GRANULE = {0b01: 14, 0b10: 12, 0b11: 16}


def guest_geometry(tcr: int, high: bool) -> Geometry:
    """Build one half of a guest's Stage 1 geometry from its live TCR_EL1.

    Raises `ValueError` for a reserved granule, or a size that leaves no level to index or no bit to tell the halves
    apart: the guest wrote it, so it is an input. Whether the half is enabled at all is the caller's question.
    """
    table = _TG1_GRANULE if high else _TG0_GRANULE
    field = (tcr >> (30 if high else 14)) & 0b11
    if field not in table:
        raise ValueError(f"TCR_EL1.TG{int(high)} = {field:#04b} is reserved")
    granule = table[field]
    address_bits = _ADDRESS_BITS - (((tcr >> 16) if high else tcr) & 0b111111)
    index_bits = granule - 3
    return _geometry(
        f"guest-stage1-{'high' if high else 'low'}",
        tuple(range(granule, address_bits, index_bits))[::-1],
        1 << index_bits,
        address_bits,
        fill=1 if high else 0,
        tagged=bool(tcr & (1 << (38 if high else 37))),  # TBI1 / TBI0
    )


def guest_half_enabled(tcr: int, high: bool) -> bool:
    """Has the guest left this half translating? TCR_EL1.EPD1 / EPD0."""
    return not tcr & (1 << (23 if high else 7))


class Rights(NamedTuple):
    """What one exception level may do where a walk ends."""

    readable: bool
    writable: bool
    executable: bool


@dataclass(frozen=True)
class Descriptor:
    """One table slot as the hardware reads it.

    `output` is the next table for a table descriptor and the mapped
    address for a leaf. The permission fields mean anything only at a
    leaf, where the walk ends and the access is decided. `el0` is set
    only where EL0 shares the regime; the others are then EL1's, which
    reads whatever is mapped.
    """

    raw: int
    kind: str  # invalid | table | block | page
    output: int = 0
    writable: bool = False
    executable: bool = False
    accessed: bool = False
    memory: str = ""
    el0: Rights | None = None

    @property
    def maps(self) -> bool:
        """Does this descriptor end a walk with an output address?"""
        return self.kind in ("block", "page")


_S2_MEMORY = {
    _S2["kMemAttrNormalWB"]: "normal-wb",
    _S2["kMemAttrDeviceNGnRE"]: "device-nGnRE",
}
# The types one MAIR byte names, by ARM ARM DDI0487 MAIR_EL1; the two EL2 uses are its header's.
_MAIR_MEMORY = {
    0x00: "device-nGnRnE",
    _S1["kMairDeviceNGnRE"]: "device-nGnRE",
    0x08: "device-nGRE",
    0x0C: "device-GRE",
    0x44: "normal-nc",
    0xBB: "normal-wt",
    _S1["kMairNormalWb"]: "normal-wb",
}
# What a Stage 1 leaf says in a regime EL0 shares, and EL2's own does not. ARM ARM DDI0487 §D8.3, §D8.4.
_AP_EL0 = 1 << 6
_PXN = 1 << 53


def _stage2_attributes(raw: int) -> dict[str, object]:
    # S2AP is a two-bit read/write pair; the header's "write only" value
    # is the write bit, so its position stays the header's business.
    s2ap = (raw & _S2["kS2apMask"]) >> _S2["kS2apShift"]
    attr = (raw & _S2["kMemAttrMask"]) >> _S2["kMemAttrShift"]
    return {
        "writable": bool(s2ap & _S2["kS2apWriteOnly"]),
        "executable": not raw & _S2["kXnBit"],
        "accessed": bool(raw & _S2["kAfBit"]),
        "memory": _S2_MEMORY.get(attr, f"memattr:{attr:#x}"),
    }


def _stage1_shared(raw: int, mair: int) -> dict[str, object]:
    """The fields every Stage 1 leaf spells alike; who may execute is each regime's own."""
    index = (raw & _S1["kAttrIndxMask"]) >> _S1["kAttrIndxShift"]
    attr = (mair >> (8 * index)) & 0xFF
    return {
        "writable": not raw & _S1["kApReadOnly"],
        "accessed": bool(raw & _S1["kAfBit"]),
        "memory": _MAIR_MEMORY.get(attr, f"mair:{attr:#04x}"),
    }


def _el2_attributes(raw: int) -> dict[str, object]:
    # A single-privilege regime: AP[1] is RES1 and only AP[2] carries
    # meaning, so read-only is the whole of the permission.
    return _stage1_shared(raw, _S1["kMairEl2"]) | {"executable": not raw & _S1["kXnBit"]}


def _guest_attributes(raw: int, mair: int) -> dict[str, object]:
    # EL2's execute-never bit is EL0's here and EL1 has its own; EL1 never executes what EL0 may write.
    shared = _stage1_shared(raw, mair)
    reached = bool(raw & _AP_EL0)
    el0 = Rights(reached, reached and bool(shared["writable"]), not raw & _S1["kXnBit"])
    return shared | {"executable": not (raw & _PXN or el0.writable), "el0": el0}


@dataclass(frozen=True)
class Format:
    """One regime's descriptor encoding, and its walk geometry.

    `wxn` is whether the regime's control register forbids writable and
    executable together — read from the firmware, where EL2 sets
    SCTLR_EL2.WXN and a guest's Stage 2 grants both on purpose.
    """

    geometry: Geometry
    type_mask: int
    type_invalid: int
    type_block: int
    output_mask: int
    attributes: Callable[[int], dict[str, object]]
    wxn: bool = False

    def decode(self, raw: int, depth: int) -> Descriptor:
        """Decode one slot of the table at `depth`, which tells a table from a page.

        A last-level block is invalid; a leaf's output is aligned to what it maps, so tree and probe agree.
        """
        leaf = depth == self.geometry.depth - 1
        bits = raw & self.type_mask
        if bits == self.type_invalid:
            return Descriptor(raw, "invalid")
        if bits == self.type_block:
            if leaf:
                return Descriptor(raw, "invalid")
            kind = "block"
        else:
            kind = "page" if leaf else "table"
        output = raw & self.output_mask
        if kind == "table":
            return Descriptor(raw, kind, output)
        return Descriptor(
            raw, kind, output & ~(self.geometry.span(depth) - 1), **self.attributes(raw)
        )


def _format(constants: dict[str, int], geometry: Geometry, attributes, wxn: bool = False) -> Format:
    """One regime's Format, from the dictionary its header was read into.

    Both headers name these fields the same way, so the two regimes are
    one construction over two dictionaries.
    """
    return Format(
        geometry=geometry,
        type_mask=constants["kTypeMask"],
        type_invalid=constants["kTypeInvalid"],
        type_block=constants["kTypeBlock"],
        output_mask=constants["kOutputAddrMask"],
        attributes=attributes,
        wxn=wxn,
    )


STAGE2_FORMAT = _format(_S2, STAGE2, _stage2_attributes)
STAGE1_FORMAT = _format(
    _S1, STAGE1, _el2_attributes, wxn=bool(_S1["kSctlrEl2"] & _S1["kSctlrWxn"])
)


def guest_format(geometry: Geometry, mair: int) -> Format:
    """A guest's own Stage 1, its memory types named by its live MAIR_EL1.

    Rights are the leaf's alone: SCTLR_EL1.WXN, and what a table descriptor withholds from everything beneath it
    (APTable, PXNTable, UXNTable), are not read.
    """
    return _format(_S1, geometry, partial(_guest_attributes, mair=mair))


class Stage2Fault(ValueError):
    """A guest table read that the guest's Stage 2 refused (the architecture's S1PTW).

    Its own type: an unmapped guest address is the guest's fault, an unmapped guest table the hypervisor's.
    """

    def __init__(self, ipa: int, found: "Probe"):
        super().__init__(f"stage-2 {found.fault or 'fault'} at L{found.level} for {ipa:#x}")


@dataclass(frozen=True)
class GuestReader:
    """A guest's IPA space, read through its own Stage 2; raises `Stage2Fault` where that maps nothing."""

    reader: object
    root: int

    def read_bytes(self, ipa: int, size: int) -> bytes:
        found = probe(self.reader, STAGE2_FORMAT, self.root, ipa)
        if found.output is None:
            raise Stage2Fault(ipa, found)
        return self.reader.read_bytes(found.output, size)


# --- The walk ---------------------------------------------------------------
#
# Pure functions over a `MemoryReader` and a `Format`. The bytes come
# from mapped RAM or from a recorded copy and nothing here knows which,
# which is what lets a replay answer a question it never recorded.


class MemoryReader(Protocol):
    """Bytes at a physical address, wherever they come from."""

    def read_bytes(self, pa: int, size: int) -> bytes: ...


@dataclass(frozen=True)
class Step:
    """One level of a probe: the table read, the slot, what was in it."""

    depth: int
    index: int
    table: int
    descriptor: Descriptor


@dataclass(frozen=True)
class Probe:
    """Where one address lands.

    `output` is the translated address when the walk completed and
    `fault` says why it did not otherwise. `level` is where it ended
    either way — the number a translation fault reports in ESR_EL2.
    """

    address: int
    steps: tuple[Step, ...]
    level: int
    output: int | None = None
    fault: str = ""


@dataclass(frozen=True)
class Node:
    """A table slot, or a run of slots identical but for consecutive output addresses.

    Table descriptors never fold: each points somewhere else.
    """

    depth: int
    index: int
    count: int
    base: int
    descriptor: Descriptor
    children: tuple[Node, ...] = ()


@dataclass(frozen=True)
class Tree:
    """Every mapping under one root; invalid slots are absent.

    `read` counts tables fetched, `unreadable` names those that could not be, `truncated` marks the limit.
    """

    root: int
    nodes: tuple[Node, ...]
    read: int
    unreadable: tuple[int, ...] = ()
    truncated: bool = False


class _Walk:
    """One traversal, and the tables it is allowed to read.

    The limit is the pool the firmware built these tables from: wanting
    more means following a word that is not a table pointer, which
    unbounded costs the reader a gigabyte of reads.
    """

    def __init__(self, reader: MemoryReader, fmt: Format, limit: int):
        self.reader = reader
        self.fmt = fmt
        self.limit = limit
        self.read = 0
        self.unreadable: list[int] = []
        self.truncated = False

    def table(self, pa: int) -> tuple[int, ...] | None:
        if self.read >= self.limit:
            self.truncated = True
            return None
        self.read += 1
        geometry = self.fmt.geometry
        try:
            raw = self.reader.read_bytes(pa, geometry.table_bytes)
        except ValueError:
            # Whichever layer refused it: a tree names the table rather
            # than the reason, and `read` says how far it got.
            self.unreadable.append(pa)
            return None
        return struct.unpack(f"<{geometry.entries}Q", raw)


def probe(reader: MemoryReader, fmt: Format, root: int, address: int) -> Probe:
    """Follow one address down, the way the hardware would.

    One descriptor per level rather than a table: a probe is one path,
    and the rest of each table is not on it.
    """
    geometry = fmt.geometry
    if not geometry.holds(address):
        return Probe(address, (), geometry.levels[0], fault="address-size")
    inside = geometry.within(address)
    steps: list[Step] = []
    table = root
    for depth in range(geometry.depth):
        index = geometry.index(inside, depth)
        try:
            raw = reader.read_bytes(table + index * DESCRIPTOR_BYTES, DESCRIPTOR_BYTES)
        except Stage2Fault:
            # This regime's table is itself an address that needs
            # translating, and that translation is the one that failed.
            return Probe(address, tuple(steps), geometry.levels[depth], fault="s1ptw")
        except ValueError:
            return Probe(address, tuple(steps), geometry.levels[depth], fault="unreadable")
        descriptor = fmt.decode(int.from_bytes(raw, "little"), depth)
        steps.append(Step(depth, index, table, descriptor))
        if descriptor.kind == "invalid":
            return Probe(address, tuple(steps), geometry.levels[depth], fault="translation")
        if descriptor.maps:
            # The output is already aligned to what it maps; the offset
            # into it comes from the address being translated.
            offset = inside & (geometry.span(depth) - 1)
            return Probe(
                address, tuple(steps), geometry.levels[depth], output=descriptor.output | offset
            )
        table = descriptor.output
    return Probe(address, tuple(steps), geometry.levels[-1], fault="translation")


def tree(reader: MemoryReader, fmt: Format, root: int, limit: int) -> Tree:
    """Everything one root maps, folded into runs."""
    walk = _Walk(reader, fmt, limit)
    nodes = _descend(walk, root, 0, 0)
    return Tree(root, nodes, walk.read, tuple(walk.unreadable), walk.truncated)


def _descend(walk: _Walk, table: int, depth: int, base: int) -> tuple[Node, ...]:
    words = walk.table(table)
    if words is None:
        return ()
    span = walk.fmt.geometry.span(depth)
    nodes: list[Node] = []
    for index, raw in enumerate(words):
        descriptor = walk.fmt.decode(raw, depth)
        if descriptor.kind == "invalid":
            continue
        at = base + index * span
        if descriptor.kind == "table":
            under = _descend(walk, descriptor.output, depth + 1, at)
            nodes.append(Node(depth, index, 1, at, descriptor, under))
        elif nodes and _extends(nodes[-1], descriptor, index, span, walk.fmt.output_mask):
            nodes[-1] = replace(nodes[-1], count=nodes[-1].count + 1)
        else:
            nodes.append(Node(depth, index, 1, at, descriptor))
    return tuple(nodes)


def _extends(node: Node, descriptor: Descriptor, index: int, span: int, output_mask: int) -> bool:
    """Is this slot the next step of the run `node` already holds?

    Everything outside the output address field has to match, decoded or
    not: a hint this does not read is still a difference, and folding
    across it would report a region the builder never wrote.
    """
    return (
        node.descriptor.kind == descriptor.kind
        and node.index + node.count == index
        and node.descriptor.output + node.count * span == descriptor.output
        and node.descriptor.raw & ~output_mask == descriptor.raw & ~output_mask
    )
