"""What an observer asks an image.

Only what a DWARF walk must be aimed at: named globals with their layouts, page-table storage
and the enums the UI speaks. Symbol-table questions stay with their consumers.
"""

from __future__ import annotations

import hashlib
import multiprocessing
from collections.abc import Callable
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path
from typing import NamedTuple

from . import elfsym


@dataclass(frozen=True)
class Want:
    """One firmware global to resolve, and the topic it feeds.

    `fields` narrows a struct to the members that travel, each
    proven to exist — a renamed member otherwise resolves fine
    and reaches the bridge as a selector matching nothing.
    """

    topic: str
    symbol: str
    fields: tuple[str, ...] = ()


OBSERVED: tuple[Want, ...] = (
    Want("sched.cpu", "nova::vcpu::g_sched"),
    Want("sched.slots", "nova::vcpu::g_published_state"),
    Want("sched.run", "nova::vcpu::g_vcpus", ("state", "blocked_at")),
    # Each slot's core, empty for a slot its VM does not configure.
    Want("sched.affinity", "nova::vcpu::g_core"),
    Want("sched.slice", "nova::vcpu::g_slice_ticks"),
    # Each core's earliest armed timer; the timers themselves are named below.
    Want("timer.queue", "nova::soft_timer::(anonymous)::g_queue"),
    Want("timer.programmed", "nova::soft_timer::(anonymous)::g_programmed"),
    Want("timer.cntvoff", "nova::vcpu::g_cntvoff"),
    # One array, three readings: the trap frame is forty words, the
    # syndrome three of them, the EL1 bank another cut. Separate entries
    # let each travel at its own rate.
    Want("ctx.trap", "nova::vcpu::g_vcpus", ("ctx",)),
    Want("ctx.syndrome", "nova::vcpu::g_vcpus", ("ctx",)),
    Want("ctx.el1", "nova::vcpu::g_vcpus", ("el1",)),
    # Both of those shadow registers that live in hardware, so they are
    # the VCPU's state as of this stamp and no earlier.
    Want("ctx.synced", "nova::vcpu::g_vcpus", ("synced_at",)),
    # What the image was built to run.
    Want(
        "vm.table",
        "nova::generated::kGuests",
        ("vmid", "ipa_base", "load_pa", "ipa_size", "vcpus", "cpu", "uart", "auto_start"),
    ),
    Want("smp.lifecycle", "nova::vm_power::(anonymous)::g_lifecycle"),
    Want("smp.claim", "nova::vm_power::(anonymous)::g_claim"),
    Want("smp.online", "nova::smp::g_online"),
    Want("smp.mail", "nova::smp::g_mail", ("req",)),
    Want("smp.budget", "nova::vm_power::(anonymous)::g_budget"),
    # The only route to injection state: the gdb stub carries no ICH_*.
    Want("vgic.lr", "nova::vgic::(anonymous)::g_cpu", ("lr", "lr_source")),
    Want("vgic.synced", "nova::vgic::(anonymous)::g_cpu", ("synced_at",)),
    # The hop before that one: posted, not yet refilled. refill() moves
    # the source rather than copying it, so this list and the in-flight
    # one are disjoint — which is what makes one snapshot enough.
    Want("vgic.posted", "nova::vgic::(anonymous)::g_dist", ("spi_source",)),
    Want(
        "vgic.dist",
        "nova::vgic::(anonymous)::g_dist",
        ("ctlr", "spi_group", "spi_enabled", "spi_pending"),
    ),
    # What is still waiting for a list register, and everything of the guest's that decides when it gets one.
    Want(
        "vgic.held_spi",
        "nova::vgic::(anonymous)::g_dist",
        ("spi_enabled", "spi_pending", "spi_prio", "spi_route"),
    ),
    Want("vgic.held_private", "nova::vgic::(anonymous)::g_cpu", ("redist",)),
    Want("vgic.mask", "nova::vgic::(anonymous)::g_cpu", ("vmcr",)),
    Want("vgic.resident", "nova::vgic::(anonymous)::g_resident"),
    Want("vgic.capacity", "nova::vgic::(anonymous)::g_lr_count"),
    Want("dev.focus", "nova::console_mux::(anonymous)::g_focus"),
    Want("dev.uart", "nova::vuart::(anonymous)::g_uart", ("head", "count", "imsc")),
    Want("dev.dma", "nova::dma_device::(anonymous)::g_device"),
    # The table the SMMU walks, not the policy that built it: a
    # quarantined stream shows as the hardware has it.
    Want("smmu.stream", "nova::smmu::(anonymous)::g_stream_table"),
    Want("dev.heartbeat", "nova::(anonymous)::g_due"),
)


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

    @property
    def absent(self) -> tuple[str, ...]:
        """What the manifest asked for and this image does not carry.

        Derived, not recorded: missing is exactly what did not resolve,
        and a second list of it is one that can disagree.
        """
        return (
            *(want.topic for want in OBSERVED if want.topic not in self.resolved),
            *(symbol for symbol in WALK if symbol not in self.walk),
            *(name for name in ENUMS if name not in self.enums),
        )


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


def resolve(elf: Path) -> View:
    """Answer every question above against one image, as plain data.

    A name the image does not carry is left out and listed by `View.absent`; one it carries is
    proven whole. In a process of its own: the walk leaves half a million objects that refer to each
    other, and collecting them would stall whatever else the caller serves.
    """
    with ProcessPoolExecutor(1, multiprocessing.get_context("forkserver")) as pool:
        return pool.submit(_resolve, elf, OBSERVED).result()


def _resolve(elf: Path, observed: tuple[Want, ...]) -> View:
    with elfsym.opened(elf) as image:
        cpu = _pairing_of(image)
        index = elfsym.ElfIndex(image)
        answered = _carried(observed, lambda want: index.resolve(want.symbol))
        for want, entry in answered.items():
            _prove(want, entry)
        return View(
            {want.topic: entry for want, entry in answered.items()},
            index.symbols,
            cpu.runtime,
            _carried(WALK, index.resolve),
            {want.symbol: entry.address for want, entry in answered.items()},
            _carried(ENUMS, index.enum_labels),
            timers=index.instances(TIMER),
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


def _prove(want: Want, entry: elfsym.ResolvedSymbol) -> None:
    """Hold one answer to the question that asked for it.

    A renamed member still resolves — the global is there — so the
    members are checked too. Raises ValueError, never KeyError: KeyError
    is what an image not carrying a name raises, and that one is skipped.
    """
    members = entry.type
    while members.kind == "array":
        members = members.element
    have = {field.name for field in members.fields} if members.kind == "struct" else set()
    missing = sorted(set(want.fields) - have)
    if missing:
        raise ValueError(f"{want.symbol}: no member named {missing}")
    elfsym.decode(entry.type, bytes(entry.size), fields=want.fields)


def image_id(elf: Path) -> str:
    """A name for an image, by content: a rebuild writes the same path and a copied tree carries the same times."""
    return hashlib.sha256(Path(elf).read_bytes()).hexdigest()
