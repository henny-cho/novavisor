"""What the S layer observes: for each topic the global it reads, how often, and how it is drawn.

A guest-memory page has no DWARF, so its address and layout are declared here.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from ..image import abi, observe
from . import derive, hardware
from .events import STOPS

# Board facts the page observations are placed by, read from the header that defines them.
_BOARD = hardware.platform()


@dataclass(frozen=True)
class Obs:
    """One observation, whole: what it reads and how it travels."""

    topic: str
    symbol: str = ""
    # The members of a struct that travel, each proven to exist.
    fields: tuple[str, ...] = ()
    rate_hz: float = 10.0
    # Register-like values travel as hex strings: JSON numbers lose
    # exactness past 2^53 and these are bit patterns anyway.
    hex: bool = False
    # A fixed physical address with a hand-declared layout replaces the
    # symbol for state that lives in guest memory (the IVC page).
    pa: int | None = None
    layout: str = ""
    # Turns a firmware encoding into what it means, before the wire.
    shape: derive.Shape | None = None
    # For a topic that shadows registers living in hardware: the topic
    # carrying when that shadow last became true. The publish stamp
    # dates the copy, which is a different question.
    as_of: str = ""
    # Which fields hold a CNTPCT instant and which a tick count: the DWARF
    # reader folds the typedef away, so it is declared here beside `hex`.
    # `""` names the reading itself, a name a field at any depth of it.
    stamps: tuple[str, ...] = ()
    durations: tuple[str, ...] = ()


# How often the firmware takes a reading. Sampling faster asks the same
# slot twice for one answer, so this is the ceiling every entry below is
# checked against — read from the component that arms the turn rather
# than restated here.
PUBLISH_HZ = 1_000_000 / abi.read_constexprs(abi.TELEMETRY_COMPONENT, wanted={"kPeriodUs"})["kPeriodUs"]


OBSERVATIONS: tuple[Obs, ...] = (
    # Scheduler panel
    # `since` is when the core's current vCPU became resident, so the
    # panel can say how long it has been there rather than at what tick.
    Obs("sched.cpu", "nova::vcpu::g_sched", rate_hz=20, stamps=("since",)),
    Obs("sched.run", "nova::vcpu::g_vcpus", ("state", "blocked_at"), rate_hz=20, stamps=("blocked_at",)),
    # Each slot's core, empty for a slot its VM does not configure.
    Obs("sched.affinity", "nova::vcpu::g_core", rate_hz=2),
    Obs("sched.slice", "nova::vcpu::g_slice_ticks", durations=("",)),
    # Timer panel
    # Each core's earliest armed timer; the timers themselves are named by the view.
    Obs("timer.queue", "nova::soft_timer::(anonymous)::g_queue", shape=derive.timer_heads),
    Obs("timer.programmed", "nova::soft_timer::(anonymous)::g_programmed", shape=derive.none_if_unset, stamps=("",)),
    Obs("timer.cntvoff", "nova::vcpu::g_cntvoff", rate_hz=2, durations=("",)),
    # Context panel
    # One array, three readings: the trap frame is forty words, the syndrome three of them, the EL1 bank another
    # cut. Separate entries let each travel at its own rate.
    Obs("ctx.trap", "nova::vcpu::g_vcpus", ("ctx",), rate_hz=2, hex=True, as_of="ctx.synced"),
    # The board draws the syndrome alone: five times the rate at a fraction of the bytes.
    Obs("ctx.syndrome", "nova::vcpu::g_vcpus", ("ctx",), shape=derive.trap_syndrome, as_of="ctx.synced"),
    Obs("ctx.el1", "nova::vcpu::g_vcpus", ("el1",), rate_hz=2, hex=True, as_of="ctx.synced"),
    # Both of those shadow registers that live in hardware, so they are
    # the VCPU's state as of this stamp and no earlier.
    Obs("ctx.synced", "nova::vcpu::g_vcpus", ("synced_at",), stamps=("synced_at",)),
    # What the image was built to run: constant, so the change gate emits it once and the rate decides how soon.
    Obs("vm.table", "nova::generated::kGuests",
        ("vmid", "ipa_base", "load_pa", "ipa_size", "vcpus", "cpu", "uart", "auto_start"),
        rate_hz=2, shape=derive.guest_table),
    # PSCI / SMP panel
    Obs("smp.lifecycle", "nova::vm_power::(anonymous)::g_lifecycle", rate_hz=5),
    Obs("smp.claim", "nova::vm_power::(anonymous)::g_claim", rate_hz=5, shape=derive.claim_words),
    Obs("smp.online", "nova::smp::g_online", rate_hz=2),
    Obs("smp.mail", "nova::smp::g_mail", ("req",), rate_hz=5),
    Obs("smp.budget", "nova::vm_power::(anonymous)::g_budget", rate_hz=2),
    # vGIC panel: the only route to injection state, as the gdb stub carries no ICH_*.
    Obs("vgic.lr", "nova::vgic::(anonymous)::g_cpu", ("lr", "lr_source"),
        shape=derive.vgic_inflight, as_of="vgic.synced"),
    Obs("vgic.synced", "nova::vgic::(anonymous)::g_cpu", ("synced_at",), stamps=("synced_at",)),
    # The hop before that one: posted, not yet refilled. refill() moves
    # the source rather than copying it, so this list and the in-flight
    # one are disjoint — which is what makes one snapshot enough.
    Obs("vgic.posted", "nova::vgic::(anonymous)::g_dist", ("spi_source",), rate_hz=5, shape=derive.vgic_posted),
    Obs("vgic.dist", "nova::vgic::(anonymous)::g_dist", ("ctlr", "spi_group", "spi_enabled", "spi_pending"),
        rate_hz=5, shape=derive.vgic_dist),
    # What is still waiting for a list register, and everything of the guest's that decides when it gets one.
    Obs("vgic.held_spi", "nova::vgic::(anonymous)::g_dist", ("spi_enabled", "spi_pending", "spi_prio", "spi_route"),
        rate_hz=5, shape=derive.vgic_held_spis),
    Obs("vgic.held_private", "nova::vgic::(anonymous)::g_cpu", ("redist",), rate_hz=5, shape=derive.vgic_held_privates),
    Obs("vgic.mask", "nova::vgic::(anonymous)::g_cpu", ("vmcr",), shape=derive.vgic_mask, as_of="vgic.synced"),
    Obs("vgic.resident", "nova::vgic::(anonymous)::g_resident", rate_hz=20),
    # Settled in EL2 init, after topo is published — hence polled, and
    # constant thereafter, so the change gate emits it once.
    Obs("vgic.capacity", "nova::vgic::(anonymous)::g_lr_count", rate_hz=2),
    # Devices panel
    Obs("dev.focus", "nova::console_mux::(anonymous)::g_focus", rate_hz=5),
    Obs("dev.uart", "nova::vuart::(anonymous)::g_uart", ("head", "count", "imsc"), rate_hz=5),
    Obs("dev.dma", "nova::dma_device::(anonymous)::g_device", rate_hz=5, stamps=("deadline",)),
    # The table the SMMU walks, not the policy that built it: a fault quarantines a stream by rewriting this entry.
    # At the publish rate, as a stream's pass through `translate` is too brief for 5 Hz.
    Obs("smmu.stream", "nova::smmu::(anonymous)::g_stream_table", rate_hz=PUBLISH_HZ, shape=derive.smmu_streams),
    # As often as the present it is counted from: an older one would read as missed on a VM that has just renewed it.
    Obs("dev.heartbeat", "nova::(anonymous)::g_due", rate_hz=20, shape=derive.heartbeat_deadlines, stamps=("",)),
    # The shared page is guest memory, not an EL2 global.
    Obs("ivc.page", pa=_BOARD["NOVA_BOARD_IVC_SHM_PA"], layout="ivc_ring_page", shape=derive.ivc_rings),
)


def resolve(elf: Path) -> observe.View:
    """What this image answers of the table above, and what each stop's function takes."""
    return observe.resolve(
        elf, [(obs.topic, obs.symbol, obs.fields) for obs in OBSERVATIONS if obs.symbol], [stop.symbol for stop in STOPS]
    )


def available_observations(view: observe.View | None) -> tuple[Obs, ...]:
    """Of the manifest, the observations this image answers.

    A page declared by address has no symbol to be absent, so it always
    carries; no view is no image to ask, which is a pre-run topology."""
    if view is None:
        return OBSERVATIONS
    return tuple(obs for obs in OBSERVATIONS if obs.pa is not None or obs.topic in view.resolved)


def _check_rates() -> None:
    """No entry may be sampled faster than the firmware publishes.

    Checked rather than clamped. A clamp would make a typo behave like a
    considered number; this names the entry and the ceiling it passed,
    which is the thing to look at.
    """
    too_fast = {obs.topic: obs.rate_hz for obs in OBSERVATIONS if obs.rate_hz > PUBLISH_HZ}
    if too_fast:
        raise SystemExit(
            f"nova workbench: sampled faster than the firmware publishes ({PUBLISH_HZ:g} Hz): {too_fast}"
        )


def _check_as_of() -> None:
    """Exit unless each `as_of` names an observed topic arriving at least as often as what it dates."""
    rates = {obs.topic: obs.rate_hz for obs in OBSERVATIONS}
    for obs in OBSERVATIONS:
        if not obs.as_of:
            continue
        if obs.as_of not in rates:
            raise SystemExit(f"nova workbench: {obs.topic} dates itself by {obs.as_of}, which nothing observes")
        if rates[obs.as_of] < obs.rate_hz:
            raise SystemExit(
                f"nova workbench: {obs.topic} arrives at {obs.rate_hz:g} Hz "
                f"but its age {obs.as_of} only at {rates[obs.as_of]:g} Hz"
            )


_check_rates()
_check_as_of()


# A guest's Stage 1 roots and geometry, which the regime roster is built
# from — the same bank the Context panel draws.
EL1_BANKS = "ctx.el1"

# The page the host writes commands into, present only where the command
# component is composed. Its extent comes from the symbol table, so a
# rename fails every demo step that issues a command.
COMMAND_PAGE = "nova::command::(anonymous)::g_page"


def observation_rates(view: observe.View | None, asserted: set[str]) -> dict[str, dict]:
    """Return, for each topic this image answers, what the UI shows beside its value.

    Sample rate, whether it is one of the `asserted`, its `as_of`, stamps and durations when declared, and what
    indexes its array when the image's type says.
    """
    out: dict[str, dict] = {}
    for obs in available_observations(view):
        info: dict = {"rate": obs.rate_hz, "asserted": obs.topic in asserted}
        if obs.as_of:
            info["as_of"] = obs.as_of
        if obs.stamps:
            info["stamps"] = list(obs.stamps)
        if obs.durations:
            info["durations"] = list(obs.durations)
        held = view.resolved.get(obs.topic) if view else None
        if held is not None and held.type.index:
            info["index"] = held.type.index
        out[obs.topic] = info
    return out
