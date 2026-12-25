"""A running machine from a terminal: its trace, and one command into its ring.

The trace is a bridge's where one runs, so a terminal and the browser cannot disagree about one run.
"""

from __future__ import annotations

import itertools
import json
import sys
import time
from collections.abc import Iterator

from ...machine import commands, hardware, trace
from .. import cmake, steps, surfaces
from .protocol import MAX_BUCKETS, PROTOCOL_VERSION, REFUSALS

# Rounds of narrowing before giving up. The ratio below converges in one
# or two; the rest is headroom for a stretch whose density is wildly
# uneven, and running out is reported rather than answered with a guess.
_NARROW_TRIES = 6


def show(limit: int, follow: bool, since: float) -> int:
    """Print the newest trace records, a bridge's where one runs and the rings' own where none does.

    Returns the exit status.
    """
    bridge = surfaces.bridged()
    if bridge is not None:
        return _tail(int(bridge.port_path.read_text()), since, limit, follow)
    run = surfaces.machine()
    if run is None:
        _say("trace", "no workbench session is running (nova workbench serve ...)")
        return 1
    if follow:  # the rings have no history to seek in and no notification to wait on
        _say("trace", "--follow needs a running bridge; showing the rings once")
    board = hardware.platform()
    return trace.report(
        run.shm_path,
        board["NOVA_BOARD_PHYS_RAM_BASE"],
        board["NOVA_BOARD_TRACE_PA"],
        board["NOVA_BOARD_TRACE_SIZE"],
        limit,
    )


def issue(op: str, wait: float) -> int:
    """Put one command into a running machine's ring and print its verdict, whose own code is the exit status.

    A bridge holds the ring's one write cursor, so none may be running.
    """
    if surfaces.bridged() is not None:
        _say("command", "a bridge is running and holds the ring's write cursor; "
                        "drive it from the workbench UI instead")
        return 1
    run = surfaces.machine()
    if run is None:
        _say("command", "no machine is running (nova demo run ...)")
        return 1
    machine = steps.Machine(cmake.default_image(), run.shm_path)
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
        from websockets.sync.client import connect  # noqa: TID251
    except ImportError:
        _say("trace", "the pinned websockets package is missing")
        return 1

    newest = 0  # the last timestamp printed, so following never repeats one
    try:
        socket = connect(f"ws://127.0.0.1:{port}/ws", max_size=None)
    except OSError as error:
        # Never reaching the bridge is a failure; losing it partway
        # through a follow is how a follow ends. One `except` around
        # both would have called the first of those a success.
        _say("trace", f"no bridge on port {port}: {error}")
        return 1
    try:
        with socket:
            ids = itertools.count(1)
            while True:
                span, freq, ceiling = _ask(socket)
                if span is None:
                    _say("trace", "nothing recorded yet")
                    return 1
                # From where the last line left off, or a stretch back.
                back = int(seconds * freq) if freq else span["to"] - span["from"]
                first = newest + 1 if newest else max(span["from"], span["to"] - back)
                if first <= span["to"]:
                    records = _narrow(socket, first, span["to"], limit, ceiling, ids)
                    if records:
                        newest = records[-1]["ts"]
                        trace.print_records(records, freq, limit)
                if not forever:
                    return 0
    except (KeyboardInterrupt, ConnectionError, OSError):
        return 0
    except Exception as error:  # a bridge that went away mid-question
        _say("trace", str(error))
        return 1


def _frames(socket, seconds: float = 15.0):
    """Envelopes off the socket until the deadline. The bridge batches, so one receive is a list of them.

    Raises `RuntimeError` for a bridge of another version, whose frames would read as ones holding nothing.
    """
    end = time.monotonic() + seconds
    while True:
        left = end - time.monotonic()
        if left <= 0:
            return
        try:
            payload = socket.recv(timeout=left)
        except TimeoutError:
            return
        for frame in json.loads(payload):
            if frame.get("v") != PROTOCOL_VERSION:
                raise RuntimeError(f"the bridge speaks protocol {frame.get('v')}, and this reads {PROTOCOL_VERSION}")
            yield frame


def _ask(socket, seconds: float = 3.0):
    """Return the bridge's newest trace span, its tick frequency and its bucket ceiling.

    The newest span, not the first: the bridge goes on draining while this listens.
    """
    latest, freq, ceiling = None, 0, MAX_BUCKETS
    for frame in _frames(socket, seconds):
        if frame.get("topic") == "topo":
            ceiling = (frame["data"].get("limits") or {}).get("buckets", ceiling)
            continue
        if frame.get("topic") != "trace" or frame.get("kind") != "event":
            continue
        span = frame["data"].get("span")
        if span and span.get("n") and (latest is None or span["to"] > latest["to"]):
            latest = span
            freq = span.get("freq_hz", freq)
    return latest, freq, ceiling


def _narrow(
    socket, first: int, last: int, limit: int, ceiling: int, ids: Iterator[int]
) -> list[dict]:
    """Return the newest records in `first..last`, narrowing toward the newest end until they can be listed.

    Each round scales the stretch by `ceiling` / density; after `_NARROW_TRIES` it reports and returns `[]`.
    """
    for _ in range(_NARROW_TRIES):
        records, dense = _records(socket, first, last, ceiling, ids)
        if not dense:
            return records[-limit:] if limit else records
        # From the newest end: a terminal reads the end of a run.
        first = max(first, last - max(1, (last - first) * ceiling // dense))
    _say("trace", "that stretch stays too dense to list; narrow it with --since")
    return []


def _records(
    socket, first: int, last: int, limit: int, ids: Iterator[int]
) -> tuple[list[dict], int]:
    """Ask for one stretch, decoded: `(records, 0)`, or `([], count)` when it is too dense to list.

    Raises `RuntimeError` when the bridge rejects or cancels the query.
    """
    request_id = str(next(ids))
    socket.send(json.dumps({
        "topic": "records",
        "data": {"from": first, "to": last, "limit": limit},
        "request_id": request_id,
    }))
    for frame in _frames(socket):
        if frame.get("reply_to") != request_id:
            continue
        if (
            frame.get("topic") == "life"
            and frame.get("data", {}).get("event") in REFUSALS
        ):
            raise RuntimeError(frame["data"].get("reason", "query failed"))
        if frame.get("topic") != "records":
            continue
        data = frame["data"]
        return (data["records"], 0) if "records" in data else ([], data["window"]["n"])
    return [], 0
