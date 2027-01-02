"""The translation regimes a run has, and the tables behind them.

The roster is re-read every poll (a guest enables its MMU late); EL2's tables, written once in init,
are copied once.
"""

from __future__ import annotations

from dataclasses import dataclass, replace

from ..image import abi, elfsym, observe
from . import translation
from .observations import EL1_BANKS, OBSERVATIONS, Obs
from .regions import NOT_YET, Refused
from .snapshot import Reading, settled

# vCPU slots are flat: a VM owns a fixed stride of them, so a slot names
# its VM by division rather than by a table this file would keep.
_VCPUS_PER_VM = abi.MAX_VCPUS_PER_VM


def _banks() -> Obs:
    """The published bank a guest's Stage 1 is rooted in, read together with the stamp that dates it.

    Two fields of one struct: read apart, a root could be dated by a later sync than its own.
    """
    by_topic = {obs.topic: obs for obs in OBSERVATIONS}
    bank = by_topic[EL1_BANKS]
    return replace(bank, fields=(*bank.fields, *by_topic[bank.as_of].fields))


_BANKS = _banks()

# Descriptor formats by the name the wire calls their kind, so the two
# cannot drift.
FORMATS = {
    fmt.geometry.name: fmt for fmt in (translation.STAGE2_FORMAT, translation.STAGE1_FORMAT)
}


def _field(info: elfsym.TypeInfo, name: str) -> elfsym.Field:
    for member in info.fields:
        if member.name == name:
            return member
    raise KeyError(f"{info.name or info.kind} has no field {name!r}")


def _word(reader, pa: int) -> int:
    return int.from_bytes(reader.read_bytes(pa, translation.DESCRIPTOR_BYTES), "little")


_ROLE_WORD = {"cpu": "CPU", "dma": "DMA", "self": "self", "el1.low": "EL1 low", "el1.high": "EL1 high"}

# SCTLR_EL1.M — the guest's own MMU. Without it a VA is an IPA and there
# is no Stage 1 regime to offer.
_SCTLR_M = 1
# TTBR holds an ASID above the table address, and the table is aligned.
_TTBR_BADDR = ((1 << 48) - 1) & ~0xFFF


def _limit(pool_bytes: int, fmt: translation.Format) -> int:
    """How many tables a walk of this pool may read."""
    return pool_bytes // fmt.geometry.table_bytes


def _word_of(regime: dict, name: str) -> int:
    """One register out of a published EL1 bank, which travels as hex."""
    try:
        return int(str(regime.get(name, "0")), 16)
    except ValueError:
        return 0

# Whether this regime's tables hold still for the run. `CAPTURED` ones
# are copied once and walked from the copy, live or in replay; a `LIVE`
# one is walked at the moment it is asked about, and a replay answers
# only what that moment recorded.
CAPTURED = "captured"
LIVE = "live"


def _regime(
    role: str,
    vm: int | None,
    kind: str,
    root: int | None,
    tables: int,
    *,
    ground: str = CAPTURED,
    vcpu: int | None = None,
) -> dict:
    """One translation's roster entry, keyed by the VM or vCPU that owns its root register.

    `tables` is the walk's limit (0: no pool, no tree), `space` the address space `beside` compares
    within; a live ground has no `root`, which is read when walked.
    """
    who = "el2" if vm is None else f"vm{vm}"
    owner = "EL2" if vm is None else f"VM {vm}"
    if vcpu is not None:
        who, owner = f"{who}.v{vcpu}", f"{owner} · vCPU {vcpu}"
    record = {
        "id": f"{who}.{role}",
        "label": f"{owner} · {_ROLE_WORD[role]}",
        "role": role,
        "vm": vm,
        "vcpu": vcpu,
        "kind": kind,
        "tables": tables,
        "ground": ground,
        "space": f"{who}.va" if vcpu is not None or vm is None else f"{who}.ipa",
    }
    if root is not None:
        record["root"] = f"{root:#x}"
    return record


def _stage2_regimes(reader, resolved: dict[str, elfsym.ResolvedSymbol]) -> list[dict]:
    vttbr = resolved[observe.VTTBR]
    pool = resolved[observe.STAGE2_SETS].type.element.size
    fmt = translation.STAGE2_FORMAT
    regimes = []
    for vm in range(vttbr.type.count):
        # Zero is a guest whose tables were never built, not a root at address zero.
        value = _word(reader, vttbr.address + vm * vttbr.type.element.step)
        if value:
            regimes.append(_regime("cpu", vm, fmt.geometry.name, value & fmt.output_mask, _limit(pool, fmt)))
    return regimes


def _dma_regimes(reader, resolved: dict[str, elfsym.ResolvedSymbol]) -> list[dict]:
    # A profile composing no SMMU has no contexts and no DMA tables:
    # nothing translates for a device because no device is isolated.
    if observe.DMA_CONTEXTS not in resolved:
        return []
    contexts = resolved[observe.DMA_CONTEXTS]
    pool = resolved[observe.DMA_TABLES].type.element.size
    entry = contexts.type.element
    root = _field(entry, "root_pa")
    fmt = translation.STAGE2_FORMAT
    regimes = []
    for vm in range(contexts.type.count):
        value = _word(reader, contexts.address + vm * entry.step + root.offset)
        if value:
            regimes.append(_regime("dma", vm, fmt.geometry.name, value, _limit(pool, fmt)))
    return regimes


def _el2_regime(resolved: dict[str, elfsym.ResolvedSymbol]) -> dict:
    """EL2's own translation: its root table plus the builder's pool."""
    root = resolved[observe.EL2_ROOT]
    pool = resolved[observe.EL2_POOL]
    fmt = translation.STAGE1_FORMAT
    return _regime("self", None, fmt.geometry.name, root.address, _limit(root.size + pool.size, fmt))


def _guest_stage1_regimes(reader) -> list[dict]:
    """List every guest Stage 1 half translating right now, as `live` regimes without a root.

    A half counts only with the guest's MMU on, the half enabled and a geometry a walk can use.
    """
    listed = []
    for slot, bank in enumerate(reader.read(_BANKS).value or []):
        held = bank.get("el1", {}) if isinstance(bank, dict) else {}
        for high in (False, True):
            geometry = _guest_geometry_of(held, high)
            if geometry is None:
                continue
            listed.append(
                _regime(
                    f"el1.{'high' if high else 'low'}",
                    slot // _VCPUS_PER_VM,
                    geometry.name,
                    None,
                    0,
                    ground=LIVE,
                    vcpu=slot % _VCPUS_PER_VM,
                )
            )
    return listed


def _guest_geometry_of(held: dict, high: bool) -> translation.Geometry | None:
    """This half's geometry, or None when the guest is not using it."""
    if not _word_of(held, "sctlr") & _SCTLR_M:
        return None
    tcr = _word_of(held, "tcr")
    if not translation.guest_half_enabled(tcr, high):
        return None
    try:
        return translation.guest_geometry(tcr, high)
    except ValueError:
        # The guest wrote it, so it is an input: there is no regime to describe, which is what an absent entry says.
        return None


def roster(reader, resolved: dict[str, elfsym.ResolvedSymbol]) -> list[dict]:
    """Return the regimes this run has right now; empty until EL2 has built its Stage 2 tables."""
    if not resolved:
        return []
    stage2 = _stage2_regimes(reader, resolved)
    if not stage2:
        return []  # EL2 has not built its tables; nothing else is real yet either
    return [*stage2, *_dma_regimes(reader, resolved), _el2_regime(resolved), *_guest_stage1_regimes(reader)]


def copy_tables(reader, resolved: dict[str, elfsym.ResolvedSymbol]) -> dict | None:
    """Copy every captured table for the wire: its set words by address, and extents saying where zeros are.

    None for a reader with no image behind it.
    """
    if not resolved:
        return None
    words = {}
    extents = []
    for symbol in observe.TABLES:
        entry = resolved.get(symbol)
        if entry is None:
            continue  # a table this composition never builds
        extents.append([f"{entry.address:#x}", entry.size])
        raw = reader.read_bytes(entry.address, entry.size)
        for offset in range(0, entry.size, translation.DESCRIPTOR_BYTES):
            value = int.from_bytes(raw[offset : offset + translation.DESCRIPTOR_BYTES], "little")
            if value:
                words[f"{entry.address + offset:#x}"] = f"{value:#x}"
    return {"extents": extents, "words": words}


class Capture:
    """A run's topology at the two rates its halves change at: the roster every look, the table copy once.

    The one place a topology is assembled, for the bridge, fixtures and scenarios alike.
    """

    def __init__(self, reader, resolved: dict[str, elfsym.ResolvedSymbol]):
        self._reader = reader
        self._resolved = resolved
        self._copied: dict | None = None
        self._listed: list[dict] = []
        # The latest one built, for a caller that wants to walk it rather
        # than publish it. None until EL2 has built its tables.
        self.topology: dict | None = None

    def refresh(self) -> dict | None:
        """Return this run's topology when it reads differently than last look, else None.

        Also None while EL2 has not built its tables or the bank is mid-copy; the next look has it.
        """
        try:
            listed = roster(self._reader, self._resolved)
        except NOT_YET:
            return None
        if not listed:
            return None
        if self._copied is None:
            self._copied = copy_tables(self._reader, self._resolved)
        if listed == self._listed:
            return None
        self._listed = listed
        self.topology = {**self._copied, "regimes": listed}
        return self.topology


@dataclass(frozen=True)
class Tables:
    """A `MemoryReader` over a captured copy.

    The walker's only source live and in replay alike, so a replay
    cannot answer differently from the run it recorded.
    """

    words: dict[int, int]
    extents: tuple[tuple[int, int], ...]

    @classmethod
    def of(cls, captured: dict) -> Tables:
        return cls(
            {int(at, 16): int(word, 16) for at, word in captured.get("words", {}).items()},
            tuple((int(at, 16), size) for at, size in captured.get("extents", [])),
        )

    def read_bytes(self, pa: int, size: int) -> bytes:
        """Return captured bytes; a read outside the extents or not descriptor-aligned raises `ValueError`.

        Never zeros for an uncaptured range, which a walk would read as unmapped.
        """
        stride = translation.DESCRIPTOR_BYTES
        held = any(base <= pa and pa + size <= base + span for base, span in self.extents)
        if size < 0 or pa % stride or size % stride or not held:
            raise ValueError(f"{pa:#x}+{size:#x} is outside the captured tables")
        out = bytearray(size)
        for offset in range(0, size, stride):
            word = self.words.get(pa + offset)
            if word is not None:
                out[offset : offset + stride] = word.to_bytes(stride, "little")
        return bytes(out)


# --- Answering a client -----------------------------------------------------


def address_of(value) -> int:
    """A probe target, from whatever the client typed.

    Always hex, prefix or not: reading a bare string as decimal would
    answer a different question and look ordinary doing it.
    """
    try:
        at = int(str(value).strip().replace("_", ""), 16)
    except ValueError:
        at = -1
    if not 0 <= at < 1 << 64:
        raise Refused(f"{value!r} is not an address")
    return at


class _Walks:
    """One walk per regime per request, shared by the tree, the probes and the isolation difference.

    A captured regime reads the copy; a live one reads this moment's memory through the guest's Stage 2,
    its geometry, memory types, root and walk all taken from one look at the bank.
    """

    def __init__(self, topology: dict, live=None):
        self.copy = Tables.of(topology)
        self._live = live
        self._regimes = topology["regimes"]
        self._trees: dict[str, translation.Tree] = {}
        self._held: Reading | None = None

    def again(self) -> None:
        """Take the next look, so the walk after this is a second moment."""
        self._held = None

    def _look(self) -> Reading:
        """Return this request's look at the published EL1 banks, held until `again()`.

        Raises `Refused` where no machine publishes them, which is so in a replay and before a run is read.
        """
        if self._held is None:
            if self._live is None:
                raise Refused(
                    "a guest's Stage 1 is rooted in a bank read as it is asked, "
                    "and nothing publishes it here"
                )
            self._held = settled(self._live, _BANKS)
        return self._held

    def _held_by(self, regime: dict) -> dict:
        """What the look holds of the vCPU this regime belongs to."""
        slots = self._look().value or []
        slot = regime["vm"] * _VCPUS_PER_VM + regime["vcpu"]
        held = slots[slot] if slot < len(slots) else {}
        return held if isinstance(held, dict) else {}

    def _bank(self, regime: dict) -> dict:
        """The EL1 bank this regime is rooted in, as published now."""
        bank = self._held_by(regime).get("el1", {})
        if _guest_geometry_of(bank, regime["role"].endswith("high")) is None:
            raise Refused(f"{regime['id']} is not translating now")
        return bank

    def root_age(self, regime: dict) -> int | None:
        """How many ticks old the root this walk used was, or None where no publisher stamped it.

        A bank shadows registers and is true as of the vCPU's last sync, not of the copy.
        """
        at, synced = self._look().stamp, _word_of(self._held_by(regime), "synced_at")
        return None if at is None or not synced else at - synced

    def format(self, regime: dict) -> translation.Format:
        if regime["ground"] == CAPTURED:
            return FORMATS[regime["kind"]]
        bank = self._bank(regime)
        geometry = _guest_geometry_of(bank, regime["role"].endswith("high"))
        return translation.guest_format(geometry, _word_of(bank, "mair"))

    def root(self, regime: dict) -> int:
        if regime["ground"] == CAPTURED:
            return int(regime["root"], 16)
        high = regime["role"].endswith("high")
        return _word_of(self._bank(regime), "ttbr1" if high else "ttbr0") & _TTBR_BADDR

    def beneath(self, regime: dict) -> dict:
        """The translation this regime's output is an input to."""
        found = next(
            (other for other in self._regimes if other["vm"] == regime["vm"] and other["role"] == "cpu"),
            None,
        )
        if found is None:
            raise Refused(f"{regime['id']} has no Stage 2 under it")
        return found

    def reader(self, regime: dict):
        """The bytes this regime's tables are in."""
        if regime["ground"] == CAPTURED:
            return self.copy
        return translation.GuestReader(self._live, self.root(self.beneath(regime)))

    def tree(self, regime: dict) -> translation.Tree:
        if regime["id"] not in self._trees:
            self._trees[regime["id"]] = translation.tree(
                self.reader(regime), self.format(regime), self.root(regime), regime["tables"]
            )
        return self._trees[regime["id"]]

    def probe(self, regime: dict, address: int) -> translation.Probe:
        return translation.probe(self.reader(regime), self.format(regime), self.root(regime), address)


def _windows(nodes: tuple[translation.Node, ...], geometry: translation.Geometry) -> list[tuple[int, int]]:
    """Every input range a walk ends in, merged and in order.

    Adjacent runs merge: the question is which addresses are reachable,
    and a boundary between two reachable regions is an artefact of how
    the builder laid them down.
    """
    spans: list[tuple[int, int]] = []
    for node in nodes:
        if node.children:
            spans += _windows(node.children, geometry)
        elif node.descriptor.maps:
            spans.append((node.base, node.base + node.count * geometry.span(node.depth)))
    spans.sort()
    merged: list[tuple[int, int]] = []
    for start, end in spans:
        if merged and start <= merged[-1][1]:
            merged[-1] = (merged[-1][0], max(merged[-1][1], end))
        else:
            merged.append((start, end))
    return merged


def _minus(spans, other) -> list[list[str]]:
    """What the first side reaches and the second does not."""
    out = []
    for start, end in spans:
        at = start
        for cut_start, cut_end in other:
            if cut_end <= at or cut_start >= end:
                continue
            if cut_start > at:
                out.append([f"{at:#x}", f"{cut_start - at:#x}"])
            at = max(at, cut_end)
        if at < end:
            out.append([f"{at:#x}", f"{end - at:#x}"])
    return out


def _siblings(captured: dict, regime: dict) -> list[dict]:
    """This VM's other translations. EL2 has none: its `vm` is null."""
    if regime["vm"] is None:
        return []
    return [
        other
        for other in captured["regimes"]
        if other["vm"] == regime["vm"] and other["id"] != regime["id"]
    ]


def _isolation(walks: _Walks, captured: dict, regime: dict) -> dict | None:
    """Return where a VM's CPU and DMA Stage 2 reach differ (`cpu_only`, `dma_only`); None without both."""
    sides = {
        entry["role"]: entry
        for entry in (regime, *_siblings(captured, regime))
        if entry["role"] in ("cpu", "dma")
    }
    if len(sides) < 2:
        return None
    reach = {
        role: _windows(walks.tree(side).nodes, walks.format(side).geometry)
        for role, side in sides.items()
    }
    return {
        "cpu_only": _minus(reach["cpu"], reach["dma"]),
        "dma_only": _minus(reach["dma"], reach["cpu"]),
    }


def answer(topology: dict, request: dict, live=None) -> dict:
    """Walk one regime for a client: its root, plus tree and isolation if captured, or the root's age if live.

    With an address, adds the probe, the translation beneath a live hit, and the same address in this VM's
    regimes of the same space; a live probe is walked twice and any difference reported as `moving`. What this
    regime or this question has no answer for is null.
    """
    wanted = str(request.get("regime", ""))
    regime = next((entry for entry in topology["regimes"] if entry["id"] == wanted), None)
    if regime is None:
        raise Refused(f"no regime {wanted!r}")
    walks = _Walks(topology, live)
    fmt = walks.format(regime)
    captured = regime["ground"] == CAPTURED
    data = {
        "regime": regime["id"],
        "ground": regime["ground"],
        "root": f"{walks.root(regime):#x}",
        "root_age": None if captured else walks.root_age(regime),
        "tree": _tree_wire(walks.tree(regime), fmt) if captured else None,
        "isolation": _isolation(walks, topology, regime) if captured else None,
        "probe": None,
        "moving": None,
        "through": None,
        "beside": [],
    }
    if request.get("address") in (None, ""):
        return data
    at = address_of(request["address"])
    found = walks.probe(regime, at)
    data["probe"] = _probe_wire(found, fmt)
    if not captured:
        # A live guest may rewrite its tables mid-walk. Walk again from a second look
        # at the bank and report any difference as `moving` rather than retrying.
        walks.again()
        data["moving"] = walks.probe(regime, at) != found
        if found.output is not None:
            # The output is an IPA, which is an input to the translation
            # beneath. Carried here so one answer closes VA to PA rather
            # than asking the reader to hold half of it.
            beneath = walks.beneath(regime)
            data["through"] = {
                "regime": beneath["id"],
                "label": beneath["label"],
                "probe": _probe_wire(walks.probe(beneath, found.output), walks.format(beneath)),
            }
    # The same address in this VM's other translations — only those where
    # it is the same question. Across address spaces the number would
    # decode into a plausible answer to something nobody asked.
    data["beside"] = [
        {
            "regime": other["id"],
            "label": other["label"],
            "probe": _probe_wire(walks.probe(other, at), walks.format(other)),
        }
        for other in _siblings(topology, regime)
        if other["space"] == regime["space"]
    ]
    return data


def _wx_slots(nodes: tuple[translation.Node, ...]) -> int:
    """Slots this map makes both writable and executable.

    A count, not a verdict: whether it is a defect is the regime's
    answer, carried beside it as `wxn`.
    """
    total = 0
    for node in nodes:
        if node.descriptor.writable and node.descriptor.executable:
            total += node.count
        total += _wx_slots(node.children)
    return total


def _rights(descriptor: translation.Descriptor) -> dict:
    """What may be done where a walk ends.

    One spelling for the tree row and the probe answer, so the two can
    be compared without either naming a field differently. `el0` is null
    where EL0 does not share the regime.
    """
    el0 = descriptor.el0
    return {
        "w": descriptor.writable,
        "x": descriptor.executable,
        "memory": descriptor.memory,
        "el0": el0 and {"r": el0.readable, "w": el0.writable, "x": el0.executable},
    }


def _tree_wire(found: translation.Tree, fmt: translation.Format) -> dict:
    return {
        "read": found.read,
        "truncated": found.truncated,
        "unreadable": [f"{pa:#x}" for pa in found.unreadable],
        "wx": _wx_slots(found.nodes),
        "wxn": fmt.wxn,
        "nodes": [_node_wire(node, fmt) for node in found.nodes],
    }


def _node_wire(node: translation.Node, fmt: translation.Format) -> dict:
    """One row of the map: a run of slots, with the span it covers.

    The span rather than the level's shift, because a client deriving it
    would hold a second copy of the geometry.
    """
    descriptor = node.descriptor
    wire = {
        "level": fmt.geometry.levels[node.depth],
        "index": node.index,
        "count": node.count,
        "base": f"{node.base:#x}",
        "size": f"{node.count * fmt.geometry.span(node.depth):#x}",
        "kind": descriptor.kind,
        "output": f"{descriptor.output:#x}",
        "children": [_node_wire(child, fmt) for child in node.children],
    }
    if descriptor.maps:
        # Only where a walk ends. A table descriptor given permissions
        # would be showing bits the hardware does not consult.
        wire |= _rights(descriptor) | {"af": descriptor.accessed}
    return wire


def _probe_wire(found: translation.Probe, fmt: translation.Format) -> dict:
    wire = {
        "address": f"{found.address:#x}",
        "level": found.level,
        "fault": found.fault,
        "output": None if found.output is None else f"{found.output:#x}",
        "steps": [
            {
                "level": fmt.geometry.levels[step.depth],
                "index": step.index,
                "table": f"{step.table:#x}",
                "kind": step.descriptor.kind,
            }
            for step in found.steps
        ],
    }
    if found.output is not None:
        # Half of what an address means is the permission the walk ended
        # on, so the answer carries it rather than sending the reader
        # back into the tree.
        wire |= _rights(found.steps[-1].descriptor)
    return wire
