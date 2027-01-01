"""What an observer asks an image.

Only what a DWARF walk must be aimed at: named globals with their layouts, page-table storage,
the enums the UI speaks and what a stop's function takes. Symbol-table questions stay with their consumers.
"""

from __future__ import annotations

import hashlib
import multiprocessing
from collections.abc import Callable, Sequence
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path
from typing import NamedTuple

from . import elfsym

# A topic, the global that feeds it, and the members of it that travel.
Question = tuple[str, str, tuple[str, ...]]

# Page table storage. Extents come from the layout, so a resized pool
# is copied whole without this list changing.
STAGE2_SETS = "nova::(anonymous)::g_stage2_sets"
DMA_TABLES = "nova::smmu::(anonymous)::g_dma_tables"
EL2_ROOT = "nova_el2_l1_root"
EL2_POOL = "(anonymous)::g_pool"
TABLES = (STAGE2_SETS, DMA_TABLES, EL2_ROOT, EL2_POOL)

# Where each walk starts, as the machine holds it: the register the CPU
# is given and the root the SMMU built from. The run's configuration
# would describe a machine that was intended rather than one that booted.
VTTBR = "nova::(anonymous)::g_vttbr"
DMA_CONTEXTS = "nova::smmu::(anonymous)::g_contexts"
ROOTS = (VTTBR, DMA_CONTEXTS)

WALK = TABLES + ROOTS

# The struct whose every instance the view names by address: owners hold their soft timers, so the
# image is the one table of who has which.
TIMER = "nova::soft_timer::Timer"

# Enums whose member names the UI speaks. A table of the same names
# kept elsewhere drifts the first time a class is added.
EC_ENUM = "nova::esr::ExceptionClass"
PHASE_ENUM = "nova::lifecycle::Phase"
ENUMS = (EC_ENUM, PHASE_ENUM)


@dataclass(frozen=True)
class View:
    """Every answer this image gives, as plain data holding nothing open.

    `walk` is keyed by symbol rather than topic; each mapping holds only what this image carries.
    """

    resolved: dict[str, elfsym.ResolvedSymbol]
    symbols: elfsym.SymbolTable
    runtime_cpu: str
    walk: dict[str, elfsym.ResolvedSymbol] = field(default_factory=dict)
    # Where each observed global lives, for matching against what the
    # firmware says it publishes. Keyed by symbol because that is what a
    # slot names; `resolved` is keyed by topic and several topics share one.
    addresses: dict[str, int] = field(default_factory=dict)
    # Enumerator names by the enum's qualified name, then by value.
    enums: dict[str, dict[int, str]] = field(default_factory=dict)
    # Every soft timer in the image, by address, as the variable that holds it.
    timers: dict[int, str] = field(default_factory=dict)
    # What each stop's function takes, by symbol: a name and a size per parameter, one register each from x0 on.
    parameters: dict[str, tuple[tuple[str, int], ...]] = field(default_factory=dict)
    # Every name `resolved`, `walk`, `enums` and `parameters` were asked for.
    asked: tuple[str, ...] = ()

    @property
    def absent(self) -> tuple[str, ...]:
        """What was asked and this image does not answer."""
        answered = self.resolved | self.walk | self.enums | self.parameters
        return tuple(name for name in self.asked if name not in answered)


def _carried(names, answer: Callable[..., object]) -> dict:
    """Of these names, the ones this image answers for.

    KeyError alone means "not in this composition"; whether what it does
    carry is well formed is _prove's question, and its own type.
    """
    found = {}
    for name in names:
        try:
            found[name] = answer(name)
        except KeyError:
            continue
    return found


def resolve(elf: Path, asked: Sequence[Question], functions: Sequence[str]) -> View:
    """Answer every question against one image, as plain data.

    A name the image does not carry is left out and listed in `View.absent`; one it carries is
    proven whole. In a process of its own: the walk leaves half a million objects that refer to each
    other, and collecting them would stall whatever else the caller serves.
    """
    # Never fork: the caller has threads, and the child would inherit any lock one of them holds.
    with ProcessPoolExecutor(1, multiprocessing.get_context("forkserver")) as pool:
        return pool.submit(_resolve, elf, asked, functions).result()


def _resolve(elf: Path, asked: Sequence[Question], functions: Sequence[str]) -> View:
    with elfsym.opened(elf) as image:
        cpu = _pairing_of(image)
        index = elfsym.ElfIndex(image)
        held = _carried({symbol for _, symbol, _ in asked}, index.resolve)
        for _, symbol, fields in asked:
            if symbol in held:
                _prove(symbol, fields, held[symbol])
        return View(
            {topic: held[symbol] for topic, symbol, _ in asked if symbol in held},
            index.symbols,
            cpu.runtime,
            _carried(WALK, index.resolve),
            {symbol: entry.address for symbol, entry in held.items()},
            _carried(ENUMS, index.enum_labels),
            timers=index.instances(TIMER),
            parameters=_carried(functions, index.parameters),
            asked=(*(topic for topic, _, _ in asked), *WALK, *ENUMS, *functions),
        )


class CpuPairing(NamedTuple):
    """The CPU profiles an image was built for and is run on, by name."""

    build: str
    runtime: str


def _pairing_of(image) -> CpuPairing:
    return CpuPairing(*elfsym.section(image, ".nova_cpu").data().decode().split())


def cpu_pairing(elf: Path) -> CpuPairing:
    with elfsym.opened(elf) as image:
        return _pairing_of(image)


def _prove(symbol: str, fields: tuple[str, ...], entry: elfsym.ResolvedSymbol) -> None:
    """Hold one answer to the question that asked for it.

    A renamed member still resolves — the global is there — so the
    members are checked too. Raises ValueError, never KeyError: KeyError
    is what an image not carrying a name raises, and that one is skipped.
    """
    members = entry.type
    while members.kind == "array":
        members = members.element
    have = {member.name for member in members.fields} if members.kind == "struct" else set()
    if missing := sorted(set(fields) - have):
        raise ValueError(f"{symbol}: no member named {missing}")
    elfsym.decode(entry.type, bytes(entry.size), fields=fields)


def image_id(elf: Path) -> str:
    """A name for an image, by content: a rebuild writes the same path and a copied tree carries the same times."""
    return hashlib.sha256(Path(elf).read_bytes()).hexdigest()
