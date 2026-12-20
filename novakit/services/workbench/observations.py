"""How each observation is sampled and drawn.

The other half — which global feeds which topic, and which members
travel — is the build's, since only an image can answer it. This half is
a rate, a shape and a spelling, and nothing in it can be checked against
an ELF.

The two meet at the topic, checked both ways: a policy for a topic
nobody resolves samples nothing, and a resolved symbol with no policy
goes out at a rate nobody chose.

The one exception carries no symbol: a page of guest memory has no
DWARF, so its address and layout are declared here and held to the board
map by the manifest check.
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
    "sched.run": Policy(rate_hz=20),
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
    "ctx.synced": Policy(rate_hz=10),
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
    "vgic.synced": Policy(rate_hz=10),
    "vgic.token": Policy(rate_hz=5, shape=derive.vgic_posted),
    "vgic.dist": Policy(rate_hz=5, shape=derive.vgic_dist),
    "vgic.resident": Policy(rate_hz=20),
    # Settled in EL2 init, after topo is published — hence polled, and
    # constant thereafter, so the change gate emits it once.
    "vgic.capacity": Policy(rate_hz=2),
    # Devices panel
    "dev.uart": Policy(rate_hz=5),
    "dev.dma": Policy(rate_hz=5, shape=derive.none_if_unset, stamps=("deadline",)),
    # Polled rather than read once with the tables it points at: a fault
    # quarantines a stream, and the entry that changes is this one. At
    # the firmware's own rate because a stream's transit through
    # `translate` is short enough that 5 Hz never caught it, and an
    # unmoving table now costs a word.
    "smmu.stream": Policy(rate_hz=PUBLISH_HZ, shape=derive.smmu_streams),
    "dev.watchdog": Policy(rate_hz=2),
}

# IVC panel — the shared page is guest memory, not an EL2 global.
PAGES: tuple[Obs, ...] = (
    Obs("ivc.page", pa=_BOARD["NOVA_BOARD_IVC_SHM_PA"], layout="ivc_ring_page", hex=True),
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
    """A shadow's age must be readable, and no slower than the shadow.

    Which memory shadows hardware cannot be derived from an ELF, so it
    is declared. What is checked is that the declaration names a topic
    that exists and arrives at least as often — a slower stamp would
    leave a window where a new value wears an old age.
    """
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


# The readings the topology defers to. Named here with the rest of the
# manifest; the session is what does something with them.
GUEST_TABLE = "vm.table"
# A guest's Stage 1 roots and geometry, which the regime roster is built
# from — the same bank the Context panel draws.
EL1_BANKS = "ctx.el1"

# The page the host writes commands into. Named here rather than beside
# the writer, so a rename fails the manifest check instead of a control
# that quietly stops working. Its extent comes from the symbol table.
COMMAND_PAGE = "nova::command::g_page"


def asserted_names() -> set[str]:
    """Every observable a demo's steps name.

    The observation manifest says what the firmware publishes; this says
    which of it any run is ever held to. A screen that shows a value
    without saying whether anything checks it presents a claim and a
    guarantee as the same thing.
    """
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
    """Every host command a demo's steps issue.

    The same question `asserted_names` asks of the two observation
    layers, asked of the one the host writes into: a build offering an
    opcode no run ever sends is a path with no consumer, and nothing
    else counts them.
    """
    return {
        str(expect.step_subject(step)).split()[0]
        for _name, demo in manifest.iter_demos()
        for variant in manifest.manifest_variants(demo)
        for step in variant.get("steps", [])
        if expect.step_kind(step) == "command"
    }


def observation_rates(view: observe.View | None = None) -> dict[str, dict]:
    """What the UI needs to say about a topic beyond its value.

    Sample rate, whether a demo holds this run to it, and which topic
    dates it when the memory shadows hardware — facts the manifests know
    and the UI cannot. Only for what this image answers: advertising a
    topic it cannot publish is a drawer that never fills.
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
        out[obs.topic] = info
    return out
