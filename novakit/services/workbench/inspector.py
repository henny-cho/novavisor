"""The H layer: asynchronous halt, step, advance, and inspection controller."""

from __future__ import annotations

import asyncio  # noqa: TID251 — the event loop lives here
from collections.abc import Callable, Coroutine
from concurrent.futures import ThreadPoolExecutor
from typing import TYPE_CHECKING, Any

from . import halt, snapshot
from .dispatcher import Request
from .protocol import MAX_STEPS, Kind, Src, Topic
from .session import Phase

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


class HaltController:
    """Manages GDB/QMP halt inspection, breakpoints, single-stepping, and state sweeps."""

    def __init__(
        self,
        store: StateStore,
        session: Session,
        reject_fn: Callable[[str, str | None], None],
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
        self.inspector_run = 0
        # The run whose teardown took the machine back; what is left of it is nobody's to stop.
        self.released_run: int | None = None
        # The command the bridge holds the machine for, or None. Reported
        # at both ends so controls follow it instead of what they sent.
        self.flight: dict | None = None
        self.abort = False
        # The previous stop's reading, per topic. A stop publishes the
        # whole machine; this is what lets it also say what moved.
        self.stopped_at: dict[str, object] = {}
        # The one thread that talks to the gdb stub: a request and its reply never interleave with another's, and
        # the loop never waits on the socket.
        self._stub = ThreadPoolExecutor(max_workers=1, thread_name_prefix="gdb-stub")

    async def _on_stub(self, inspector: halt.HaltInspector, call: Callable, *args) -> Any:
        """One exchange with the gdb stub, for a command that has the machine before it and still has it after."""
        self._require(inspector)
        answer = await asyncio.get_running_loop().run_in_executor(self._stub, call, *args)
        self._require(inspector)
        return answer

    def _require(self, inspector: halt.HaltInspector) -> None:
        if self.inspector is not inspector:
            raise Released

    async def hold(self) -> halt.HaltInspector:
        """The held gdb connection, created if this is the first stop."""
        if self.released_run == self.session.run_id:
            raise RuntimeError("the machine is being stopped")
        if self.inspector_run != self.session.run_id:
            await self._detach()
            # The delta's baseline is a stop of *this* run; against the
            # last machine's it would report registers nothing moved.
            self.stopped_at = {}
        if self.inspector is None:
            surfaces = self.session.surfaces
            if surfaces is None:
                raise RuntimeError("no active session surfaces")
            view = self.session.view
            self.inspector = halt.HaltInspector(
                surfaces.qmp_path, surfaces.gdb_path, None if view is None else view.symbols
            )
            self.inspector_run = self.session.run_id
        return self.inspector

    async def _detach(self) -> None:
        inspector, self.inspector = self.inspector, None
        if inspector is not None:
            await asyncio.get_running_loop().run_in_executor(self._stub, inspector.resume)

    async def release(self) -> None:
        """End whatever command is in flight and give the machine back, for good."""
        self.abort = True
        self.released_run = self.session.run_id
        await self._detach()

    async def close(self) -> None:
        await self.release()
        self._stub.shutdown(wait=False)

    async def sweep_to_panels(self, inspector: halt.HaltInspector) -> None:
        """Everything the machine knows about the instant it stopped."""
        data = await self._on_stub(inspector, inspector.pause)
        self.session.paused = True
        was, self.stopped_at = self.stopped_at, {Topic.SYSREG.value: data}
        poller = None
        try:
            poller = await self._ensure_poller()
        except Exception as error:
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
        self.store.publish(
            Topic.LIFE, Kind.EVENT, {"phase": "snapshot-unavailable", "error": str(error)}
        )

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

    async def advance(self, inspector: halt.HaltInspector, data: dict) -> None:
        """Run until a catalogued event, as many times as asked."""
        stops = [str(name) for name in data.get("stops", [])]
        period = max(0.0, min(float(data.get("period", 0.0)), 10.0))
        repeat = max(1, min(int(data.get("repeat", 1)), 1000))
        for index in range(repeat):
            if self.abort:
                break
            if index and period:
                await asyncio.sleep(period)
                if self.abort:
                    break
            await self._on_stub(inspector, inspector.begin, stops)
            self.session.paused = False
            # Every resume, not only the one at launch: between repeats
            # the machine runs again and the reader's pause state must say so.
            self.store.publish(
                Topic.LIFE, Kind.EVENT, {"phase": "armed", "stops": inspector.armed}
            )
            stop = None
            waited = 0.0
            noticed = False
            while stop is None and not self.abort:
                stop = await self._on_stub(inspector, inspector.wait, RUN_SLICE_SECONDS)
                waited += RUN_SLICE_SECONDS
                if stop is None and not noticed and waited >= WAIT_NOTICE_SECONDS:
                    noticed = True
                    self.store.publish(
                        Topic.LIFE,
                        Kind.EVENT,
                        {"phase": "waiting", "stops": sorted(inspector.armed)},
                    )
            if stop is None:
                stop = await self._on_stub(inspector, inspector.interrupt)
            self.session.paused = True
            self.store.publish(
                Topic.LIFE, Kind.EVENT, {"phase": "stopped", **stop.payload()}
            )
            await self.sweep_to_panels(inspector)

    async def arm_at_launch(self, run: int, stops: list[str], reply_to: str | None = None) -> None:
        """Take the stop before the guest of `run` can reach the event."""
        loop = asyncio.get_running_loop()
        deadline = loop.time() + LAUNCH_ARM_TIMEOUT_SECONDS
        surfaces = self.session.surfaces
        while surfaces is not None and not surfaces.gdb_path.exists():
            if loop.time() > deadline:
                self._reject("halt: the machine never came up to be armed", reply_to)
                return
            await asyncio.sleep(LAUNCH_POLL_SECONDS)
            if self.session.run_id != run or self.session.phase is not Phase.RUNNING:
                return
        if self.flight is not None:
            return

        async def arm_and_run(inspector: halt.HaltInspector) -> None:
            await self.advance_from_here(inspector, {"stops": stops})

        await self._inspect("run", arm_and_run, reply_to)

    def take_halt(self, request: Request) -> None:
        """Accept one halt command, or say why it is not one."""
        data = request.data
        command = str(data.get("cmd", ""))
        if command not in HALT_COMMANDS:
            self._reject(f"halt: unknown cmd {command!r}", request.request_id)
            return
        self._spawn(self.halt_command(command, data, request.request_id))

    async def halt_command(
        self, command: str, data: dict, reply_to: str | None = None
    ) -> None:
        """Pause is a held gdb connection; the machine stays stopped."""
        if command == "abort":
            self.abort = True
            return
        if self.flight is not None:
            self._reject("halt: inspection in progress", reply_to)
            return
        step_fn = HALT_STEPS[command]
        await self._inspect(command, lambda inspector: step_fn(self, inspector, data), reply_to)

    async def _inspect(
        self,
        command: str,
        body: Callable[[halt.HaltInspector], Coroutine],
        reply_to: str | None,
    ) -> None:
        """One inspection at a time, both ends on the wire. An advance
        outlasts its click by minutes and answers many times before the
        bridge lets go, so controls follow these two events rather than
        the request they remember sending."""
        self.flight = {"cmd": command}
        self.abort = False
        self.store.publish(Topic.LIFE, Kind.EVENT, {"phase": "halt-begin", **self.flight})
        try:
            await body(await self.hold())
        except Released:
            pass  # its teardown says what became of the machine
        except Exception as error:
            self._reject(f"halt: {error}", reply_to)
        finally:
            self.flight = None
            self.abort = False
            self.store.publish(Topic.LIFE, Kind.EVENT, {"phase": "halt-end"})

    async def halt_stop(self, inspector: halt.HaltInspector, _data: dict) -> None:
        await self.sweep_to_panels(inspector)
        self.store.publish(Topic.LIFE, Kind.EVENT, {"phase": "paused"})

    async def halt_cont(self, _inspector: halt.HaltInspector, _data: dict) -> None:
        await self._detach()
        self.session.paused = False
        self.store.publish(Topic.LIFE, Kind.EVENT, {"phase": "resumed"})

    async def halt_step(self, inspector: halt.HaltInspector, data: dict) -> None:
        if not inspector.paused:
            await self.sweep_to_panels(inspector)
        count = max(1, min(int(data.get("count", 1)), MAX_STEPS))
        result = await self._on_stub(inspector, inspector.step, count, lambda: self.abort)
        self.store.publish(Topic.LIFE, Kind.EVENT, {"phase": "stepped", **result})
        await self.sweep_to_panels(inspector)

    async def halt_run(self, inspector: halt.HaltInspector, data: dict) -> None:
        await self.advance_from_here(inspector, data)

    async def advance_from_here(self, inspector: halt.HaltInspector, data: dict) -> None:
        """Stop a running machine and advance it. A failed advance hands back a machine this call stopped,
        as pause() does, so a refused stop never leaves the reader on a machine that stopped unannounced."""
        stopped_here = not inspector.paused
        if stopped_here:
            await self.sweep_to_panels(inspector)
        try:
            await self.advance(inspector, data)
        except Exception:
            if stopped_here and self.inspector is inspector:
                await self.halt_cont(inspector, data)
            raise


HALT_STEPS = {
    "stop": HaltController.halt_stop,
    "cont": HaltController.halt_cont,
    "step": HaltController.halt_step,
    "run": HaltController.halt_run,
}
HALT_COMMANDS = ("abort", *HALT_STEPS)
