"""Client end of the bridge socket: asks a running bridge for the history it holds.

Never reads the rings itself, so a terminal and the browser cannot disagree about one run.
"""

from __future__ import annotations

import json
import sys
import time
import uuid

from . import trace
from .protocol import MAX_BUCKETS

# Rounds of narrowing before giving up. The ratio below converges in one
# or two; the rest is headroom for a stretch whose density is wildly
# uneven, and running out is reported rather than answered with a guess.
_NARROW_TRIES = 6


class _RequestIds:
    def __init__(self):
        self._prefix = f"cli:{uuid.uuid4().hex[:16]}"
        self._next = 0

    def make(self) -> str:
        self._next += 1
        return f"{self._prefix}:{self._next}"


def tail(port: int, seconds: float, limit: int, forever: bool) -> int:
    """Print the newest `seconds` of a running bridge's trace history, following it when `forever`.

    A window that stays too dense to list is reported rather than printed as nothing. Returns the exit status.
    """
    try:
        from websockets.sync.client import connect  # noqa: TID251
    except ImportError:
        print("[workbench] trace: the pinned websockets package is missing", file=sys.stderr)
        return 1

    newest = 0  # the last timestamp printed, so following never repeats one
    try:
        socket = connect(f"ws://127.0.0.1:{port}/ws", max_size=None)
    except OSError as error:
        # Never reaching the bridge is a failure; losing it partway
        # through a follow is how a follow ends. One `except` around
        # both would have called the first of those a success.
        print(f"[workbench] trace: no bridge on port {port}: {error}", file=sys.stderr)
        return 1
    try:
        with socket:
            ids = _RequestIds()
            while True:
                span, freq, ceiling = _ask(socket)
                if span is None:
                    print("[workbench] trace: nothing recorded yet", file=sys.stderr)
                    return 1
                # From where the last line left off, or a stretch back.
                back = int(seconds * freq) if freq else span["to"] - span["from"]
                first = newest + 1 if newest else max(span["from"], span["to"] - back)
                if first <= span["to"]:
                    records = _narrow(socket, first, span["to"], limit, ceiling, ids)
                    if records:
                        newest = records[-1].ts
                        trace.print_records(records, freq, limit)
                if not forever:
                    return 0
    except (KeyboardInterrupt, ConnectionError, OSError):
        return 0
    except Exception as error:  # a bridge that went away mid-question
        print(f"[workbench] trace: {error}", file=sys.stderr)
        return 1


def _frames(socket, seconds: float = 15.0):
    """Envelopes off the socket until the deadline. The bridge batches,
    so one receive is a list of them."""
    end = time.monotonic() + seconds
    while True:
        left = end - time.monotonic()
        if left <= 0:
            return
        try:
            payload = socket.recv(timeout=left)
        except TimeoutError:
            return
        yield from json.loads(payload)


def _ask(socket, seconds: float = 3.0):
    """Return the bridge's newest trace span, its tick frequency and its bucket ceiling.

    The newest span, not the first: the connect backlog's first summary describes a one-record history.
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
    socket, first: int, last: int, limit: int, ceiling: int, ids: _RequestIds
) -> list[trace.Record]:
    """Return the newest records in `first..last`, narrowing toward the newest end until they can be listed.

    Each round scales the stretch by `ceiling` / density; after `_NARROW_TRIES` it reports and returns `[]`.
    """
    for _ in range(_NARROW_TRIES):
        records, dense = _window(socket, first, last, ceiling, ids)
        if not dense:
            return records[-limit:] if limit else records
        # From the newest end: a terminal reads the end of a run.
        first = max(first, last - max(1, (last - first) * ceiling // dense))
    print(
        "[workbench] that stretch stays too dense to list; narrow it with --since",
        file=sys.stderr,
    )
    return []


def _window(
    socket, first: int, last: int, buckets: int, ids: _RequestIds
) -> tuple[list[trace.Record], int]:
    """Ask for one window: `(records, 0)`, or `([], count)` when it is too dense to list.

    Raises `RuntimeError` when the bridge rejects or cancels the query.
    """
    request_id = ids.make()
    socket.send(json.dumps({
        "topic": "trace",
        "data": {"op": "window", "from": first, "to": last, "buckets": buckets},
        "request_id": request_id,
    }))
    for frame in _frames(socket):
        if frame.get("reply_to") != request_id:
            continue
        if (
            frame.get("topic") == "life"
            and frame.get("data", {}).get("phase") in ("uplink-rejected", "query-cancelled")
        ):
            raise RuntimeError(frame["data"].get("reason", "query failed"))
        if frame.get("topic") != "trace" or frame.get("kind") != "snapshot":
            continue
        data = frame["data"]
        cols = data.get("cols")
        if cols is None:
            return [], data["window"]["n"]
        base = data["window"]["from"]
        return [
            trace.Record(base + cols["ts"][index], cols["code"][index], cols["cpu"][index],
                   cols["a"][index], cols["b"][index], cols["c"][index])
            for index in range(len(cols["ts"]))
        ], 0
    return [], 0
