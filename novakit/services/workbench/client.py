"""A running machine from a terminal: its trace, and one command into its ring.

The trace is a bridge's where one runs the machine, so a terminal and the browser cannot disagree about one run.
"""

from __future__ import annotations

import itertools
import json
import sys
import time

from ...machine import commands, hardware, trace
from ...machine.regions import LayoutMismatch, NotYet
from .. import steps, surfaces
from .protocol import MAX_BUCKETS, PROTOCOL_VERSION, Kind, LifeEvent, Topic

# Rounds of narrowing before giving up. The ratio below converges in one
# or two; the rest is headroom for a stretch whose density is wildly
# uneven, and running out is reported rather than answered with a guess.
_NARROW_TRIES = 6

# How long a terminal that does not follow waits for a run's first record, and any terminal for an answer.
_FIRST_SECONDS = 3.0
_ANSWER_SECONDS = 15.0


def show(limit: int, follow: bool, since: float) -> int:
    """Print the newest trace records, a bridge's where one has the machine and the rings' own where none does.

    Returns the exit status.
    """
    run = surfaces.to_read()
    if run is None:
        _say("trace", "no workbench session is running (nova workbench serve ...)")
        return 1
    if (port := run.port) is not None:
        return _tail(port, since, limit, follow)
    if follow:  # the rings have no history to seek in and no notification to wait on
        _say("trace", "--follow needs a bridge running the machine; showing the rings once")
    try:
        trace.report(run.shm_path, hardware.platform(), limit)
    except (OSError, NotYet, LayoutMismatch) as error:
        _say("trace", str(error))
        return 1
    return 0


def issue(op: str, wait: float) -> int:
    """Put one command into a running machine's ring and print its verdict, whose own code is the exit status."""
    run = surfaces.to_drive()
    if run is None:
        _say("command", "no machine that takes commands from here is running (nova demo run ...); "
                        "a bridge's is driven from its page")
        return 1
    machine = steps.Machine(run)
    try:
        answer, said = steps.carry_out(machine, op, wait, time.sleep)
    finally:
        machine.close()
    code = commands.RESULTS.get(answer, 1)
    print(f"[command] {said}", file=sys.stderr if code else sys.stdout)
    return code


def _say(scope: str, message: str) -> None:
    print(f"[workbench] {scope}: {message}", file=sys.stderr)


def _tail(port: int, seconds: float, limit: int, forever: bool) -> int:
    """Print the newest `seconds` of a running bridge's trace history, following it when `forever`.

    A window that stays too dense to list is reported rather than printed as nothing. Returns the exit status.
    """
    try:
        from websockets.exceptions import ConnectionClosed  # noqa: TID251
        from websockets.sync.client import connect  # noqa: TID251
    except ImportError:
        _say("trace", "the pinned websockets package is missing")
        return 1

    try:
        socket = connect(f"ws://127.0.0.1:{port}/ws", max_size=None)
    except OSError as error:
        _say("trace", f"no bridge on port {port}: {error}")
        return 1
    try:
        with socket:
            feed = _Feed(socket)
            run, newest = None, 0  # the run printed last and its last timestamp, so following never repeats one
            base = None  # the first stamp printed of it, which all its times count from
            while feed.wait_past(run, newest, None if forever else _FIRST_SECONDS):
                now, span = feed.run, feed.span
                freq = span.get("freq_hz", 0)
                if now == run:
                    first = newest + 1
                else:
                    first = max(span["from"], span["to"] - int(seconds * freq)) if freq else span["from"]
                try:
                    records = _narrow(feed, first, span["to"], limit)
                except _Moved:
                    continue
                if now != run:
                    base = None
                run, newest = now, span["to"]
                if records:
                    base = records[0]["ts"] if base is None else base
                    trace.print_records(records, freq, limit, base=base)
                if not forever:
                    return 0
            _say("trace", "nothing recorded yet")
            return 1
    except KeyboardInterrupt:
        return 0
    except (OSError, ConnectionClosed) as error:
        if forever:  # losing the bridge is how a follow ends
            return 0
        _say("trace", f"the bridge went away: {error}")
        return 1
    except RuntimeError as error:
        _say("trace", str(error))
        return 1


class _Moved(Exception):
    """The run changed while its bridge was answering: nothing failed, and there is another stretch to look at."""


class _Feed:
    """One connection to a bridge and what it last said of its run, noted whichever frame was being waited for."""

    def __init__(self, socket):
        self._socket = socket
        self._ids = itertools.count(1)
        self.run: int | None = None
        self.span: dict | None = None
        self.ceiling = MAX_BUCKETS

    def _receive(self, end: float | None) -> list[dict] | None:
        """The next batch of frames, or None when `end` came first.

        Raises `RuntimeError` for a bridge of another version, whose frames would read as ones holding nothing.
        """
        left = None if end is None else max(0.0, end - time.monotonic())
        try:
            frames = json.loads(self._socket.recv(timeout=left))
        except TimeoutError:
            return None
        for frame in frames:
            if frame.get("v") != PROTOCOL_VERSION:
                raise RuntimeError(f"the bridge speaks protocol {frame.get('v')}, and this reads {PROTOCOL_VERSION}")
            self._note(frame["topic"], frame["kind"], frame["data"])
        return frames

    def _note(self, topic: str, kind: str, data: dict) -> None:
        if topic == Topic.TOPO:
            self.ceiling = (data.get("limits") or {}).get("buckets", self.ceiling)
        session = data.get("session") if topic == Topic.TOPO else data if topic == Topic.SESSION else None
        if session and session["run_id"] != self.run:
            self.run, self.span = session["run_id"], None
        if topic == Topic.TRACE and kind == Kind.EVENT and (data.get("span") or {}).get("n"):
            self.span = data["span"]

    def wait_past(self, run: int | None, newest: int, seconds: float | None) -> bool:
        """Wait for a record of a run other than `run`, or of it after `newest`; False once `seconds` have gone."""
        end = None if seconds is None else time.monotonic() + seconds
        while self.span is None or (self.run == run and self.span["to"] <= newest):
            if self._receive(end) is None:
                return False
        return True

    def records(self, first: int, last: int) -> tuple[list[dict], int]:
        """Ask for one stretch, decoded: `(records, 0)`, or `([], count)` when it is too dense to list.

        Raises `RuntimeError` when the bridge rejects the query or never answers it, and `_Moved` when the run asked
        of had changed by then: dropped, or answered for the next one, whose stamps mean other instants.
        """
        request_id, run = str(next(self._ids)), self.run
        self._socket.send(json.dumps({
            "topic": "records",
            "data": {"from": first, "to": last, "limit": self.ceiling},
            "request_id": request_id,
        }))
        end = time.monotonic() + _ANSWER_SECONDS
        while (frames := self._receive(end)) is not None:
            for frame in frames:
                if frame.get("reply_to") != request_id:
                    continue
                data = frame["data"]
                if data.get("event") == LifeEvent.QUERY_CANCELLED or self.run != run:
                    raise _Moved
                if data.get("event") == LifeEvent.UPLINK_REJECTED:
                    raise RuntimeError(data["reason"])
                return (data["records"], 0) if "records" in data else ([], data["window"]["n"])
        raise RuntimeError("the bridge did not answer")


def _narrow(feed: _Feed, first: int, last: int, limit: int) -> list[dict]:
    """Return the newest records in `first..last`, narrowing toward the newest end until they can be listed.

    Each round scales the stretch by the bridge's ceiling / density; after `_NARROW_TRIES` it reports and returns `[]`.
    """
    for _ in range(_NARROW_TRIES):
        records, dense = feed.records(first, last)
        if not dense:
            return records[-limit:] if limit else records
        # From the newest end: a terminal reads the end of a run.
        first = max(first, last - max(1, (last - first) * feed.ceiling // dense))
    _say("trace", "that stretch stays too dense to list; narrow it with --since")
    return []
