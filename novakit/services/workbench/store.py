"""Frame batching and late-joiner state, free of any socket.

Readings reach every client through `StateStore.publish` and the flush loop's one `FrameWindow` per
interval. A client may see a frame twice across connect replay and the next flush; `seq` dedupes it.
"""

from __future__ import annotations

from collections import deque
from operator import itemgetter

from .protocol import LASTING, LOGS, Envelopes, Kind, LifeEvent, Src, Topic


class FrameWindow:
    """Envelopes pending between two flushes, with a bounded footprint.

    On overflow the oldest console frames go first — they are the bulk
    and the least stateful — and one notice records how many were lost.
    """

    def __init__(self, max_frames: int = 4096):
        self._frames: deque[dict] = deque()
        self._max_frames = max_frames
        self.dropped = 0

    def add(self, frame: dict) -> None:
        self._frames.append(frame)
        if len(self._frames) <= self._max_frames:
            return
        for index, queued in enumerate(self._frames):
            if queued["topic"] == Topic.CONSOLE.value:
                del self._frames[index]
                break
        else:
            self._frames.popleft()
        self.dropped += 1

    def drain(self) -> list[dict]:
        frames = list(self._frames)
        self._frames.clear()
        return frames


class StateStore:
    def __init__(
        self,
        envelopes: Envelopes,
        window: FrameWindow | None = None,
        on_frame=None,
    ):
        self._envelopes = envelopes
        self.window = window if window is not None else FrameWindow()
        self._topology: dict = {}
        # What a page that joins late is told again: each topic's newest reading, and each stream's own log.
        self._latest: dict[str, dict] = {}
        self._logs = {topic: deque(maxlen=size) for topic, size in LOGS.items()}
        # An observer wanting every frame, the ones the window drops
        # included. A callable rather than a recorder, so this file
        # stays as free of the recording layer as it is of sockets.
        self._on_frame = on_frame

    def publish(
        self,
        topic: Topic | str,
        kind: Kind,
        data: dict,
        *,
        src: Src | str = Src.BRIDGE,
        ts: int | None = None,
        reply_to: str | None = None,
    ) -> dict:
        """Mint an envelope, hand it to the frame observer, and queue it for every client. `ts` dates an earlier frame."""
        frame = self._envelopes.make(topic, kind, data, src=src, ts=ts, reply_to=reply_to)
        self.window.add(frame)
        self._retain(frame)
        # Given the frame itself, whatever the window shed, and last: an observer that publishes takes a later number.
        if self._on_frame is not None:
            self._on_frame(frame)
        return frame

    def _retain(self, frame: dict) -> None:
        """Keep a frame for later joiners as its kind asks: a reading replaces the last one, an event joins its log."""
        if "reply_to" in frame or frame["topic"] == Topic.TOPO:
            return  # one page's answer, or the world, which a joiner is handed whole
        if frame["kind"] == Kind.SNAPSHOT:
            self._latest[frame["topic"]] = frame
        elif (log := self._logs.get(frame["topic"])) is not None:
            log.append(frame)

    def forget_run(self) -> None:
        """Let go of what was said of the last machine. The world stays: it is already the next one's."""
        self._latest.clear()
        for topic, log in self._logs.items():
            lasting = [frame for frame in log if frame["data"].get("event") in LASTING]
            self._logs[topic] = deque(lasting, log.maxlen)

    def announce(
        self,
        event: LifeEvent,
        data: dict | None = None,
        *,
        src: Src = Src.BRIDGE,
        reply_to: str | None = None,
    ) -> dict:
        """Say something happened. A phase is not one of these: only the session publishes that."""
        return self.publish(
            Topic.LIFE,
            Kind.EVENT,
            {"event": event.value, **(data or {})},
            src=src,
            reply_to=reply_to,
        )

    def number(self, recorded: dict) -> dict:
        """A recorded frame as part of this session's sequence, its own moment and source kept, told to nobody."""
        return self._envelopes.make(
            recorded["topic"], recorded["kind"], recorded["data"], src=recorded["src"], ts=recorded["ts"]
        )

    @property
    def topology(self) -> dict:
        """The world as last published. Read-only to callers; a late
        joiner is replayed from exactly this."""
        return self._topology

    def adopt_topology(self, data: dict) -> None:
        """Set the world without announcing it, for startup before the socket opens."""
        self._topology = data

    def set_topology(self, data: dict) -> dict:
        self._topology = data
        return self.publish(Topic.TOPO, Kind.SNAPSHOT, data)

    def drain(self) -> list[dict]:
        frames = self.window.drain()
        if self.window.dropped:
            notice = self._envelopes.make(
                Topic.LIFE,
                Kind.EVENT,
                {"event": LifeEvent.FRAMES_DROPPED.value, "count": self.window.dropped},
            )
            self._retain(notice)
            frames.append(notice)
            self.window.dropped = 0
        return frames

    def connect_frames(self, live_state: dict | None = None) -> list[dict]:
        """A new connection's start, for that socket alone: the world with `live_state` in it, then what was kept,
        in the order it was said."""
        topology = self._envelopes.private(
            Topic.TOPO, Kind.SNAPSHOT, {**self._topology, **(live_state or {})}
        )
        kept = [*self._latest.values(), *(frame for log in self._logs.values() for frame in log)]
        return [topology, *sorted(kept, key=itemgetter("seq"))]
