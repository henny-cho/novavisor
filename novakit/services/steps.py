"""Carrying out the steps a console cannot: read state, wait for an event, drive the machine.

Reuses the bridge's own readers and command writer, adding a predicate over each. Everything opens
lazily, so a step reaching a region before EL2 has published it waits rather than fails.
"""

from __future__ import annotations

import functools

from ..image import elfsym, observe
from ..machine import commands, events, hardware, regimes, trace
from ..machine.observations import COMMAND_PAGE, OBSERVATIONS, resolve
from ..machine.regions import NOT_YET, LayoutMismatch, Refused
from ..machine.snapshot import open_provider
from . import expect, surfaces

# A terminal waits at the same cadence a scenario does.
_POLL_SECONDS = expect.POLL_SECONDS


class Machine:
    """One run's readable surfaces, opened on first use and kept open across a scenario's steps.

    A reader reopened per step would restart its cursor and re-report the whole ring.
    """

    def __init__(self, run: surfaces.Surfaces, view: observe.View | None = None):
        self._elf = run.image_path
        self._shm = run.shm_path
        self._view = view
        self._provider = None
        self._capture: regimes.Capture | None = None
        self._tracer: trace.TraceReader | None = None
        self._writer: commands.Writer | None = None
        self._records: list[trace.Record] = []
        self._anchor = 0

    @property
    def board(self) -> dict[str, int]:
        return hardware.platform()

    def view(self) -> observe.View:
        if self._view is None:
            self._view = resolve(self._elf)
        return self._view

    @functools.cached_property
    def symbols(self) -> elfsym.SymbolTable:
        """The image's names, which take no walk to read."""
        if self._view is not None:
            return self._view.symbols
        with elfsym.opened(self._elf) as image:
            return elfsym.symbols_of(image)

    def provider(self):
        if self._provider is None:
            self._provider = open_provider(
                self._elf, self._shm, self.board["NOVA_BOARD_PHYS_RAM_BASE"], self.view()
            )
        return self._provider

    def reading(self, topic: str) -> object:
        """Return this topic's value now, read without a cursor so every call gets the value itself.

        Raises `KeyError` for a topic this image or build does not publish.
        """
        if topic in self.view().absent:
            raise KeyError(f"this composition does not publish {topic}")
        for obs in OBSERVATIONS:
            if obs.topic == topic:
                return self.provider().read(obs).value
        raise KeyError(f"this build publishes no observation named {topic}")

    def walk(self, regime: str, address: str) -> dict | None:
        """Return where `address` lands in `regime`, or None until EL2 has published its tables.

        Refreshes the capture on every look, since a guest's own regimes appear when it enables its MMU.
        """
        if self._capture is None:
            self._capture = regimes.Capture(self.provider(), self.provider().regimes)
        self._capture.refresh()
        if self._capture.topology is None:
            return None
        return regimes.answer(
            self._capture.topology,
            {"regime": regime, "address": address},
            live=self.provider(),
        )

    def records(self) -> list[trace.Record]:
        """Return every record the rings have produced in this run so far, drained cumulatively."""
        if self._tracer is None:
            self._tracer = trace.TraceReader(
                self._shm,
                self.board["NOVA_BOARD_PHYS_RAM_BASE"],
                self.board["NOVA_BOARD_TRACE_PA"],
                self.board["NOVA_BOARD_TRACE_SIZE"],
            )
        self._records += self._tracer.drain()
        return self._records

    def after_anchor(self):
        """Yield `(index, decoded record)` for every record past the scenario's anchor."""
        # Only the timers: a scenario states an exception class by its number.
        names = {} if self._view is None else {"timers": self._view.timers}
        for index in range(self._anchor, len(self.records())):
            yield index, trace.decode(self._records[index], names)

    def anchor_at(self, index: int) -> None:
        """Move the anchor forward to `index`; it never moves back.

        An action anchors where it was issued, since its effects are older records than its verdict.
        """
        self._anchor = max(self._anchor, index)

    def writer(self) -> commands.Writer:
        if self._writer is None:
            if not self.symbols.has(COMMAND_PAGE):
                raise LayoutMismatch("this image publishes no command page")
            page, size = self.symbols.extent_of(COMMAND_PAGE)
            self._writer = commands.Writer(
                self._shm, self.board["NOVA_BOARD_PHYS_RAM_BASE"], page, size
            )
        return self._writer

    def close(self) -> None:
        for holder in (self._writer, self._tracer, self._provider):
            close = getattr(holder, "close", None)
            if close is not None:
                close()


def _at(fields: dict, name: str) -> object:
    """Return a field by dotted path (`el1.tcr`), or "" where the path leaves the value."""
    held: object = fields
    for part in name.split("."):
        if not isinstance(held, dict):
            return ""
        held = held.get(part, "")
    return held


def _matches(fields: dict, wanted: dict) -> bool:
    return all(str(_at(fields, name)) == str(value) for name, value in wanted.items())


def _select(value: object, where: dict) -> dict | None:
    """The entry a step is talking about, or None while there is none.

    A topic that reads as a list needs a `where` to say which entry; one
    that reads as a record is itself. Equality is over named fields, so
    a topic that reads as neither cannot be the subject of one.
    """
    if isinstance(value, dict):
        return value if _matches(value, where) else None
    if not isinstance(value, list):
        return None
    for entry in value:
        if isinstance(entry, dict) and _matches(entry, where):
            return entry
    return None


def observe_handler(machine: Machine) -> expect.StepHandler:
    """A reading equals what the step says it must.

    Only equality, and only on a value that stays: a sampler asked about
    a moment answers whichever side of it the look landed on.
    """

    def handler(step: dict):
        topic = step["observe"]
        where = step.get("where", {})
        wanted = step.get("equals", {})

        def poll() -> expect.StepOutcome:
            try:
                value = machine.reading(topic)
            except KeyError as error:
                # A topic this build does not publish is a manifest that
                # cannot be satisfied by any run, not a slow boot.
                return expect.step_failed(str(error))
            entry = _select(value, where)
            if entry is None:
                return expect.step_pending(
                    f"nothing in {topic} matches {where}")
            if _matches(entry, wanted):
                return expect.CARRIED
            seen = {name: _at(entry, name) for name in wanted}
            return expect.step_pending(f"{topic} reads {seen}, wanted {wanted}")

        return poll

    return handler


def _walked(answer: dict) -> dict:
    """Flatten a walk's answer to the names a step compares; `x` and `memory` are None where it faulted."""
    probe, through = answer["probe"], answer["through"]
    return {
        "output": probe["output"],
        "through": through and through["probe"]["output"],
        "fault": probe["fault"],
        "x": probe.get("x"),
        "memory": probe.get("memory"),
        "moving": answer["moving"],
    }


def walk_handler(machine: Machine) -> expect.StepHandler:
    """Return a handler that walks one address in one regime and compares where it closes.

    Anything a run is not ready for waits; an address that does not parse, or a layout this build
    does not read, fails outright.
    """

    def handler(step: dict):
        regime = str(step["walk"])
        wanted = step.get("equals", {})
        address = str(step.get("address", ""))
        try:
            regimes.address_of(address)
        except Refused as error:
            refusal = str(error)
            return lambda: expect.step_failed(refusal)

        def poll() -> expect.StepOutcome:
            try:
                answer = machine.walk(regime, address)
            except Refused as error:
                # No such regime yet, or a half the guest has not enabled.
                return expect.step_pending(str(error))
            if answer is None:
                return expect.step_pending("this run has published no page tables")
            walked = _walked(answer)
            if _matches(walked, wanted):
                return expect.CARRIED
            seen = {name: walked.get(name) for name in wanted}
            return expect.step_pending(f"{regime} walks {address} to {seen}, wanted {wanted}")

        return poll

    return handler


def event_handler(machine: Machine) -> expect.StepHandler:
    """A record this run produced, matched by its named fields.

    A hole in the ring is reported as itself. "It did not happen" and
    "the reader was too far behind to see it" are different findings,
    and only one of them is a defect in the machine.
    """

    def handler(step: dict):
        wanted_event = step["event"]
        where = step.get("where", {})

        def poll() -> expect.StepOutcome:
            lost = 0
            for index, fields in machine.after_anchor():
                if fields["event"] == wanted_event and _matches(fields, where):
                    machine.anchor_at(index + 1)
                    return expect.CARRIED
                if fields["event"] == "trace.gap":
                    lost += int(fields.get("count", 0))
            if lost:
                return expect.step_pending(
                    f"{lost} records were lost to a full ring while this step waited, "
                    f"so {wanted_event} may have happened unseen"
                )
            return expect.PENDING

        return poll

    return handler


def parse(text: str, ops: list[dict]) -> tuple[dict, list[int]]:
    """The row `text` asks for, of those a run offers, and its arguments. Raises `Refused`.

    A value out of its band is EL2's to refuse, and its verdict says so.
    """
    offered = {op["name"]: op for op in ops}
    name, *words = text.split() or ["empty"]
    if name not in offered:
        raise Refused(f"this run offers no {name} command "
                      f"(it offers {', '.join(sorted(offered)) or 'none'})")
    takes = len(offered[name]["args"])
    if len(words) != takes:
        raise Refused(f"{name} takes {takes} argument(s), not {len(words)}")
    try:
        return offered[name], [int(word, 0) for word in words]
    except ValueError as error:
        raise Refused(f"{name} takes numbers, not {' '.join(words)}") from error


def issue(machine: Machine, text: str) -> str:
    """Put one command in the ring and return its name. Raises `Refused`.

    Anchors before writing, since everything the command causes precedes its verdict in the ring.
    """
    writer = machine.writer()
    op, args = parse(text, writer.as_dict()["ops"])
    machine.anchor_at(len(machine.records()))
    writer.issue(op["code"], *args)
    return op["name"]


def verdict(machine: Machine, op_name: str) -> str:
    """What the machine answered this command, or empty while it has not."""
    for _index, fields in machine.after_anchor():
        if fields["event"] == "command" and fields["op"] == op_name:
            return fields["result"]
    return ""


def command_handler(machine: Machine) -> expect.StepHandler:
    """Issue one command, then wait for the verdict it caused.

    The verdict is a trace record rather than a return value, so the ring
    answers this step the same way it answers an `event` one.
    """

    def handler(step: dict):
        text = str(step["command"])
        wanted = step.get("expect_result", "ok")
        op_name = ""

        def poll() -> expect.StepOutcome:
            nonlocal op_name
            if not op_name:
                try:
                    op_name = issue(machine, text)
                except Refused as error:
                    return expect.step_failed(str(error))
                return expect.PENDING
            answer = verdict(machine, op_name)
            if not answer:
                return expect.PENDING
            if answer == wanted:
                return expect.CARRIED
            return expect.step_failed(f"{op_name} answered {answer}, wanted {wanted}")

        return poll

    return handler


def _awaiting(handler: expect.StepHandler) -> expect.StepHandler:
    """`handler`, whose step waits while the machine is not ready and fails on a layout no wait would change."""

    def prepare(step: dict):
        poll = handler(step)

        def look() -> expect.StepOutcome:
            try:
                return poll()
            except NOT_YET:
                return expect.PENDING
            except LayoutMismatch as error:
                return expect.step_failed(str(error))

        return look

    return prepare


def _asks_the_image(step: dict) -> bool:
    """Whether a step needs a layout, or names a timer by the variable that holds it."""
    named = events.BY_ID[step["event"]].image if "event" in step else {}
    return "observe" in step or "walk" in step or any(named.get(name) == "timers" for name in step.get("where", {}))


def handlers_for(machine: Machine, scenario: tuple[dict, ...]) -> dict[str, expect.StepHandler]:
    """What carries out each kind of step. An image `scenario` asks is read here, ahead of its machine: that takes
    seconds a running guest would not wait for."""
    if any(map(_asks_the_image, scenario)):
        machine.view()
    return {
        "observe": _awaiting(observe_handler(machine)),
        "event": _awaiting(event_handler(machine)),
        "command": _awaiting(command_handler(machine)),
        "walk": _awaiting(walk_handler(machine)),
    }


def carry_out(machine: Machine, text: str, seconds: float, sleep) -> tuple[str, str]:
    """Issue one command from a terminal and wait up to `seconds` for its verdict.

    Returns the machine's result name ("" when there is none) and a line to print.
    """
    waited = 0.0

    def out_of_time(what: str) -> tuple[str, str]:
        return "", f"{text}: {what} within {seconds:g}s"

    while True:
        try:
            op_name = issue(machine, text)
            break
        except (LayoutMismatch, Refused) as error:
            return "", str(error)
        except NOT_YET:
            pass  # a boot in progress: EL2 places the page in its last init action
        if waited >= seconds:
            return out_of_time("no command ring was advertised")
        sleep(_POLL_SECONDS)
        waited += _POLL_SECONDS

    while True:
        answer = verdict(machine, op_name)
        if answer:
            return answer, f"{text} -> {answer}"
        if waited >= seconds:
            return out_of_time("no verdict")
        sleep(_POLL_SECONDS)
        waited += _POLL_SECONDS
