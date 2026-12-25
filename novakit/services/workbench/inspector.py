"""The H layer: asynchronous halt, step, advance, and inspection controller."""

from __future__ import annotations

import asyncio  # noqa: TID251 — the event loop lives here
import contextlib
from collections.abc import Callable, Coroutine
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from typing import TYPE_CHECKING, Any

from ...machine import halt, snapshot
from ...machine.regions import NotYet, Refused
from .dispatcher import Request, told
from .protocol import (
    MAX_PERIOD,
    MAX_REPEATS,
    MAX_STEPS,
    Asker,
    Kind,
    LifeEvent,
    Phase,
    Src,
    Topic,
    names,
    number,
)
from .state import Act, Hold

if TYPE_CHECKING:
    from .session import Session
    from .store import StateStore

# Waiting for a breakpoint is sliced so an abort is answered promptly;
# the machine keeps running across slices, only the listening pauses.
RUN_SLICE_SECONDS = 0.05
# How long to run before saying so. A chosen event may be rare or may
# never occur on this demo; silence reads as a hung bridge.
WAIT_NOTICE_SECONDS = 0.5
# Arming at launch races the guest, so the watch is tight; the budget
# covers QEMU opening its gdb socket.
LAUNCH_POLL_SECONDS = 0.02
LAUNCH_ARM_TIMEOUT_SECONDS = 10.0


class Released(Exception):
    """The machine was given back under this command: the rest of it has nothing to act on."""


@dataclass(frozen=True)
class Asked:
    """What a halt command was asked with, read whole before the machine is touched for it."""

    stops: list[str] = field(default_factory=list)
    repeat: int = 1
    period: float = 0
    count: int = 1

    @classmethod
    def of(cls, data: dict) -> Asked:
        return cls(
            stops=names(data, "stops"),
            repeat=number(data, "repeat", cls.repeat, 1, MAX_REPEATS),
            period=number(data, "period", cls.period, 0, MAX_PERIOD, whole=False),
            count=number(data, "count", cls.count, 1, MAX_STEPS),
        )


class HaltController:
    """Manages gdb halt inspection, breakpoints, single-stepping, and state sweeps."""

    def __init__(
        self,
        store: StateStore,
        session: Session,
        reject_fn: Callable[[Asker, str], None],
        ensure_poller_fn: Callable[[], Coroutine[Any, Any, snapshot.SnapshotPoller | None]],
        newest_ts_fn: Callable[[], int | None],
        spawn_fn: Callable[[Coroutine], asyncio.Task],
    ) -> None:
        self.store = store
        self.session = session
        self._reject = reject_fn
        self._ensure_poller = ensure_poller_fn
        self._newest_ts = newest_ts_fn
        self._spawn = spawn_fn

        self.inspector: halt.HaltInspector | None = None
        # From a teardown until the next run: what is left of the machine is nobody's to stop.
        self.released = False
        # What cuts short the command now holding the machine. Each has its own, so one sent late ends nothing else.
        self._abort = asyncio.Event()
        # The previous stop's reading, per topic. A stop publishes the
        # whole machine; this is what lets it also say what moved.
        self.stopped_at: dict[str, object] = {}
        # The one thread that talks to the gdb stub: a request and its reply never interleave with another's, and
        # the loop never waits on the socket.
        self._stub = ThreadPoolExecutor(max_workers=1, thread_name_prefix="gdb-stub")

    async def _on_stub(self, inspector: halt.HaltInspector, call: Callable, *args) -> Any:
        """One exchange with the gdb stub, for a command that has the machine before it and still has it after."""
        self._require(inspector)
        try:
            answer = await asyncio.get_running_loop().run_in_executor(self._stub, call, *args)
        except OSError as error:  # the machine ended, or has not opened its stub yet
            self._require(inspector)
            raise Refused(f"the machine did not answer: {error}") from error
        self._require(inspector)
        return answer

    def _require(self, inspector: halt.HaltInspector) -> None:
        if self.inspector is not inspector:
            raise Released

    def new_run(self) -> None:
        self.released = False
        # The delta's baseline is a stop of *this* run; against the last
        # machine's it would report registers nothing moved.
        self.stopped_at = {}

    def hold(self) -> halt.HaltInspector:
        """The held gdb connection, created if this is the first stop."""
        if self.released:
            raise Refused("the machine is being stopped")
        if self.inspector is None:
            surfaces = self.session.surfaces
            if surfaces is None:
                raise RuntimeError("no active session surfaces")
            view = self.session.view
            self.inspector = halt.HaltInspector(
                surfaces.gdb_path, None if view is None else view.symbols
            )
        return self.inspector

    async def _detach(self) -> None:
        inspector, self.inspector = self.inspector, None
        if inspector is not None:
            await asyncio.get_running_loop().run_in_executor(self._stub, inspector.resume)

    async def release(self) -> None:
        """End whatever command is in flight and give the machine back, for good."""
        self._abort.set()
        self.released = True
        await self._detach()

    async def close(self) -> None:
        await self.release()
        self._stub.shutdown(wait=False)

    async def sweep_to_panels(self, inspector: halt.HaltInspector) -> None:
        """Everything the machine knows about the instant it stopped."""
        data = await self._on_stub(inspector, inspector.pause)
        if self.session.state.machine.rest is None:
            self.session.rest("")  # a stop that has a name was given it by whoever saw it
        was, self.stopped_at = self.stopped_at, {Topic.SYSREG.value: data}
        poller = None
        try:
            poller = await self._ensure_poller()
        except NotYet:
            pass  # stopped at launch, ahead of the memory this reads
        except Exception as error:
            self._require(inspector)  # a machine that has gone takes its memory with it, and nothing failed
            self._unavailable(error)
        self._require(inspector)
        at = self.stop_floor(poller)
        self.store.publish(
            Topic.SYSREG,
            Kind.SNAPSHOT,
            self.with_delta(data, was, Topic.SYSREG.value, at),
            src=Src.HALT,
        )
        if poller is None:
            return
        try:
            values = await asyncio.get_running_loop().run_in_executor(None, poller.sweep)
        except Exception as error:
            self._require(inspector)
            self._unavailable(error)
            return
        self._require(inspector)
        for obs, value in values:
            self.stopped_at[obs.topic] = value
            self.store.publish(
                obs.topic,
                Kind.SNAPSHOT,
                self.with_delta(value, was, obs.topic, at),
                src=Src.HALT,
            )

    def _unavailable(self, error: Exception) -> None:
        self.store.announce(LifeEvent.SNAPSHOT_UNAVAILABLE, {"error": str(error)})

    def stop_floor(self, poller: snapshot.SnapshotPoller | None) -> int | None:
        """The machine's clock as of the stop, from below. The instant itself
        is unreadable (QEMU's stub exposes no counter), so the freshest
        firmware timestamp in the frozen memory stands in: the newest ring
        record, or the newest published slot without a ring."""
        floors = [self._newest_ts(), None if poller is None else poller.newest_stamp()]
        known = [floor for floor in floors if floor is not None]
        return max(known) if known else None

    @staticmethod
    def with_delta(value: Any, previous: dict, topic: str, at: int | None) -> dict:
        """A stopped reading, what moved since the last stop, and when it is of."""
        payload = {"values": value}
        if topic in previous:
            payload["changed"] = snapshot.changed_mask(previous[topic], value)
        if at is not None:
            payload["ts"] = at
        return payload

    async def advance(self, inspector: halt.HaltInspector, asked: Asked, abort: asyncio.Event) -> None:
        """Run until a catalogued event, as many times as asked."""
        for index in range(asked.repeat):
            if index and asked.period:
                with contextlib.suppress(TimeoutError):
                    await asyncio.wait_for(abort.wait(), asked.period)
            if abort.is_set():
                break
            await self._on_stub(inspector, inspector.begin, asked.stops)
            self.session.rest(None)
            self.store.announce(LifeEvent.ARMED, {"stops": inspector.armed})
            stop = None
            waited = 0.0
            noticed = False
            while stop is None and not abort.is_set():
                stop = await self._on_stub(inspector, inspector.wait, RUN_SLICE_SECONDS)
                waited += RUN_SLICE_SECONDS
                if stop is None and not noticed and waited >= WAIT_NOTICE_SECONDS:
                    noticed = True
                    self.store.announce(LifeEvent.WAITING, {"stops": sorted(inspector.armed)})
            if stop is None:
                stop = await self._on_stub(inspector, inspector.interrupt)
            self.session.rest(stop.event)
            self.store.announce(LifeEvent.STOPPED, {"stop": stop.payload()})
            await self.sweep_to_panels(inspector)

    async def arm_at_launch(self, run: int, stops: list[str], asker: Asker) -> None:
        """Take the stop before the guest of `run` can reach the event."""
        loop = asyncio.get_running_loop()
        deadline = loop.time() + LAUNCH_ARM_TIMEOUT_SECONDS
        surfaces = self.session.surfaces
        while surfaces is not None and not surfaces.gdb_path.exists():
            if loop.time() > deadline:
                self._reject(asker, "halt: the machine never came up to be armed")
                return
            await asyncio.sleep(LAUNCH_POLL_SECONDS)
            machine = self.session.state.machine
            if machine.run_id != run or self.session.state.phase is not Phase.RUNNING:
                return
        try:
            command = self._begin("run", Asked(stops), asker)
        except Refused as error:
            self._reject(asker, f"halt: {error}")
            return
        await command

    def take_halt(self, request: Request) -> None:
        """Accept one halt command, or raise why it is not one."""
        command = str(request.data.get("cmd", ""))
        if command == "abort":
            self.session.require(Act.ABORT)
            self._abort.set()
        elif command in HALT_STEPS:
            self._spawn(self._begin(command, Asked.of(request.data), request.asker))
        else:
            raise Refused(f"unknown cmd {command!r}")

    def _begin(self, command: str, asked: Asked, asker: Asker) -> Coroutine:
        """Take the machine for one command and return what carries it out. Raises `Refused`.

        Taken before that starts, so of two requests in one turn only one passes, and an abort sent next is its own.
        """
        hold = self.session.begin_hold(HALT_STEPS[command][0], command)
        self._abort = asyncio.Event()
        return self._inspect(hold, self._abort, asked, asker)

    async def _inspect(self, hold: Hold, abort: asyncio.Event, asked: Asked, asker: Asker) -> None:
        try:
            await HALT_STEPS[hold.cmd][1](self, self.hold(), asked, abort)
        except Released:
            pass  # its teardown says what became of the machine
        except Exception as error:
            self._reject(asker, f"halt: {told(error)}")
        finally:
            self.session.end_hold(hold)

    async def halt_stop(self, inspector: halt.HaltInspector, _asked: Asked, _abort: asyncio.Event) -> None:
        await self.sweep_to_panels(inspector)
        self.store.announce(LifeEvent.PAUSED)

    async def halt_cont(self, _inspector: halt.HaltInspector, _asked: Asked, _abort: asyncio.Event) -> None:
        await self._detach()
        self.session.rest(None)
        self.store.announce(LifeEvent.RESUMED)

    async def halt_step(self, inspector: halt.HaltInspector, asked: Asked, abort: asyncio.Event) -> None:
        if not inspector.paused:
            await self.sweep_to_panels(inspector)
        result = await self._on_stub(inspector, inspector.step, asked.count, abort.is_set)
        self.session.rest(result["stop"]["event"])
        self.store.announce(LifeEvent.STEPPED, result)
        await self.sweep_to_panels(inspector)

    async def halt_run(self, inspector: halt.HaltInspector, asked: Asked, abort: asyncio.Event) -> None:
        """Stop a running machine and advance it. A failed advance hands back a machine this call stopped,
        as pause() does, so a refused stop never leaves the reader on a machine that stopped unannounced."""
        stopped_here = not inspector.paused
        if stopped_here:
            await self.sweep_to_panels(inspector)
        try:
            await self.advance(inspector, asked, abort)
        except Exception:
            if stopped_here and self.inspector is inspector:
                await self.halt_cont(inspector, asked, abort)
            raise


HALT_STEPS = {
    "stop": (Act.INSPECT, HaltController.halt_stop),
    "cont": (Act.INSPECT, HaltController.halt_cont),
    "step": (Act.ADVANCE, HaltController.halt_step),
    "run": (Act.ADVANCE, HaltController.halt_run),
}
