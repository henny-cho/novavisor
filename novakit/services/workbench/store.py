"""Frame batching and late-joiner state, free of any socket.

Readings reach every client through `StateStore.publish` and the flush loop's one `FrameWindow` per
interval; `stamp()` mints a frame for one socket only. A client may see a frame twice across connect replay and the next flush; `seq` dedupes it.
"""

from __future__ import annotations

from collections import deque

from .protocol import Envelopes, Kind, Src, Topic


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
        backlog_limit: int = 500,
        on_frame=None,
    ):
        self._envelopes = envelopes
        self.window = window if window is not None else FrameWindow()
        self._topology: dict = {}
        # Recent history replayed to late joiners, console included so a
        # fresh browser is not blank until the next event.
        self._backlog: deque[dict] = deque(maxlen=backlog_limit)
        # An observer wanting every frame, called ahead of the window
        # that may drop them. A callable rather than a recorder, so this
        # file stays as free of the recording layer as it is of sockets.
        self._on_frame = on_frame

    def publish(
        self,
        topic: Topic | str,
        kind: Kind,
        data: dict,
        *,
        src: Src | str = Src.BRIDGE,
        replay: bool = True,
        ts: int | None = None,
        reply_to: str | None = None,
    ) -> dict:
        """Mint an envelope, hand it to the frame observer, and queue it for every client.

        `replay=False` keeps per-request noise out of the connect backlog; `ts` dates an earlier frame.
        """
        frame = self.stamp(topic, kind, data, src=src, ts=ts, reply_to=reply_to)
        # Ahead of the window, which sheds console frames on overrun: an
        # observer of everything must not be given a client's view.
        if self._on_frame is not None:
            self._on_frame(frame)
        self.window.add(frame)
        if replay:
            self._backlog.append(frame)
        return frame

    def stamp(
        self,
        topic: Topic | str,
        kind: Kind | str,
        data: dict,
        *,
        src: Src | str = Src.BRIDGE,
        ts: int | None = None,
        reply_to: str | None = None,
    ) -> dict:
        """Mint an envelope and return it without broadcasting, for a caller delivering to one socket."""
        return self._envelopes.make(
            topic, kind, data, src=src, ts=ts, reply_to=reply_to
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
                {"phase": "frames-dropped", "count": self.window.dropped},
            )
            # Late joiners replay the backlog; the loss must be part of
            # the history it punched a hole into.
            self._backlog.append(notice)
            frames.append(notice)
            self.window.dropped = 0
        return frames

    def connect_frames(self, live_state: dict | None = None) -> list[dict]:
        """Return a new connection's replay: a fresh topology carrying `live_state`, then the backlog.

        The topology is published, so its `seq` is one every client sees, but kept out of the backlog.
        """
        history = list(self._backlog)
        topo = self.publish(
            Topic.TOPO, Kind.SNAPSHOT, {**self._topology, **(live_state or {})}, replay=False
        )
        return [topo, *history]
