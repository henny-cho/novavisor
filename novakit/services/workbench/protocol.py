"""The wire contract: one envelope shape, one serializer, one time axis.

Every WebSocket message is a JSON array of envelopes and `encode` is the only serializer. Timestamps
are session-monotonic nanoseconds from bridge start.
"""

from __future__ import annotations

import ipaddress
import json
import math
import re
import time
from collections.abc import Callable, Iterable
from dataclasses import dataclass
from enum import StrEnum
from urllib.parse import urlsplit

from ...machine.regions import Refused

PROTOCOL_VERSION = 13
REQUEST_ID = re.compile(r"[A-Za-z0-9._:-]{1,64}\Z")

# A limit on a request field is part of the contract, not an
# implementation detail of whoever enforces it: it lives here and rides
# the topology, so clients ask within it instead of carrying a copy.
MAX_BUCKETS = 8192  # columns one window answer may hold
MAX_STEPS = 5000  # instructions one step request may advance, ~700us each
MAX_REPEATS = 1000  # stops one run request may take
MAX_PERIOD = 10  # seconds one may wait between them


class Topic(StrEnum):
    # downlink
    TOPO = "topo"
    SESSION = "session"
    CONSOLE = "console"
    EV = "ev"
    LIFE = "life"
    VERIFY = "verify"
    SYSREG = "sysreg"
    TRACE = "trace"
    # uplink
    UART = "uart"
    TARGET = "target"
    # The counterpart of `target`: point the session at nothing, ending the
    # run without selecting another.
    STOP = "stop"
    # The machine's stop and its advance.
    HALT = "halt"
    # Where in the run the reader is looking. Only a replay can answer
    # it: a live machine's "now" is the only point it has.
    CURSOR = "cursor"
    CMD = "cmd"
    PROBE = "probe"
    RECORDS = "records"


# What a bridge says of itself: handed to a joiner whole, never kept as a reading, never taken from a recording.
OWN = frozenset({Topic.TOPO, Topic.SESSION})

# Events kept for a page that joins late, per stream, so a busy one cannot push out a quiet one. The newest
# trace summary names the span a page may ask for; the records themselves are in the history.
LOGS = {Topic.CONSOLE: 2000, Topic.EV: 500, Topic.LIFE: 500, Topic.VERIFY: 500, Topic.TRACE: 1}


class Kind(StrEnum):
    SNAPSHOT = "snapshot"
    EVENT = "event"


class Phase(StrEnum):
    """What the session is doing. Exactly one holds at a time, and only the session changes it."""

    IDLE = "idle"
    BUILDING = "building"
    RUNNING = "running"
    VERIFYING = "verifying"
    EXITED = "exited"
    FAILED = "failed"
    # A run being read back from disk. Distinct from every phase above because the machine is not merely stopped,
    # it is absent: a command that pretended otherwise would be a control that quietly does nothing.
    REPLAY = "replay"


class LifeEvent(StrEnum):
    """Something that happened within a phase; the session's phase is unchanged by it."""

    # said by the firmware's console
    BOOTED = "booted"
    DEMO_EXIT = "demo-exit"
    PANIC = "panic"
    HALTED = "halted"
    # the session and its verify run
    VERIFY_PASS = "verify-pass"
    VERIFY_FAIL = "verify-fail"
    STOP_FAILED = "stop-failed"
    RUN_SEALED = "run-sealed"
    # the H layer holding the machine
    ARMED = "armed"
    WAITING = "waiting"
    STOPPED = "stopped"
    PAUSED = "paused"
    RESUMED = "resumed"
    STEPPED = "stepped"
    # the layers that read it
    TRACE = "trace"
    SNAPSHOT_UNAVAILABLE = "snapshot-unavailable"
    # the bridge itself
    TASK_FAILED = "task-failed"
    RECORDING_FAILED = "recording-failed"
    FRAMES_DROPPED = "frames-dropped"
    # the end of one request, addressed by `reply_to`
    UPLINK_REJECTED = "uplink-rejected"
    QUERY_CANCELLED = "query-cancelled"


REFUSALS = frozenset({LifeEvent.UPLINK_REJECTED, LifeEvent.QUERY_CANCELLED})
# What the bridge lost for good: true of every machine it launches after.
LASTING = frozenset({LifeEvent.TASK_FAILED, LifeEvent.RECORDING_FAILED})


class Src(StrEnum):
    SERIAL = "serial"
    BRIDGE = "bridge"
    SNAP = "S"
    TRACE = "T"
    HALT = "H"


class Clock:
    """Session-monotonic nanoseconds; injectable for tests."""

    def __init__(self, monotonic_ns: Callable[[], int] = time.monotonic_ns):
        self._monotonic_ns = monotonic_ns
        self._anchor = monotonic_ns()

    def now(self) -> int:
        return self._monotonic_ns() - self._anchor


class Envelopes:
    """Envelope factory owning the sequence every client counts by."""

    def __init__(self, clock: Clock):
        self._clock = clock
        self._seq = 0

    def make(
        self,
        topic: Topic | str,
        kind: Kind | str,
        data: dict,
        *,
        src: Src | str = Src.BRIDGE,
        ts: int | None = None,
    ) -> dict:
        """The next frame of the broadcast. `ts` is given only for a past moment, as a replayed frame's."""
        self._seq += 1
        return self._envelope({"seq": self._seq}, topic, kind, data, src, ts)

    @property
    def seq(self) -> int:
        """The number of the newest broadcast."""
        return self._seq

    def answer(self, request_id: str, topic: Topic | str, kind: Kind | str, data: dict, *, src: Src | str = Src.BRIDGE,
               ts: int | None = None) -> dict:
        """A frame for the page that made the request it names. It takes no number: nobody else is sent it."""
        return self._envelope({"reply_to": request_id}, topic, kind, data, src, ts)

    def private(self, topic: Topic, kind: Kind, data: dict) -> dict:
        """A frame for one socket: it takes no number, so nobody else sees a hole where it went.

        `as_of` is the newest broadcast it already accounts for.
        """
        return self._envelope({"as_of": self._seq}, topic, kind, data, Src.BRIDGE, None)

    def _envelope(self, order: dict, topic, kind, data: dict, src, ts: int | None) -> dict:
        # Fields take a string as readily as their enum: manifest topics and a replay's
        # `kind`/`src` may lie outside this build's enums; coercing them would raise.
        return {
            "v": PROTOCOL_VERSION,
            **order,
            "topic": topic.value if isinstance(topic, Topic) else topic,
            "kind": kind.value if isinstance(kind, Kind) else kind,
            "ts": self._clock.now() if ts is None else ts,
            "src": src.value if isinstance(src, Src) else src,
            "data": data,
        }


def encode(frames: Iterable[dict]) -> str:
    return json.dumps(list(frames), separators=(",", ":"), ensure_ascii=False)


def _is_loopback(name: str | None) -> bool:
    try:
        return name == "localhost" or ipaddress.ip_address(name).is_loopback
    except ValueError:
        return False


def may_connect(origin: str | None, host: str | None, bound: str) -> bool:
    """Whether a socket request comes from the page this bridge serves, or from a client that is no page.

    A browser names its page's origin on every WebSocket. A bridge bound to loopback also refuses any other name for
    itself, which is what a rebound DNS name arrives under.
    """
    if origin is None:
        return True
    try:
        page = urlsplit(origin)
    except ValueError:
        return False
    return page.netloc == host and (not _is_loopback(bound) or _is_loopback(page.hostname))


@dataclass(frozen=True)
class Asker:
    """Who one answer is for: a connection, and the name it gave its request."""

    connection: object
    request_id: str


class ProtocolError(ValueError):
    """The request has no safe identity to answer and closes its socket."""


class UplinkError(ValueError):
    """An identified client fault that can be answered on the wire."""

    def __init__(self, message: str, request_id: str):
        super().__init__(message)
        self.request_id = request_id


@dataclass(frozen=True)
class Uplink:
    topic: Topic
    data: dict
    request_id: str


def parse_uplink(text: str, accepted: frozenset[Topic]) -> Uplink:
    """Parse one client message against the caller's accepted topics.

    Raises `ProtocolError` for malformed JSON or no usable `request_id` (the socket closes), otherwise
    `UplinkError`, answered on the wire.
    """
    try:
        payload = json.loads(text)
        json.dumps(payload, ensure_ascii=False).encode()  # an escaped half of a surrogate pair parses, yet has no UTF-8
    except (ValueError, TypeError, RecursionError) as error:
        raise ProtocolError(f"malformed JSON: {error}") from error
    if not isinstance(payload, dict):
        raise ProtocolError("uplink must be a JSON object")
    request_id = payload.get("request_id")
    if not isinstance(request_id, str) or REQUEST_ID.fullmatch(request_id) is None:
        raise ProtocolError("request_id must match [A-Za-z0-9._:-]{1,64}")
    topic = payload.get("topic")
    values = {candidate.value: candidate for candidate in accepted}
    if not isinstance(topic, str) or topic not in values:
        raise UplinkError(f"unknown uplink topic: {topic!r}", request_id)
    data = payload.get("data", {})
    if not isinstance(data, dict):
        raise UplinkError("uplink data must be a JSON object", request_id)
    return Uplink(values[topic], data, request_id)


def number(data: dict, name: str, default: float | None = None, lo: float = -math.inf, hi: float = math.inf,
           *, whole: bool = True) -> int | float:
    """A number out of a request, or `default` where it holds none. Refused rather than rounded or clamped: a caller
    that asked for a million has misunderstood something worth telling it about."""
    value = data.get(name, default)
    if type(value) not in ((int,) if whole else (int, float)):  # a bool is an int to isinstance
        raise Refused(f"{name} must be a {'whole ' if whole else ''}number, not {value!r}")
    if not lo <= value <= hi:
        raise Refused(f"{name} must be {lo}..{hi}, not {value}")
    return value


def names(data: dict, name: str) -> list[str]:
    """A list of names out of a request, empty where it holds none."""
    value = data.get(name, [])
    if not isinstance(value, list) or not all(isinstance(item, str) for item in value):
        raise Refused(f"{name} must be a list of names, not {value!r}")
    return value


def decode_bytes(value: str) -> bytes:
    """Uplink `uart` payloads carry text; control characters arrive as
    their code points (Ctrl-T is "\\u0014"), so UTF-8 is the inverse."""
    return value.encode("utf-8")
