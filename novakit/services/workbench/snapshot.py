"""The S layer: polled snapshots of firmware state, behind the `SnapshotProvider` seam.

A live run reads the firmware's published telemetry region over raw reads of the mmapped RAM file;
the poller and everything downstream see only the provider.
"""

from __future__ import annotations

import mmap
import time
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Protocol

from ...image import abi, elfsym, observe
from .observations import OBSERVATIONS, PUBLISH_HZ, Obs, available_observations

_U32 = elfsym.TypeInfo("uint", 4)
_U64 = elfsym.TypeInfo("uint", 8)

# Guest memory carries no DWARF, so the IVC page is the one layout the
# decoder is told rather than shown. It is told by the ABI header the
# hypervisor's ring and the guest helper both compile against, so the
# three cannot disagree.
_IVC = abi.read_defines(
    abi.IVC_RING,
    [
        "NOVA_IVC_RING0_OFF",
        "NOVA_IVC_RING1_OFF",
        "NOVA_IVC_RING_WIDX_OFF",
        "NOVA_IVC_RING_RIDX_OFF",
        "NOVA_IVC_RING_SLOTS_OFF",
        "NOVA_IVC_RING_SLOTS",
    ],
)
_SLOT_COUNT = _IVC["NOVA_IVC_RING_SLOTS"]
# The rings are laid end to end, so their spacing is the ring's stride.
_RING_STRIDE = _IVC["NOVA_IVC_RING1_OFF"] - _IVC["NOVA_IVC_RING0_OFF"]
_SLOTS = elfsym.TypeInfo("array", _SLOT_COUNT * _U64.size, element=_U64, count=_SLOT_COUNT)
_IVC_RING = elfsym.TypeInfo(
    "struct",
    _RING_STRIDE,
    name="ivc_ring",
    fields=(
        elfsym.Field("widx", _IVC["NOVA_IVC_RING_WIDX_OFF"], _U32),
        elfsym.Field("ridx", _IVC["NOVA_IVC_RING_RIDX_OFF"], _U32),
        elfsym.Field("slots", _IVC["NOVA_IVC_RING_SLOTS_OFF"], _SLOTS),
    ),
)
# The published region's geometry, from the header the publisher and
# this reader share. Nothing here is spelled a second time.
_TLM = abi.read_defines(
    abi.TELEMETRY,
    [
        "NOVA_TLM_MAGIC",
        "NOVA_TLM_VERSION",
        "NOVA_TLM_MAGIC_OFF",
        "NOVA_TLM_VERSION_OFF",
        "NOVA_TLM_SLOTS_OFF",
        "NOVA_TLM_DESCSIZE_OFF",
        "NOVA_TLM_PERIOD_OFF",
        "NOVA_TLM_BUDGET_OFF",
        "NOVA_TLM_BYTES_OFF",
        "NOVA_TLM_HEADER_SIZE",
        "NOVA_TLM_DESC_SIZE",
        "NOVA_TLM_DESC_SOURCE_OFF",
        "NOVA_TLM_DESC_SEQ_OFF",
        "NOVA_TLM_DESC_STAMP_OFF",
        "NOVA_TLM_DESC_AT_OFF",
        "NOVA_TLM_DESC_BYTES_OFF",
    ],
)
# The publisher's own storage, named here with the observed globals: a
# rename fails the snapshot tests, which resolve it in the built image,
# instead of quietly leaving the S layer without a region to read.
TELEMETRY_REGION = "nova::telemetry::(anonymous)::g_region"

PAGE_LAYOUTS: dict[str, elfsym.TypeInfo] = {
    "ivc_ring_page": elfsym.TypeInfo(
        "struct",
        abi.read_define(abi.GUEST_LAYOUT, "NOVA_IVC_SHM_SIZE"),
        name="ivc_page",
        fields=(
            elfsym.Field("ring0", _IVC["NOVA_IVC_RING0_OFF"], _IVC_RING),
            elfsym.Field("ring1", _IVC["NOVA_IVC_RING1_OFF"], _IVC_RING),
        ),
    ),
}


def _u32(buffer: bytes, offset: int) -> int:
    return int.from_bytes(buffer[offset : offset + 4], "little")


def _u64(buffer: bytes, offset: int) -> int:
    return int.from_bytes(buffer[offset : offset + 8], "little")


def _hexify(value):
    if isinstance(value, int) and not isinstance(value, bool):
        return f"{value:#x}"
    if isinstance(value, list):
        return [_hexify(item) for item in value]
    if isinstance(value, dict):
        return {key: _hexify(item) for key, item in value.items()}
    return value


@dataclass(frozen=True)
class Reading:
    """One look at one topic: its value, and the publisher's sequence and stamp for that look.

    `seq` and `stamp` are None where no publisher was asked (an address read, a script, a replay).
    """

    value: object
    seq: int | None = None
    stamp: int | None = None


class SnapshotProvider(Protocol):
    # How long a publisher's window can be open, in microseconds. Zero
    # where there is no publisher, which is also where a read cannot
    # land inside one.
    period_us: int
    # What this image carries. The manifest says what the firmware could
    # publish; a profile composing no SMMU publishes no stream table,
    # and the provider is where the two meet.
    observations: Sequence[Obs]

    def read(
        self, obs: Obs, *, live: bool = True, since: int | None = None
    ) -> Reading: ...

    def close(self) -> None: ...


def settled(
    provider: SnapshotProvider,
    obs: Obs,
    *,
    monotonic: Callable[[], float] = time.monotonic,
    sleep: Callable[[float], None] = time.sleep,
) -> Reading:
    """Read one whole copy of a topic, retrying torn reads for up to one publisher period.

    Yields between tries and re-raises `TornRead` once the period is spent.
    """
    deadline = monotonic() + provider.period_us / 1_000_000
    while True:
        try:
            return provider.read(obs)
        except elfsym.TornRead:
            if monotonic() >= deadline:
                raise
            sleep(0)


class MemoryReader(Protocol):
    """Bytes at a physical address, wherever they come from.

    Separate from `SnapshotProvider`, so a replay serves walks from a copy without claiming symbol reads.
    """

    def read_bytes(self, pa: int, size: int) -> bytes: ...


class ElfRamProvider:
    """Decode firmware globals straight out of the shared RAM file, reading a PA at `pa - ram_base`.

    Raises `ValueError` for a backend too small for what it observes; holds no ELF open past construction.
    """

    # Addresses are read as they are, so there is no window to land in
    # and nothing to wait out.
    period_us = 0

    def __init__(
        self, elf_path: Path, ram_path: Path, ram_base: int, view: observe.View | None = None
    ):
        self._base = ram_base
        image = observe.resolve(elf_path) if view is None else view
        self._resolved = image.resolved
        self._symbols = image.symbols
        self.regimes = image.walk
        self.observations = available_observations(image)
        with ram_path.open("rb") as backing:
            self._ram = mmap.mmap(backing.fileno(), 0, prot=mmap.PROT_READ)
        highest = max(
            entry.address + entry.size
            for entry in (*self._resolved.values(), *self.regimes.values())
        )
        # PA-declared pages sit far above the image (IVC at +512 MiB);
        # a short backend must fail here, not decode as silent zeros.
        for obs in OBSERVATIONS:
            if obs.pa is not None:
                highest = max(highest, obs.pa + PAGE_LAYOUTS[obs.layout].size)
        if len(self._ram) < highest - self._base:
            self.close()
            raise ValueError("RAM backend is smaller than the observed image")

    def read(self, obs: Obs, *, live: bool = True, since: int | None = None) -> Reading:
        # This provider reads the address either way: there is no
        # publisher to ask whether the value moved or when it last did,
        # so a cursor has nothing to compare against and the reading
        # carries no sequence and no clock.
        del live, since
        if obs.pa is not None:
            info = PAGE_LAYOUTS[obs.layout]
            offset = obs.pa - self._base
            value = elfsym.decode(info, self._ram[offset : offset + info.size])
        else:
            resolved = self._resolved[obs.topic]
            info = resolved.type
            offset = resolved.address - self._base
            value = elfsym.decode(
                info, self._ram[offset : offset + resolved.size], fields=obs.fields
            )
        # Encodings become meanings before the wire, so no reader has to
        # know the width of a "none" or the layout of a packed word.
        if obs.shape is not None:
            value = obs.shape(value, info)
        return Reading(_hexify(value) if obs.hex else value)

    def read_bytes(self, pa: int, size: int) -> bytes:
        """Return raw memory; a read past the backend raises `ValueError` rather than coming back short."""
        offset = pa - self._base
        if offset < 0 or size < 0 or offset + size > len(self._ram):
            raise ValueError(f"{pa:#x}+{size:#x} is outside the mapped RAM")
        return self._ram[offset : offset + size]

    @property
    def symbols(self) -> elfsym.SymbolTable:
        """What this image carries, for questions about capability.

        The symtab is already parsed behind this provider, so asking it
        costs a dictionary lookup — where opening the ELF again to ask
        the same thing costs a third of a second.
        """
        return self._symbols

    def close(self) -> None:
        self._ram.close()


def changed_mask(before, after):
    """Return what moved between two readings of one topic, as a sparse mask shaped like the value.

    Leaves only; a key on one side or a changed shape counts as moved. List indices become string keys,
    so arrays and objects walk alike.
    """
    if isinstance(before, dict) and isinstance(after, dict):
        out = {}
        for key in dict.fromkeys([*before, *after]):
            inner = changed_mask(before.get(key), after.get(key))
            if inner:
                out[str(key)] = inner
        return out
    if isinstance(before, list) and isinstance(after, list):
        out = {}
        for index in range(max(len(before), len(after))):
            here = before[index] if index < len(before) else None
            there = after[index] if index < len(after) else None
            inner = changed_mask(here, there)
            if inner:
                out[str(index)] = inner
        return out
    return before != after


def moved_count(mask) -> int:
    """Leaves in a mask: how many values actually moved.

    Here rather than in the caller because the mask's shape is this
    module's, and a badge counting it by hand would be the second
    implementation the mask exists to prevent.
    """
    if mask is True:
        return 1
    if not isinstance(mask, dict):
        return 0
    return sum(moved_count(inner) for inner in mask.values())


def image_symbols(provider) -> elfsym.SymbolTable | None:
    """The symbol table behind a provider, if it has one.

    A scripted provider has no image, and a capability question it
    cannot answer is unknown rather than no.
    """
    return getattr(provider, "symbols", None)


class TelemetryProvider:
    """Decode firmware globals out of the published telemetry region, composed over a `MemoryReader`.

    Published reads are whole copies checked by sequence and stamped on the trace clock; guest pages,
    walks and `live=False` reads go to the reader underneath.
    """

    def __init__(self, inner, view: observe.View):
        self._inner = inner
        self._resolved = view.resolved
        self._symbols = view.symbols
        self.regimes = view.walk
        self.observations = inner.observations

        base = view.symbols.extent_of(TELEMETRY_REGION)[0]
        header = inner.read_bytes(base, _TLM["NOVA_TLM_HEADER_SIZE"])
        if _u64(header, _TLM["NOVA_TLM_MAGIC_OFF"]) != _TLM["NOVA_TLM_MAGIC"]:
            raise NotPublishedYet("the firmware has not opened its region yet")
        version = _u32(header, _TLM["NOVA_TLM_VERSION_OFF"])
        if version != _TLM["NOVA_TLM_VERSION"]:
            raise ValueError(f"telemetry region version {version}, this reader speaks {_TLM['NOVA_TLM_VERSION']}")
        stride = _u32(header, _TLM["NOVA_TLM_DESCSIZE_OFF"])
        if stride != _TLM["NOVA_TLM_DESC_SIZE"]:
            raise ValueError(f"telemetry descriptor stride {stride}, this reader expects {_TLM['NOVA_TLM_DESC_SIZE']}")
        self.period_us = _u32(header, _TLM["NOVA_TLM_PERIOD_OFF"])
        # The manifest's rates were checked against the period read from
        # the source; this is the period the machine actually runs. An
        # image built before that constant changed would otherwise be
        # sampled by a manifest describing a different machine.
        declared = round(1_000_000 / PUBLISH_HZ)
        if self.period_us != declared:
            raise ValueError(
                f"telemetry period {self.period_us} us, the manifest was checked against {declared} us"
            )
        self.budget = _u32(header, _TLM["NOVA_TLM_BUDGET_OFF"])
        if not self.budget:
            raise ValueError("telemetry budget is zero; the publisher would never advance")
        self.bytes_published = _u32(header, _TLM["NOVA_TLM_BYTES_OFF"])
        # How old a published value can be: one round of budget-limited turns revisits
        # every slot. Derived, because both terms move with the firmware.
        turns_per_round = -(-self.bytes_published // self.budget)
        self.staleness_us = self.period_us * turns_per_round
        # Stated where it is derived, beside the publisher's own line,
        # so every path that opens a reader reports the same bound.
        print(f"[workbench] S: at most {self.staleness_us / 1000:g} ms stale")

        slots = _u32(header, _TLM["NOVA_TLM_SLOTS_OFF"])
        table = inner.read_bytes(base + _TLM["NOVA_TLM_HEADER_SIZE"], slots * stride)
        by_source: dict[int, int] = {}
        for index in range(slots):
            entry = table[index * stride : (index + 1) * stride]
            by_source[_u64(entry, _TLM["NOVA_TLM_DESC_SOURCE_OFF"])] = index
        self._descriptor = [base + _TLM["NOVA_TLM_HEADER_SIZE"] + index * stride for index in range(slots)]
        self._base = base

        # Want must be a subset of publish, checked here rather than
        # kept in agreement by hand. A symbol the firmware stopped
        # offering fails at attach, where it names itself, instead of
        # leaving one panel blank for a reason nothing states.
        self._slot: dict[str, int] = {}
        missing = []
        for obs in self.observations:
            if obs.pa is not None:
                continue
            index = by_source.get(view.addresses[obs.symbol])
            if index is None:
                missing.append(obs.symbol)
            else:
                self._slot[obs.topic] = index
        if missing:
            raise ValueError("the firmware publishes no slot for: " + ", ".join(sorted(set(missing))))

    def read(self, obs: Obs, *, live: bool = True, since: int | None = None) -> Reading:
        # Guest memory, which the firmware does not publish and could
        # not vouch for if it did.
        if obs.pa is not None:
            return self._inner.read(obs)

        # Read the address itself, safe only when nothing writes (a stopped machine or
        # a build-once structure): there is no sequence here to tell torn from whole.
        if not live:
            return self._inner.read(obs)

        index = self._slot[obs.topic]
        at = self._descriptor[index]
        descriptor = self._inner.read_bytes(at, _TLM["NOVA_TLM_DESC_SIZE"])
        before = _u64(descriptor, _TLM["NOVA_TLM_DESC_SEQ_OFF"])
        if before == 0:
            raise NotPublishedYet(f"{obs.topic}: the publisher has not copied it yet")
        if before % 2:
            raise elfsym.TornRead(f"{obs.topic}: the publisher is inside the window")
        # Compared with this caller's cursor, not the last reader's, so one reader's
        # copy never answers another. No cursor compares equal to nothing.
        if since == before:
            raise Unchanged(obs.topic)

        offset = _u32(descriptor, _TLM["NOVA_TLM_DESC_AT_OFF"])
        size = _u32(descriptor, _TLM["NOVA_TLM_DESC_BYTES_OFF"])
        payload = self._inner.read_bytes(self._base + offset, size)
        # Re-read the sequence: a writer that crossed the copy leaves
        # bytes from two readings, which decode into a value the machine
        # never held.
        after = _u64(self._inner.read_bytes(at, _TLM["NOVA_TLM_DESC_SIZE"]), _TLM["NOVA_TLM_DESC_SEQ_OFF"])
        if after != before:
            raise elfsym.TornRead(f"{obs.topic}: the publisher crossed the read")

        resolved = self._resolved[obs.topic]
        value = elfsym.decode(resolved.type, payload, fields=obs.fields)
        if obs.shape is not None:
            value = obs.shape(value, resolved.type)
        return Reading(
            _hexify(value) if obs.hex else value,
            seq=before,
            stamp=_u64(descriptor, _TLM["NOVA_TLM_DESC_STAMP_OFF"]),
        )

    def read_bytes(self, pa: int, size: int) -> bytes:
        return self._inner.read_bytes(pa, size)

    @property
    def symbols(self) -> elfsym.SymbolTable:
        return self._symbols

    def close(self) -> None:
        self._inner.close()


class NotPublishedYet(Exception):
    """The firmware has not opened its region, or not copied this topic into it: wait and retry, where a fault ends
    the run's S layer."""


# The reading is not there at this instant: look again.
NOT_YET = (NotPublishedYet, elfsym.TornRead)


def open_provider(
    elf_path: Path, ram_path: Path, ram_base: int, view: observe.View
) -> SnapshotProvider:
    """Return the S reader for a live run: telemetry over raw RAM reads."""
    return TelemetryProvider(ElfRamProvider(elf_path, ram_path, ram_base, view), view)


class Unchanged(Exception):
    """The publisher says this value has not moved past the caller's own cursor; nothing was decoded.

    Raised only against a `since` the caller supplied.
    """


class SnapshotPoller:
    """Rate-limit each observation and report only changed values; a torn read skips that tick.

    Its cursors (sequence, stamp, last value, due time) are its own, so other readers of the region
    neither starve it nor move its clock.
    """

    def __init__(
        self,
        provider: SnapshotProvider,
        observations: Sequence[Obs] | None = None,
        monotonic: Callable[[], float] = time.monotonic,
    ):
        self._provider = provider
        # The run's own set by default: polling a topic this image does
        # not carry would ask the provider for a name it has already
        # answered "absent" for, every tick.
        self._observations = tuple(provider.observations if observations is None else observations)
        self._monotonic = monotonic
        self._due = dict.fromkeys((obs.topic for obs in self._observations), 0.0)
        self._last: dict[str, object] = {}
        self._seq: dict[str, int] = {}
        self._stamp: dict[str, int] = {}

    def tick(self) -> list[tuple[Obs, object]]:
        now = self._monotonic()
        changes = []
        for obs in self._observations:
            if now < self._due[obs.topic]:
                continue
            self._due[obs.topic] = now + 1.0 / obs.rate_hz
            try:
                reading = self._provider.read(obs, since=self._seq.get(obs.topic))
            except (*NOT_YET, Unchanged):
                continue
            if reading.seq is not None:
                self._seq[obs.topic] = reading.seq
            if reading.stamp is not None:
                self._stamp[obs.topic] = reading.stamp
            if self._last.get(obs.topic) != reading.value:
                self._last[obs.topic] = reading.value
                changes.append((obs, reading.value))
        return changes

    def stamp(self, topic: str) -> int | None:
        """Return the firmware stamp of this poller's last copy of `topic`, or None without a publisher."""

        return self._stamp.get(topic)

    def newest_stamp(self) -> int | None:
        """The latest publish this poller has seen, over every topic: a floor
        of the machine's clock at any later moment, for a stop with no ring
        to ask instead."""
        return max(self._stamp.values(), default=None)

    def sweep(self) -> list[tuple[Obs, object]]:
        """Read every observation at once (`live=False`, no rate or change gate), for a stopped machine.

        Updates the last-value cache, so resuming replays nothing, but leaves the sequence and stamp cursors.
        """
        values = []
        for obs in self._observations:
            try:
                reading = self._provider.read(obs, live=False)
            except elfsym.TornRead:
                continue
            self._last[obs.topic] = reading.value
            values.append((obs, reading.value))
        return values
