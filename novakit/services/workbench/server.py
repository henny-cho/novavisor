"""The socket edge: one port serves the UI and fans out store frames on the flush cadence.

The serving end of websockets, imported lazily. Every frame is produced elsewhere, so wire content
is testable without a socket.
"""

from __future__ import annotations

import asyncio  # noqa: TID251 — the event loop lives here
import contextlib
import signal
import sys
import time
import uuid
from collections.abc import AsyncIterator, Callable
from dataclasses import dataclass, field
from operator import itemgetter
from pathlib import Path

from ...core import config
from ..surfaces import Surfaces, open_surfaces
from . import commands, hardware, history, recording, regimes, static, trace
from .dispatcher import (
    Dispatcher,
    Handler,
    QueryCancelled,
    QueryRejected,
    Request,
)
from .inspector import HaltController
from .poller import ObservationPoller
from .protocol import (
    MAX_BUCKETS,
    OWN,
    Asker,
    Clock,
    Envelopes,
    Kind,
    LifeEvent,
    Phase,
    ProtocolError,
    Src,
    Topic,
    decode_bytes,
    encode,
    may_connect,
)
from .regions import NOT_YET
from .session import Deps, Session, Target, initial_topology
from .state import Act, Refused
from .store import StateStore
from .trace_drain import TraceDrain

# How often the downlink is flushed to every connection. The H and T
# loops keep their own cadences beside the state they pace.
FLUSH_INTERVAL_SECONDS = 0.05
# How many messages a page may leave unread before it is cut off: a second of them.
BACKLOG = round(1 / FLUSH_INTERVAL_SECONDS)
# How long the machine may run without EL2 taking a command before the bridge says so. Far past the wait
# the firmware declares, which is milliseconds, so a slow host is not taken for a machine that drains nothing.
COMMAND_PATIENCE_SECONDS = 0.5
COMMAND_POLL_SECONDS = 0.05
WS_PATH = "/ws"
# Columns a window request is answered in, when it does not say. A
# resolution, not a cap on data: the density always covers the whole
# window and only the individual marks are gated on it, because more
# points than pixels is a density by definition.
DEFAULT_BUCKETS = 1200


def _require_websockets():
    try:
        from websockets.asyncio import server as websocket_server  # noqa: TID251
        from websockets.datastructures import Headers  # noqa: TID251
        from websockets.exceptions import ConnectionClosed  # noqa: TID251
        from websockets.http11 import Response  # noqa: TID251
    except ImportError as error:
        raise SystemExit(
            "nova workbench: the pinned websockets package is missing; "
            "run novakit/python-env"
        ) from error
    return websocket_server, Headers, Response, ConnectionClosed


@dataclass(frozen=True)
class Page:
    """One connection's own side of the wire: what it has yet to be sent, and its answers since the last flush."""

    outbox: asyncio.Queue[str] = field(default_factory=lambda: asyncio.Queue(BACKLOG))
    answers: list[tuple[int, dict]] = field(default_factory=list)  # each with the last broadcast before it


def interleaved(frames: list[dict], answers: list[tuple[int, dict]]) -> list[dict]:
    """One page's flush: the broadcast in its order, each answer behind the last frame said before it."""
    placed = [((frame["seq"], 0), frame) for frame in frames] + [((after, 1), frame) for after, frame in answers]
    return [frame for _, frame in sorted(placed, key=itemgetter(0))]


class Bridge:
    """A running bridge: the store, the session, and the serving socket."""

    def __init__(
        self,
        *,
        ui_root: Path,
        deps: Deps | None = None,
        surfaces: Surfaces | None = None,
        trace_history: int = history.DEFAULT_CAPACITY,
        recorder: recording.Recorder | None = None,
    ):
        # The tee sits on publish(), the single funnel every broadcast
        # passes through, and ahead of the frame window — so the file
        # holds all that was said of the run, what the window shed included.
        self._recorder = recorder
        self._envelopes = Envelopes(Clock())
        self.store = StateStore(self._envelopes, on_frame=None if recorder is None else recorder.frame)
        if recorder is not None:
            recorder.on_failure = self._recording_failed
        self.session = Session(self.store, deps, surfaces)
        self._ui_root = ui_root
        self._pages: dict[object, Page] = {}
        self._tasks: set[asyncio.Task] = set()
        # Kept out of _tasks: the general workers hold the session lock
        # for a build or a verify, and cancelling them has to wait for
        # that. The trace loop must outlive the stop instead, so the
        # tail of a run is still there to drain.
        self._trace_task: asyncio.Task | None = None
        # Run ids already sealed. finalize_run is reached from three
        # places that can race, and a run's totals are decided once.
        self._sealed: dict[int, trace.RunTotals] = {}
        self._closing = False
        self._server = None
        self._flusher: asyncio.Task | None = None
        # The S-layer observation poller manages DWARF provider mapping and S-layer polling.
        self._poller_service = ObservationPoller(
            self.store, self.session, self._board_numbers
        )
        # The bridge's memory of the run. The firmware's rings hold
        # about a second, so this is where the cause of anything noticed
        # late is still findable.
        self._history = history.History(trace_history)
        # The T-layer trace drain manages trace ring attachment, draining, and pacing.
        self._trace_service = TraceDrain(
            self.store,
            self._history,
            self.session,
            self._recorder,
            self._board_numbers,
            self._image_has_tracing,
        )
        # The H-layer halt controller manages gdb inspection, breakpoints, and stepping.
        self._halt_service = HaltController(
            self.store,
            self.session,
            self._reject,
            self._poller_service.ensure_poller,
            self._trace_service.newest_ts,
            self.spawn,
        )
        self._dispatcher = Dispatcher(
            self._handlers(),
            require=self.session.require,
            is_live=self._is_live,
            reject=self._reject,
            cancel=self._cancelled,
            spawn=self.spawn,
        )
        self.session.on_run_start = self._run_started
        self.session.on_teardown = self._halt_service.release
        self._board: dict[str, int] | None = None
        # Stamped into every connect topology: a changed token is the
        # restart signal, whatever the sequence counter says.
        self._token = uuid.uuid4().hex[:8]
        # A run read back from disk, if this bridge is showing one.
        self._replay: recording.Recording | None = None
        self._replay_frames: list[dict] = []

    def load_replay(self, rec: recording.Recording) -> None:
        """Serve a recorded run by filling the history and topology the live bridge answers from."""
        self._replay = rec
        self.session.enter_replay(rec.last_state())
        # Nothing in a replay reads a region header, so the clock the
        # timestamps are in comes from the meta.
        self._history.freq_hz = int(rec.meta.get("freq_hz", 0))
        self._history.adopt(rec.records)
        if rec.topology:  # a run that ended in its build never said its world
            self.store.adopt_topology(rec.topology)
        # Numbered once, so a client that reconnects recognises what it already has. A page asks for its own answers.
        self._replay_frames = [
            self.store.number(frame)
            for frame in rec.frames
            if frame["topic"] not in OWN
        ]
        # A summary's span says what may be asked for. The recorded ones name what the recording bridge still
        # held, so the last, which is the one a page keeps, names what this bridge does.
        for frame in reversed(self._replay_frames):
            if frame["topic"] == Topic.TRACE.value and frame["kind"] == Kind.EVENT.value:
                frame["data"] = frame["data"] | {"span": self._history.span().as_dict()}
                break

    async def open(self, host: str, port: int) -> None:
        websocket_server, headers_type, response_type, _ = _require_websockets()

        def process_request(_connection, request):
            if request.path != WS_PATH:
                reply = static.resolve(self._ui_root, request.path)
            elif may_connect(request.headers.get("Origin"), request.headers.get("Host"), host):
                return None  # proceed with the WebSocket handshake
            else:
                reply = static.FORBIDDEN
            headers = headers_type()
            headers["Content-Type"] = reply.content_type
            headers["Content-Length"] = str(len(reply.body))
            headers["Connection"] = "close"
            return response_type(reply.status, reply.reason, headers, reply.body)

        self._server = await websocket_server.serve(
            self._handler, host, port, process_request=process_request
        )
        self._ensure_flusher()
        if self.session.surfaces is not None:
            # Beside the sockets, so the CLI twin that already globs for
            # a session can ask this bridge for its history instead of
            # reading the firmware's rings over its shoulder.
            self.session.surfaces.port_path.write_text(str(self.port))
        self.watch_machine()

    def _ensure_flusher(self) -> None:
        """The 50 ms loop that empties the store, for either reason.

        It serves the wire and the file both — connections get frames,
        the recorder gets its write — and either alone is reason enough
        to run it.
        """
        if self._flusher is None:
            self._flusher = self._start(self._flush_loop())

    def watch_machine(self) -> None:
        """Start the loops that follow the machine, socket or no socket.

        Apart from open() because the rings fill whether or not anybody
        is connected: a measurement that wants only the records would
        otherwise have to bind a port to be allowed to read them.
        """
        if self.session.surfaces is None or self._trace_task is not None:
            return
        self._ensure_flusher()
        self.spawn(self._poller_service.loop())
        self._trace_task = self._start(self._trace_service.loop())
        self.session.on_run_end = self.finalize_run

    @property
    def port(self) -> int:
        return self._server.sockets[0].getsockname()[1]

    def spawn(self, coroutine) -> None:
        """Run session work without dropping the task reference."""
        self._tasks.add(self._start(coroutine))

    def _start(self, coroutine) -> asyncio.Task:
        """The one way this bridge starts a task, so none can end without saying why."""
        task = asyncio.create_task(coroutine)
        task.add_done_callback(self._reap)
        return task

    async def settled(self) -> None:
        """Wait for the work this bridge has spawned.

        An answer built on a worker is finished after the call that
        asked for it returns, so whoever needs the answer itself waits
        here rather than guessing at a sleep.
        """
        while self._tasks:
            await asyncio.gather(*tuple(self._tasks), return_exceptions=True)
            await asyncio.sleep(0)  # a gather of finished tasks does not yield, and they leave the set by a callback

    def _reap(self, task: asyncio.Task) -> None:
        self._tasks.discard(task)
        if task.cancelled():
            return
        error = task.exception()
        if error is not None:
            self._report(LifeEvent.TASK_FAILED, str(error))

    def _recording_failed(self, reason: str) -> None:
        self._report(LifeEvent.RECORDING_FAILED, reason)

    def _report(self, event: LifeEvent, error: str) -> None:
        """Say a loss on the wire, and to the terminal in case the loop that empties the wire is what was lost."""
        self.store.announce(event, {"error": error})
        print(f"[workbench] {event}: {error}", file=sys.stderr)

    async def close(self) -> None:
        self._closing = True
        if self._flusher is not None:
            self._flusher.cancel()
        for task in tuple(self._tasks):
            task.cancel()
        for connection in self._pages:
            connection.transport.abort()  # a goodbye would wait for good on one that has stopped reading
        if self._server is not None:
            self._server.close()
            await self._server.wait_closed()
        # Before the trace loop is cancelled: stopping the machine is
        # what fixes the ring heads, and session.stop() calls back into
        # finalize_run to drain up to them. Cancelling first would close
        # the reader on whatever the run last wrote.
        await self.session.stop()
        await self._halt_service.close()
        if self._trace_task is not None:
            self._trace_task.cancel()
        if self._recorder is not None:
            # After the session, so the last frames of a shutdown are in
            # the file the run is judged by.
            self._recorder.close()
            written = self._recorder.written
            total = sum(self._recorder.sizes().values())
            print(
                f"[workbench] recorded {len(written)} run(s) to {self._recorder.root} "
                f"({total / 1e6:.1f} MB): {', '.join(run.name for run in written)}"
                + (f"; ended early: {self._recorder.failure}" if self._recorder.failure else "")
            )

    def _run_started(self) -> None:
        """Every layer lets go of the last machine before any of them reads the next one."""
        for layer in (self._poller_service, self._trace_service, self._halt_service):
            layer.new_run()
        self.store.forget_run()

    def finalize_run(self, run: int, producer_dead: bool) -> trace.RunTotals:
        """Seal one run's totals once, whichever of the three run boundaries arrives first.

        The first caller drains the rings to the dead writer's heads; later callers get the same totals.
        """
        sealed = self._sealed.get(run)
        if sealed is not None:
            return sealed
        totals = self._trace_service.drain_to_head(producer_dead)
        self._sealed[run] = totals
        if self._recorder is not None:
            # Only the raw facts. The counts are re-derived from the
            # records the file already holds, so a stored total is one
            # more thing free to disagree with the stream.
            self._recorder.note(**totals.raw())
        # `freq_hz` travels with it so sealed ticks read as durations.
        said = totals.as_dict(trace.image_names(self.store.topology))
        self.store.announce(LifeEvent.RUN_SEALED, {"run_id": run, "freq_hz": self._history.freq_hz, **said})
        return totals

    def _connect_payload(self) -> list[dict]:
        """A joining client's start: the world and the session, the whole run in a replay, then what this session has
        said since."""
        opening, *kept = self.store.connect_frames(
            {"bridge": self._token, "session": self.session.state.as_dict()}
        )
        return [opening, *self._replay_frames, *kept]

    async def _handler(self, connection) -> None:
        *_, closed = _require_websockets()
        page = Page()
        page.outbox.put_nowait(encode(self._connect_payload()))
        self._pages[connection] = page  # nothing awaited since the opening was made, so no flush falls between them
        try:
            async with asyncio.TaskGroup() as both_ways:
                writer = both_ways.create_task(self._write(connection, page.outbox))
                await self._read(connection)
                writer.cancel()
        except* (closed, OSError):
            pass  # a tab that navigated away, slept, or missed the keepalive deadline
        finally:
            self._pages.pop(connection, None)
            self._dispatcher.forget(connection)

    async def _read(self, connection) -> None:
        async for message in connection:
            try:
                self._dispatcher.handle(message, connection)
            except ProtocolError as error:
                await connection.close(code=1008, reason=str(error)[:120])
                return

    @staticmethod
    async def _write(connection, outbox: asyncio.Queue[str]) -> None:
        while True:
            await connection.send(await outbox.get())

    def _handlers(self) -> tuple[Handler, ...]:
        """What a client may send: the topic, what answers it, and what it asks of the session.

        A question and its answer share a topic; the Kind tells them apart.
        """
        return (
            Handler(Topic.UART, self._send_uart, Act.INPUT),
            Handler(Topic.TRACE, self._answer_window, query=True),
            Handler(Topic.RECORDS, self._answer_records, query=True),
            Handler(Topic.PROBE, self._answer_probe, query=True),
            Handler(Topic.CURSOR, self._answer_cursor, Act.SEEK, query=True),
            Handler(Topic.CMD, self._issue_command, Act.INPUT),
            Handler(Topic.TARGET, self._select_target, Act.LAUNCH),
            Handler(Topic.STOP, self._stop_machine, Act.STOP),
            Handler(Topic.HALT, self._halt_service.take_halt),  # each command asks for its own act
        )

    def _is_live(self, request: Request) -> bool:
        """Whether anyone is still there to be answered."""
        return not self._closing and request.asker.connection in self._pages

    def _send_uart(self, request: Request) -> None:
        self.session.send_bytes(decode_bytes(str(request.data.get("bytes", ""))))

    def _select_target(self, request: Request) -> None:
        """Point the session at a demo, and arm before it can run away."""
        data = request.data
        demo = data.get("demo")
        if not demo:
            raise ValueError("missing demo")
        variant = data.get("variant")
        stops = [str(name) for name in data.get("stops", [])]
        target = Target(
            demo=str(demo),
            variant=None if variant is None else str(variant),
            verify=bool(data.get("verify", False)),
        )
        self.spawn(self._launch(target, stops, request.asker))

    async def _launch(self, target: Target, stops: list[str], asker: Asker) -> None:
        run = await self.session.select(target)
        if run is not None and stops:
            await self._halt_service.arm_at_launch(run, stops, asker)

    def _stop_machine(self, request: Request) -> None:
        """End the run the reader is watching, leaving nothing selected."""
        del request  # a stop names no target
        self.spawn(self.session.stop())

    def _reply(self, asker: Asker, topic: Topic | str, kind: Kind, data: dict, *, src: Src | str = Src.BRIDGE,
               ts: int | None = None) -> None:
        """Tell the page that asked, if it is still there, and nobody else. It hears it with the next flush."""
        page = self._pages.get(asker.connection)
        if page is not None:
            answer = self._envelopes.answer(asker.request_id, topic, kind, data, src=src, ts=ts)
            page.answers.append((self._envelopes.seq, answer))

    def _reject(self, asker: Asker, reason: str) -> None:
        self._reply(asker, Topic.LIFE, Kind.EVENT, {"event": LifeEvent.UPLINK_REJECTED.value, "reason": reason})

    def _cancelled(self, asker: Asker, reason: str) -> None:
        self._reply(asker, Topic.LIFE, Kind.EVENT, {"event": LifeEvent.QUERY_CANCELLED.value, "reason": reason})

    def _board_numbers(self) -> dict[str, int]:
        """Board constants, read once. The headers do not change while
        the bridge runs, and the attach probe asks at 200 Hz."""
        if self._board is None:
            self._board = hardware.platform()
        return self._board

    def _image_has_tracing(self) -> bool:
        """Whether this build carries the ring writer, per the image's symbols; True without an image.

        Asked of the image: inferring it from empty regions would tell a slow machine it has no tracing.
        """
        view = self.session.view
        return view is None or view.symbols.has(trace.WRITER_SYMBOL)

    async def _answer_probe(self, request: Request) -> None:
        """Walk this run's page tables for one client and reply with the map.

        Rejected while the run has published no page tables.
        """
        captured = self.store.topology.get("memory")
        if not captured:
            raise QueryRejected("this run has published no page tables")
        answer = await self._answer_off_loop(
            regimes.answer, captured, request.data, self._poller_service.provider
        )
        self._reply(request.asker, Topic.PROBE, Kind.SNAPSHOT, answer, src=Src.SNAP)

    async def _answer_off_loop(self, build, *inputs):
        """Build one answer on a worker and return it only if its run is still current.

        Raises `QueryCancelled` when the run changed meanwhile, otherwise `QueryRejected` for a build error.
        """
        run = self.session.state.machine.run_id
        loop = asyncio.get_running_loop()
        try:
            answer = await loop.run_in_executor(None, build, *inputs)
        except (KeyError, ValueError, *NOT_YET) as error:
            if self.session.state.machine.run_id != run:
                raise QueryCancelled("the run changed while the answer was built") from error
            raise QueryRejected(str(error)) from error
        if self.session.state.machine.run_id != run:
            raise QueryCancelled("the run changed while the answer was built")
        return answer

    @staticmethod
    def _word(value) -> int:
        """One command argument, as the ring carries it.

        A whole number or nothing. `int()` would take a float and
        truncate it, which is the same quiet reinterpretation EL2
        refuses on its own side rather than narrow.
        """
        if isinstance(value, bool) or not isinstance(value, int):
            raise ValueError(f"a command argument must be a whole number, not {value!r}")
        return value

    def _issue_command(self, request: Request) -> None:
        """Put one command in this run's ring.

        EL2's trace record answers it, on the same axis as the effects it caused, so only a refusal or a command
        nobody took is published here.
        """
        data = request.data
        name = str(data.get("op", ""))
        if name not in commands.OPS:
            raise ValueError(f"unknown op {name!r}")
        a, b = self._word(data.get("a", 0)), self._word(data.get("b", 0))
        writer = self._poller_service.ensure_writer()
        if writer is None:
            raise Refused("this run has published no command ring")
        index = writer.issue(commands.OPS[name], a, b)
        self.spawn(self._await_taken(writer, index, self.session.state.machine.run_id, request.asker))

    async def _await_taken(self, writer: commands.Writer, index: int, run: int, asker: Asker) -> None:
        """Say so when EL2 leaves a command in the ring. Time at rest does not count: nothing drains then."""
        waited = 0.0
        while waited < COMMAND_PATIENCE_SECONDS:
            await asyncio.sleep(COMMAND_POLL_SECONDS)
            state = self.session.state
            if state.phase is not Phase.RUNNING or state.machine.run_id != run:
                return  # the writer lives as long as its run
            if writer.taken(index):
                return
            if state.machine.rest is None:
                waited += COMMAND_POLL_SECONDS
        self._reject(asker, f"cmd: EL2 took nothing for {COMMAND_PATIENCE_SECONDS} s")

    async def _answer_cursor(self, request: Request) -> None:
        """Seek a replay to `ts`: each topic's reading as of then, then a `cursor` frame."""
        try:
            ts = int(request.data.get("ts"))
        except (TypeError, ValueError):
            raise QueryRejected("ts must be an integer") from None
        wire = self._replay.wire_ts(ts)
        state = self._replay.at(wire)
        # Ordinary snapshot frames, in the shape the panels already
        # apply: a seek-specific payload would teach the client a second
        # way to take a value.
        for frame in state.values():
            self._reply(
                request.asker, frame["topic"], Kind.SNAPSHOT, frame["data"], src=frame["src"], ts=frame["ts"])
        # Both clocks: the client cuts its console by the wire's and
        # draws its strip by the machine's. Topics with no reading yet at
        # this moment are named, because silence about them would leave
        # their later value on screen.
        unread = [topic for topic in self._replay.topics if topic not in state]
        self._reply(request.asker, Topic.CURSOR, Kind.SNAPSHOT, {"ts": ts, "wire": wire, "unread": unread})

    async def _answer_window(self, request: Request) -> None:
        """Answer a history window: its records up to `limit`, else their density in `buckets` columns.

        `limit` is `buckets` unless said: more records than columns to draw them in is a density.
        """
        data = request.data
        if str(data.get("op", "")) != "window":
            raise QueryRejected(f"unknown op {data.get('op')!r}")
        span = self._history.span()
        first, last = _stretch(data, span)
        buckets = _size(data, "buckets", DEFAULT_BUCKETS)
        limit = _size(data, "limit", buckets)
        wanted = {str(name) for name in data.get("events", [])}
        # Copied here and decoded elsewhere. The copy has to happen where
        # the drain cannot interleave with it; the decode is a hundred
        # times the cost and is the part that would hold the loop.
        answer = await self._answer_off_loop(
            _window_payload,
            self._history.slice(first, last),
            span.as_dict(),
            first,
            last,
            buckets,
            limit,
            wanted,
        )
        self._reply(request.asker, Topic.TRACE, Kind.SNAPSHOT, answer, src=Src.TRACE)

    async def _answer_records(self, request: Request) -> None:
        """Answer a stretch as decoded records, oldest first; only their count when more than `limit`."""
        first, last = _stretch(request.data, self._history.span())
        limit = _size(request.data, "limit", DEFAULT_BUCKETS)
        names = trace.image_names(self.store.topology)
        answer = await self._answer_off_loop(
            _records_payload, self._history.slice(first, last), first, last, limit, names
        )
        self._reply(request.asker, Topic.RECORDS, Kind.SNAPSHOT, answer, src=Src.TRACE)

    async def _flush_loop(self) -> None:
        while True:
            await asyncio.sleep(FLUSH_INTERVAL_SECONDS)
            if self._recorder is not None:
                # Ahead of the connection check: recording with nobody
                # watching is the ordinary case.
                self._recorder.flush()
            self._deliver()

    def _deliver(self) -> None:
        """Queue for every page what was said since the last flush, waiting for none: one that has stopped reading is
        cut off. A page that joins is given what is kept, not what went by before it."""
        frames = self.store.drain()
        broadcast = encode(frames) if frames and self._pages else None
        for connection, page in tuple(self._pages.items()):
            payload = encode(interleaved(frames, page.answers)) if page.answers else broadcast
            page.answers.clear()
            if payload is None:
                continue
            try:
                page.outbox.put_nowait(payload)
            except asyncio.QueueFull:
                del self._pages[connection]
                connection.transport.abort()


def _stretch(data: dict, span: history.Span) -> tuple[int, int]:
    """The stretch a question is about, all that is held unless it says."""
    try:
        first, last = int(data.get("from", span.first)), int(data.get("to", span.last))
    except (TypeError, ValueError):
        raise QueryRejected("window bounds must be integers") from None
    if last < first:
        raise QueryRejected("window ends before it starts")
    return first, last


def _size(data: dict, name: str, default: int) -> int:
    """How long an answer may be. Refused rather than clamped: the arrays are as long as this number, and a
    caller that asked for a million has misunderstood something worth telling it about."""
    try:
        size = int(data.get(name, default))
    except (TypeError, ValueError):
        raise QueryRejected(f"{name} must be an integer") from None
    if not 1 <= size <= MAX_BUCKETS:
        raise QueryRejected(f"{name} must be 1..{MAX_BUCKETS}")
    return size


def _records_payload(packed: bytes, first: int, last: int, limit: int, names: trace.Names) -> dict:
    """Decode copied records, or only count more than `limit`."""
    count = len(packed) // trace.REC_SIZE
    payload = {"window": {"from": first, "to": last, "n": count}}
    if count <= limit:
        payload["records"] = [trace.decode(record, names) for record in trace.unpack_all(packed)]
    return payload


def _window_payload(
    packed: bytes,
    span: dict,
    first: int,
    last: int,
    buckets: int,
    limit: int,
    wanted: set[str],
) -> dict:
    """Turn copied records into a window answer: the records as `cols` when there are at most `limit`, else a
    per-event density `hist` over the whole window."""
    count, hist, cols = trace.window(packed, first, last, buckets, limit, wanted)
    payload = {"window": {"from": first, "to": last, "n": count}, "span": span}
    if cols is None:
        payload["hist"] = hist
    else:
        payload["cols"] = cols
    return payload


def _cancel_on_signals(task: asyncio.Task) -> None:
    """Ctrl-C and a supervisor's SIGTERM walk one teardown, or QEMU outlives
    the bridge with a gigabyte of tmpfs pinned. A loop handler for SIGINT
    too: Python raises KeyboardInterrupt only over the default disposition,
    and a bridge started from a non-interactive shell inherits it ignored."""
    loop = asyncio.get_running_loop()
    for signum in (signal.SIGINT, signal.SIGTERM):
        loop.add_signal_handler(signum, task.cancel)


def _recorder(record: Path, target: Target | None) -> recording.Recorder:
    return recording.Recorder(
        record,
        {
            "demo": target.demo if target else None,
            "variant": target.variant if target else None,
            "board": hardware.DEFAULT_BOARD,
        },
    )


@contextlib.asynccontextmanager
async def _opened(bridge: Bridge) -> AsyncIterator[Bridge]:
    """A bridge that knows this build before a client can ask, and is closed however its holder ends."""
    _cancel_on_signals(asyncio.current_task())
    try:
        bridge.store.adopt_topology(initial_topology())
        yield bridge
    finally:
        await bridge.close()


def _live(
    surfaces: Surfaces, recorder: recording.Recorder | None, trace_history: int = history.DEFAULT_CAPACITY
) -> contextlib.AbstractAsyncContextManager[Bridge]:
    """A bridge with surfaces for a machine to run on."""
    return _opened(Bridge(
        ui_root=config.WORKBENCH_UI_DIR, surfaces=surfaces, trace_history=trace_history, recorder=recorder
    ))


@contextlib.asynccontextmanager
async def _replaying(loaded: recording.Recording) -> AsyncIterator[Bridge]:
    """A bridge on a recorded run. No surfaces: a replay that needed QEMU would not be a thing you could send somebody."""
    async with _opened(Bridge(ui_root=config.WORKBENCH_UI_DIR)) as bridge:
        bridge.load_replay(loaded)
        yield bridge


async def _serve_forever(
    *,
    host: str,
    port: int,
    target: Target | None,
    trace_history: int,
    record: Path | None,
) -> None:
    with open_surfaces() as surfaces:
        recorder = None
        if record is not None:
            try:
                recorder = _recorder(record, target)
            except OSError as error:
                # Including a directory that already holds one: somebody's
                # evidence is not something to open with "w".
                raise SystemExit(f"[workbench] {error}") from error
            print(f"[workbench] recording to {recorder.directory}")
        async with _live(surfaces, recorder, trace_history) as bridge:
            await bridge.open(host, port)
            print(f"[workbench] serving http://{host}:{bridge.port}/ (WebSocket on {WS_PATH})")
            if target is not None:
                bridge.spawn(bridge.session.select(target))
            await asyncio.Future()


# How often the measurement looks to see whether the machine has ended
# its own run. Matched to the flush loop: a finer look would learn
# nothing sooner, since the phase it reads changes on that same loop.
_MEASURE_POLL_SECONDS = FLUSH_INTERVAL_SECONDS


async def _until_gone(session: Session, seconds: float) -> None:
    """Wait for the machine to end its run, or for its time to be up.

    Bounded by the demo's own declared timeout rather than a number
    here, so a demo that runs until it is stopped and one that finishes
    are both measured for exactly as long as the demo says it takes.
    """
    deadline = time.monotonic() + seconds
    while session.state.phase is Phase.RUNNING and time.monotonic() < deadline:
        await asyncio.sleep(_MEASURE_POLL_SECONDS)


async def _measure_forever(*, target: Target, record: Path, runs: int) -> None:
    """Run one demo `runs` times through one bridge's selects, recording each run, then stop.

    Exits when a run does not start, or when its recording ended early: that recording is all this is for.
    """
    with open_surfaces() as surfaces:
        recorder = _recorder(record, target)
        async with _live(surfaces, recorder) as bridge:
            bridge.watch_machine()
            for number in range(1, runs + 1):
                await bridge.session.select(target)
                if bridge.session.state.phase is not Phase.RUNNING:
                    raise SystemExit(f"[measure] run {number} did not start")
                scenario = bridge.session.scenario
                print(f"[measure] run {number}/{runs}: {target.demo}")
                await _until_gone(bridge.session, scenario.timeout_seconds if scenario else 30.0)
                if recorder.failure:
                    break
        if recorder.failure:
            raise SystemExit(f"[measure] recording: {recorder.failure}")


def measure(*, target: Target, record: Path, runs: int) -> int:
    """Record `runs` runs of one demo, for a report to read afterwards."""
    try:
        asyncio.run(_measure_forever(target=target, record=record, runs=runs))
    except (KeyboardInterrupt, asyncio.CancelledError):
        # The runs already written are still evidence; the report says
        # how many it found rather than assuming it got what it asked for.
        pass
    except OSError as error:
        raise SystemExit(f"[measure] {error}") from error
    return 0


# Who a bridge was opened for: handed its address, it answers with a process's exit code.
Visitor = Callable[[str], int]


async def _visited(bridge: Bridge, visitor: Visitor) -> int:
    host = "127.0.0.1"
    await bridge.open(host, 0)
    return await asyncio.to_thread(visitor, f"http://{host}:{bridge.port}/")


async def _visit(record: Path, live: Visitor, replay: Visitor) -> int:
    with open_surfaces() as surfaces:
        async with _live(surfaces, _recorder(record, None)) as bridge:
            code = await _visited(bridge, live)
    if code:
        return code
    async with _replaying(recording.load(record)) as bridge:
        return await _visited(bridge, replay)


def visit(*, record: Path, live: Visitor, replay: Visitor) -> int:
    """Open a live bridge to one visitor, then what was recorded of its visit to the next; the first failure ends it."""
    try:
        return asyncio.run(_visit(record, live, replay))
    except (KeyboardInterrupt, asyncio.CancelledError):
        return 130


async def _replay_forever(*, host: str, port: int, directory: Path) -> None:
    try:
        loaded = recording.load(directory)
    except (recording.Unreadable, OSError) as error:
        raise SystemExit(f"[workbench] {error}") from error
    async with _replaying(loaded) as bridge:
        await bridge.open(host, port)
        meta = loaded.meta
        # Say whether the run ended: a truncated recording answers like a whole one
        # up to where it stops, and its end would otherwise read as the run's.
        ending = "" if meta.get("complete") else " — INCOMPLETE, the run was killed"
        print(
            f"[workbench] replaying {loaded.directory} — "
            f"{meta.get('demo') or 'unknown demo'}, "
            f"{len(loaded.frames)} frames, {len(loaded.records)} records, "
            f"recorded {meta.get('started', '?')}{ending}"
        )
        print(f"[workbench] serving http://{host}:{bridge.port}/ (WebSocket on {WS_PATH})")
        await asyncio.Future()


def replay(*, host: str, port: int, directory: Path) -> int:
    try:
        asyncio.run(_replay_forever(host=host, port=port, directory=directory))
    except (KeyboardInterrupt, asyncio.CancelledError):
        pass
    except OSError as error:
        print(f"nova workbench: cannot serve on {host}:{port}: {error}", file=sys.stderr)
        return 2
    return 0


def serve(
    *,
    host: str,
    port: int,
    target: Target | None,
    trace_history: int,
    record: Path | None,
) -> int:
    try:
        asyncio.run(
            _serve_forever(host=host, port=port, target=target, trace_history=trace_history, record=record)
        )
    except (KeyboardInterrupt, asyncio.CancelledError):
        pass  # Ctrl-C and SIGTERM both unwound through the finally
    except OSError as error:
        # The bind is the only OS surface before the loop settles; a
        # taken port deserves one line, not a traceback.
        print(f"nova workbench: cannot serve on {host}:{port}: {error}", file=sys.stderr)
        return 2
    return 0
