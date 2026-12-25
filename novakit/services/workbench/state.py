"""What the session is, moved only by the transitions here, and what may be asked of it now. Pure: no socket, no clock,
no machine."""

from __future__ import annotations

from dataclasses import dataclass, field, replace
from enum import StrEnum

from .protocol import LifeEvent, Phase


class Act(StrEnum):
    """What a client may ask for. The page offers a control exactly while its act is allowed."""

    LAUNCH = "launch"
    STOP = "stop"
    INPUT = "input"  # console bytes and VM commands: whatever the guest side acts on
    INSPECT = "inspect"  # pause and resume
    ADVANCE = "advance"  # to the next event, or by instructions
    ABORT = "abort"
    SEEK = "seek"


@dataclass(frozen=True, eq=False)
class Hold:
    """One halt command in flight. Compared by identity: only its own end lets the machine go."""

    cmd: str


@dataclass(frozen=True)
class Machine:
    """The machine last launched. What it said outlives it; the next one starts from nothing."""

    run_id: int = 0
    booted: bool = False
    halted: bool = False  # the firmware retired its last guest; a resume does not undo it
    panic: str = ""
    rest: str | None = None  # None while it runs; else the event it stopped on, "" for none
    hold: Hold | None = None


# What a replay takes from the state a run last published. Nothing rests or is held where there is no machine.
RECORDED = {"run_id": int, "booted": bool, "halted": bool, "panic": str}


@dataclass(frozen=True)
class SessionState:
    phase: Phase = Phase.IDLE
    code: int | None = None  # how the machine exited, in the phase that says it did
    machine: Machine = field(default_factory=Machine)

    @classmethod
    def replaying(cls, said: dict) -> SessionState:
        """Standing for a recorded run, by the last state its own session published."""
        return cls(Phase.REPLAY, machine=Machine(**{name: said[name] for name in RECORDED if name in said}))

    def entered(self, phase: Phase, code: int | None = None) -> SessionState:
        """In another phase, where the last machine no longer runs, rests, or is held."""
        return SessionState(phase, code, replace(self.machine, rest=None, hold=None))

    def launched(self, phase: Phase) -> SessionState:
        """With another machine where the last one stood, numbered after it."""
        return SessionState(phase, machine=Machine(run_id=self.machine.run_id + 1))

    @property
    def readable(self) -> bool:
        """Whether a machine stands whose memory can be read, whoever judges it."""
        return self.phase in (Phase.RUNNING, Phase.VERIFYING)

    def heard(self, event: LifeEvent, data: dict) -> SessionState:
        """After a line of the firmware's own console."""
        said = {
            LifeEvent.BOOTED: {"booted": True},
            LifeEvent.HALTED: {"halted": True},
            LifeEvent.PANIC: {"panic": str(data.get("message", ""))},
        }.get(event)
        return self if said is None else self._with(**said)

    def resting(self, at: str | None) -> SessionState:
        """Stopped on the event `at` names, or on none for "", or running again. Only a running session has either."""
        return self._with(rest=at) if self.phase is Phase.RUNNING else self

    def held(self, hold: Hold | None) -> SessionState:
        return self._with(hold=hold)

    def _with(self, **said) -> SessionState:
        return replace(self, machine=replace(self.machine, **said))

    def as_dict(self) -> dict:
        """The state as the wire carries it, flat: a page takes it whole."""
        machine = self.machine
        return {
            "phase": self.phase.value,
            "code": self.code,
            "run_id": machine.run_id,
            "booted": machine.booted,
            "halted": machine.halted,
            "panic": machine.panic,
            "rest": machine.rest,
            "hold": None if machine.hold is None else machine.hold.cmd,
            "can": [act.value for act in Act if refusal(self, act) is None],
        }


def refusal(state: SessionState, act: Act) -> str | None:
    """Why the session cannot do this now, or None. The bridge refuses by it and the page offers by it."""
    phase, machine = state.phase, state.machine
    if act is Act.SEEK:
        return None if phase is Phase.REPLAY else "only a replay can be moved in time"
    if phase is Phase.REPLAY:
        return "this is a replay; there is no machine to drive"
    if act is Act.STOP:
        return None
    if act is Act.LAUNCH:
        # Neither is cut short for a launch, so one accepted now would sit unanswered until it ends.
        return f"session is {phase.value}" if phase in (Phase.BUILDING, Phase.VERIFYING) else None
    if phase is not Phase.RUNNING:
        return f"session is {phase.value}"
    if act is Act.INPUT:
        # Taken now it would be acted on at the resume: input that acts later is worse than a refusal.
        return None if machine.rest is None else "machine is paused"
    if act is Act.ABORT:
        return None if machine.hold else "no inspection to abort"
    return f"inspection in progress: {machine.hold.cmd}" if machine.hold else None
