"""How each observation is sampled and drawn: a rate, a shape and a spelling per topic.

Which global feeds a topic is the build's answer, and the two halves must name the same topics or the
import exits. A guest-memory page has no DWARF, so its address and layout are declared here.
"""

from __future__ import annotations

from dataclasses import dataclass

from ...image import abi, observe
from .. import expect, manifest
from . import derive, hardware

# Board facts the page observations are placed by, read from the header that defines them.
_BOARD = hardware.platform()


@dataclass(frozen=True)
class Obs:
    """One observation, whole: what it reads and how it travels."""

    topic: str
    symbol: str = ""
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


@dataclass(frozen=True)
class Policy:
    """How often a topic is sampled, and what it looks like on the wire."""

    rate_hz: float = 10.0
    hex: bool = False
    shape: derive.Shape | None = None
    as_of: str = ""
    # A u64 that is a moment and a u64 that is a length read alike, and
    # neither reads as a time at all. The pair of `hex`: a presentation
    # word the image cannot answer. See `Obs` for what the names mean.
    stamps: tuple[str, ...] = ()
    durations: tuple[str, ...] = ()



# How often the firmware takes a reading. Sampling faster asks the same
# slot twice for one answer, so this is the ceiling every entry below is
# checked against — read from the component that arms the turn rather
# than restated here.
PUBLISH_HZ = 1_000_000 / abi.read_constexprs(abi.TELEMETRY_COMPONENT, wanted={"kPeriodUs"})["kPeriodUs"]


POLICY: dict[str, Policy] = {
    # Scheduler panel
    # `since` is when the core's current vCPU became resident, so the
    # panel can say how long it has been there rather than at what tick.
    "sched.cpu": Policy(rate_hz=20, stamps=("since",)),
    "sched.slots": Policy(rate_hz=20),
    "sched.run": Policy(rate_hz=20, stamps=("blocked_at",)),
    "sched.affinity": Policy(rate_hz=2),
    "sched.slice": Policy(rate_hz=10, durations=("",)),
    # Timer panel
    "timer.queue": Policy(shape=derive.timer_heads),
    "timer.programmed": Policy(shape=derive.none_if_unset, stamps=("",)),
    "timer.cntvoff": Policy(rate_hz=2, durations=("",)),
    "vm.generation": Policy(rate_hz=2),
    # Context panel — the whole trap frame, twice a second.
    "ctx.trap": Policy(rate_hz=2, hex=True, as_of="ctx.synced"),
    # The board — the syndrome only, current. Five times the rate at a
    # fraction of the bytes, because it carries three words per slot
    # instead of forty.
    "ctx.syndrome": Policy(rate_hz=10, shape=derive.trap_syndrome, as_of="ctx.synced"),
    "ctx.el1": Policy(rate_hz=2, hex=True, as_of="ctx.synced"),
    "ctx.synced": Policy(rate_hz=10, stamps=("synced_at",)),
    # Built once in EL2 init, so the change gate emits it once and the
    # rate only decides how soon.
    "vm.table": Policy(rate_hz=2, shape=derive.guest_table),
    # PSCI / SMP panel
    "smp.lifecycle": Policy(rate_hz=5),
    "smp.claim": Policy(rate_hz=5, shape=derive.claim_words),
    "smp.online": Policy(rate_hz=2),
    "smp.mail": Policy(rate_hz=5),
    "smp.budget": Policy(rate_hz=2),
    # vGIC panel
    "vgic.lr": Policy(rate_hz=10, shape=derive.vgic_inflight, as_of="vgic.synced"),
    "vgic.synced": Policy(rate_hz=10, stamps=("synced_at",)),
    "vgic.token": Policy(rate_hz=5, shape=derive.vgic_posted),
    "vgic.dist": Policy(rate_hz=5, shape=derive.vgic_dist),
    "vgic.held_spi": Policy(rate_hz=5, shape=derive.vgic_held_spis),
    "vgic.held_private": Policy(rate_hz=5, shape=derive.vgic_held_privates),
    "vgic.mask": Policy(rate_hz=10, shape=derive.vgic_mask, as_of="vgic.synced"),
    "vgic.resident": Policy(rate_hz=20),
    # Settled in EL2 init, after topo is published — hence polled, and
    # constant thereafter, so the change gate emits it once.
    "vgic.capacity": Policy(rate_hz=2),
    # Devices panel
    "dev.focus": Policy(rate_hz=5),
    "dev.uart": Policy(rate_hz=5),
    "dev.dma": Policy(rate_hz=5, stamps=("deadline",)),
    # Polled, since a fault quarantines a stream by rewriting this entry. At the
    # publish rate, as a stream's pass through `translate` is too brief for 5 Hz.
    "smmu.stream": Policy(rate_hz=PUBLISH_HZ, shape=derive.smmu_streams),
    "dev.watchdog": Policy(rate_hz=2),
    # As often as the present it is counted from: an older one would read as missed on a VM that has just renewed it.
    "dev.heartbeat": Policy(rate_hz=20, shape=derive.armed_deadlines, stamps=("",)),
}

# IVC panel — the shared page is guest memory, not an EL2 global.
PAGES: tuple[Obs, ...] = (
    Obs("ivc.page", pa=_BOARD["NOVA_BOARD_IVC_SHM_PA"], layout="ivc_ring_page", shape=derive.ivc_rings),
)


def _joined() -> tuple[Obs, ...]:
    """The question and the policy, met at the topic.

    Either alone is a half-observation, and neither raises on its own.
    """
    asked = {want.topic for want in observe.OBSERVED}
    if asked != set(POLICY):
        raise SystemExit(
            "nova workbench: observed symbols and their policies disagree: "
            f"{sorted(asked ^ set(POLICY))}"
        )
    return (
        tuple(
            Obs(
                want.topic,
                want.symbol,
                want.fields,
                rate_hz=POLICY[want.topic].rate_hz,
                hex=POLICY[want.topic].hex,
                shape=POLICY[want.topic].shape,
                as_of=POLICY[want.topic].as_of,
                stamps=POLICY[want.topic].stamps,
                durations=POLICY[want.topic].durations,
            )
            for want in observe.OBSERVED
        )
        + PAGES
    )


OBSERVATIONS: tuple[Obs, ...] = _joined()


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


def asserted_names() -> set[str]:
    """Return every observable a demo's steps name; a walk step names the `ctx.el1` bank it roots in."""
    named: set[str] = set()
    for _name, demo in manifest.iter_demos():
        for variant in manifest.manifest_variants(demo):
            for step in variant.get("steps", []):
                kind = expect.step_kind(step)
                if kind in ("observe", "event"):
                    named.add(expect.step_subject(step))
                elif kind == "walk":
                    # A walk names a regime, which is not an observable.
                    # What it holds a run to is the bank it roots itself
                    # in: the walk reads that and follows what it says.
                    named.add(EL1_BANKS)
    return named


def issued_ops() -> set[str]:
    """Return every host command opcode a demo's steps issue."""
    return {
        str(expect.step_subject(step)).split()[0]
        for _name, demo in manifest.iter_demos()
        for variant in manifest.manifest_variants(demo)
        for step in variant.get("steps", [])
        if expect.step_kind(step) == "command"
    }


def observation_rates(view: observe.View | None = None) -> dict[str, dict]:
    """Return, for each topic this image answers, what the UI shows beside its value.

    Sample rate, whether a demo asserts it, its `as_of`, stamps and durations when declared, and what indexes its
    array when the image's type says.
    """
    asserted = asserted_names()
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
