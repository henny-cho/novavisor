"""The wire contract: one envelope shape, one serializer, one time axis.

Every WebSocket message is a JSON array of envelopes and `encode` is the only serializer. Timestamps
are session-monotonic nanoseconds from bridge start.
"""

from __future__ import annotations

import ipaddress
import json
import re
import time
from collections.abc import Callable, Iterable
from dataclasses import dataclass
from enum import StrEnum
from urllib.parse import urlsplit

# 3: every uplink carries a request identity, and replies reflect it so
#    readers sharing the broadcast never consume one another's answers.
PROTOCOL_VERSION = 3
REQUEST_ID = re.compile(r"[A-Za-z0-9._:-]{1,64}\Z")

# A limit on a request field is part of the contract, not an
# implementation detail of whoever enforces it: it lives here and rides
# the topology, so clients ask within it instead of carrying a copy.
MAX_BUCKETS = 8192  # columns one window answer may hold
MAX_STEPS = 5000  # instructions one step request may advance, ~700us each


class Topic(StrEnum):
    # downlink
    TOPO = "topo"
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
    # The machine's stop and its advance, named for what it owns: the halt
    # controller holds the stop, not QMP.
    HALT = "halt"
    # Where in the run the reader is looking. Only a replay can answer
    # it: a live machine's "now" is the only point it has.
    CURSOR = "cursor"
    CMD = "cmd"
    PROBE = "probe"


class Kind(StrEnum):
    SNAPSHOT = "snapshot"
    EVENT = "event"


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
    """Envelope factory owning the connection-independent sequence."""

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
        reply_to: str | None = None,
    ) -> dict:
        # Fields take a string as readily as their enum: manifest topics and a replay's
        # `kind`/`src` may lie outside this build's enums; coercing them would raise.
        # `ts` is given only for a past moment (a replayed frame); `seq` never is, since
        # it orders this connection rather than the run.
        self._seq += 1
        frame = {
            "v": PROTOCOL_VERSION,
            "seq": self._seq,
            "topic": topic.value if isinstance(topic, Topic) else topic,
            "kind": kind.value if isinstance(kind, Kind) else kind,
            "ts": self._clock.now() if ts is None else ts,
            "src": src.value if isinstance(src, Src) else src,
            "data": data,
        }
        if reply_to is not None:
            frame["reply_to"] = reply_to
        return frame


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


def decode_bytes(value: str) -> bytes:
    """Uplink `uart` payloads carry text; control characters arrive as
    their code points (Ctrl-T is "\\u0014"), so UTF-8 is the inverse."""
    return value.encode("utf-8")
