"""Writing a run to disk, and reading it back.

The recorder tees `StateStore.publish` ahead of the frame window, so the file holds everything the
wire carried. One directory per run, numbered in recording order:

    DIR/
      run-1/
        meta.json   what this is: version, demo, clock, board, and how
                    both the file and the run's trace ended
        wire.jsonl  one envelope per line, in publish order
        trace.bin   drained records, arrival order, gap records included

Nothing derived is stored: `fold()` rebuilds the seek index at load and `len()` answers the totals.
"""

from __future__ import annotations

import bisect
import contextlib
import functools
import json
import os
from collections.abc import Callable
from dataclasses import dataclass, field
from datetime import UTC, datetime
from pathlib import Path

from . import trace
from .protocol import OWN, Phase, Topic
from .state import RECORDED

# Bumped whenever a recorded shape changes; load() refuses any other version
# rather than misdraw an old file.
VERSION = 12
META = "meta.json"
WIRE = "wire.jsonl"
RECORDS = "trace.bin"
TOPO = Topic.TOPO.value
LIFE = Topic.LIFE.value


def _phase(frame: dict) -> str:
    return str((frame.get("data") or {}).get("phase", ""))


class Unreadable(RuntimeError):
    """This directory is not a recording this reader understands.

    Raised rather than decoded on a best-effort basis: a version skew
    means writer and reader disagree about the layout, and the result
    would appear on the same screen the live bridge uses.
    """


def _named(world: dict | None) -> dict:
    """The demo and variant a topology frame names, or nothing — read off
    the topology the run published, not the launch target, which names
    only a session's first run. Both travel together: a variant belongs
    to the demo beside it."""
    data = (world or {}).get("data") or {}
    return {"demo": data["demo"], "variant": data.get("variant")} if data.get("demo") else {}


def _writes(method):
    """Mark a call that reaches the disk: the first one to fail ends the recording and the run goes on without it."""

    @functools.wraps(method)
    def guarded(self: Recorder, *args, **kwargs) -> None:
        if self.failure:
            return
        try:
            method(self, *args, **kwargs)
        except OSError as error:
            self._abandon(str(error))

    return guarded


class Recorder:
    """A run being written down, one directory per machine run.

    `publish()` runs on the bridge's only thread, so frames and records are buffered for the flush loop to
    write. The meta is written at open and at close, so the directory loads at every instant.
    """

    # Why this recording ended early, or "" while it is being written.
    failure = ""
    # Set by the bridge: what to tell when the disk refuses a write.
    on_failure: Callable[[str], None] | None = None

    def __init__(self, root: Path, meta: dict | None = None):
        self.root = Path(root)
        if any(self.root.glob(f"**/{META}")):
            # Refused rather than opened with "w". The meta written at
            # open is what makes a killed recording visible here.
            raise FileExistsError(f"{self.root} already holds a recording")
        # What the recording as a whole knows; each run's file starts from
        # it and learns its own id, clock and seal as the run goes.
        self._base = dict(meta or {})
        self._index = 0
        self._world: dict | None = None  # the last topology frame seen
        self.written: list[Path] = []
        self._open()

    def _open(self) -> None:
        self._index += 1
        self.directory = self.root / f"run-{self._index}"
        self.directory.mkdir(parents=True, exist_ok=True)
        self._wire = (self.directory / WIRE).open("w", encoding="utf-8")
        self._records = (self.directory / RECORDS).open("wb")
        self._pending: list[str] = []
        self._bytes = bytearray()
        self._meta = dict(self._base)
        self._launched = False  # whether a machine, a verify's included, has run into this file
        self._started = datetime.now(UTC).isoformat(timespec="seconds")
        self._write_meta(complete=False)
        self.written.append(self.directory)

    def _abandon(self, reason: str) -> None:
        self.failure = reason
        self._pending.clear()
        self._bytes.clear()
        for held in (self._wire, self._records):
            with contextlib.suppress(OSError):
                held.close()  # flushes what it buffered, which is what just failed
        if self.on_failure is not None:
            self.on_failure(reason)

    @_writes
    def note(self, **fields) -> None:
        """Merge facts learned after the run started into the meta, written through at once.

        The counter frequency is the one that matters: a killed run still carries the clock it was stamped in.
        """
        self._note(**fields)

    def _note(self, **fields) -> None:
        self._meta.update(fields)
        self._write_meta(complete=False)

    @_writes
    def frame(self, frame: dict) -> None:
        # A run opens with its build, ahead of the topology it publishes
        # and the launch that numbers it — so a file holding a run already
        # rolls here, and the new run's opening lands in its own file.
        phase = _phase(frame) if frame.get("topic") == LIFE else None
        if self._launched and phase == Phase.BUILDING:
            self._finish()
            self._open()
        self._pending.append(json.dumps(frame, ensure_ascii=False))
        if frame.get("topic") == TOPO:
            self._world = frame
        elif phase in (Phase.RUNNING, Phase.VERIFYING):
            self._launched = True
            if phase == Phase.RUNNING:
                self._note(run_id=frame["data"]["run_id"], **_named(self._world))

    @_writes
    def drained(self, records: list[trace.Record]) -> None:
        at = len(self._bytes)
        self._bytes.extend(bytes(len(records) * trace.REC_SIZE))
        for index, record in enumerate(records):
            trace.pack_into(self._bytes, at + index * trace.REC_SIZE, record)

    @_writes
    def flush(self) -> None:
        self._flush()

    def _flush(self) -> None:
        if self._pending:
            self._wire.write("\n".join(self._pending) + "\n")
            self._wire.flush()
            self._pending.clear()
        if self._bytes:
            self._records.write(self._bytes)
            self._records.flush()
            self._bytes.clear()

    def _write_meta(self, *, complete: bool) -> None:
        """Write the meta as of now; `complete` stays False until `close()`.

        `complete` is about the file, not the run: whether the trace is whole has fields of its own.
        """
        meta = {
            "v": VERSION,
            "trace": trace.VERSION,  # the records are the ring's own bytes
            "started": self._started,
            "complete": complete,
            **self._meta,
        }
        # Replaced whole: a write cut short would leave no meta where a loadable one stood.
        fresh = self.directory / f"{META}.new"
        fresh.write_text(json.dumps(meta, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        os.replace(fresh, self.directory / META)

    @_writes
    def close(self) -> None:
        """Finish the files and mark the run as one that ended."""
        self._finish()

    def _finish(self) -> None:
        self._flush()
        self._wire.close()
        self._records.close()
        self._write_meta(complete=True)

    def sizes(self) -> dict[str, int]:
        """Bytes on disk, across every run this recorder has written."""
        return {
            str(directory / name): (directory / name).stat().st_size
            for directory in self.written
            for name in (META, WIRE, RECORDS)
            if (directory / name).exists()
        }


# Frames between folded checkpoints. A seek applies at most this many
# frames from the nearest checkpoint, and a twenty-minute run holds a few
# hundred checkpoints rather than tens of thousands.
CHECKPOINT_EVERY = 256


@dataclass(frozen=True)
class Checkpoint:
    """The world as of one point in the stream."""

    at: int  # index into frames; the state is *before* applying this one
    ts: int
    topics: dict[str, dict]  # topic -> the frame's data, as last seen


def is_answer(frame: dict) -> bool:
    """Whether a frame answered one page's request: it says what that page asked for, not what the run did."""
    return "reply_to" in frame


def _readings(frame: dict) -> bool:
    """Whether a frame carries a topic's reading, which what a bridge says of itself is not."""
    return frame["kind"] == "snapshot" and frame["topic"] not in OWN and not is_answer(frame)


def _topics_of(frames: list[dict]) -> tuple[str, ...]:
    """Every topic this run published a reading for, in first-seen order.

    A seek needs the full set to report which topics had no value yet at
    that moment; saying nothing about them would leave their later
    readings on screen.
    """
    return tuple(dict.fromkeys(frame["topic"] for frame in frames if _readings(frame)))


def _drains_of(frames: list[dict]) -> tuple[tuple[int, int], ...]:
    """(newest CNTPCT taken in, frame timestamp) for every drain, sorted.

    Records are stamped in CNTPCT and frames in the bridge's monotonic
    clock. Every drain summary carries both, so the pairs linking them
    are already in the stream and this only collects them.
    """
    pairs = [
        ((frame["data"].get("span") or {}).get("to", 0), frame["ts"])
        for frame in frames
        if frame["topic"] == "trace" and frame["kind"] == "event"
    ]
    return tuple(sorted(pairs))


@dataclass(frozen=True)
class Recording:
    """A loaded run, with its seek index, topics, drain pairs and sealed ledger derived from its own stream.

    `marks` may be passed only so a test can show the checkpoint interval never changes an answer.
    """

    directory: Path
    meta: dict
    frames: list[dict] = field(default_factory=list)
    records: list[trace.Record] = field(default_factory=list)
    marks: list[Checkpoint] | None = None
    # Derived below, never passed. Fields rather than cached properties:
    # recomputing per seek cost three full scans of the run for every
    # move of the cursor.
    topics: tuple[str, ...] = ()
    drains: tuple[tuple[int, int], ...] = ()
    # This run's records, consumed once and sealed. Both readings of the
    # stream — the counts and any quantile — come from this one ledger,
    # so a run is walked on load rather than per question asked of it.
    ledger: trace.RunLedger | None = None

    def __post_init__(self) -> None:
        fill = object.__setattr__  # frozen to callers; derived fields are ours
        if self.marks is None:
            fill(self, "marks", fold(self.frames))
        fill(self, "topics", _topics_of(self.frames))
        fill(self, "drains", _drains_of(self.frames))
        book = trace.RunLedger()
        book.consume(self.records)
        # The file stores only what the records cannot answer about
        # themselves; everything else follows from the stream, so there
        # is nothing saved that can disagree with it.
        book.seal(**{name: bool(self.meta.get(name)) for name in trace.RunTotals.RAW})
        fill(self, "ledger", book)

    @property
    def image(self) -> str:
        """The build this run was of, by content, or "" if it never said.

        Read off the last topology, the same frame a replay adopts, so
        the identity and the world it describes cannot come apart.
        """
        for frame in reversed(self.frames):
            if frame["topic"] == TOPO:
                return frame["data"].get("image") or ""
        return ""

    def last_state(self) -> dict:
        """What the session last said it was, or nothing where this file launched no machine: it opens on the last
        run's state."""
        launched = any(frame["topic"] == LIFE and "run_id" in frame["data"] for frame in self.frames)
        said = (frame["data"] for frame in reversed(self.frames) if frame["topic"] == Topic.SESSION)
        return next(said, {}) if launched else {}

    def totals(self) -> trace.RunTotals:
        """What this run's records add up to, sealed on load."""
        return self.ledger.sealed

    def latency(self, key: tuple[int, int], permille: int) -> int | None:
        """A quantile of how late one span row ran, or None if unclaimable.

        `key` is the row the totals count under — code and breakdown word —
        so a late slice and a late watchdog are separate sample pools."""
        return self.ledger.quantile_of(key, permille)

    def wire_ts(self, cntpct: int) -> int:
        """Return the timestamp of the first drain frame whose span reached `cntpct`, else the last frame's.

        No interpolation: the answer is a frame that exists.
        """
        at = bisect.bisect_left(self.drains, (cntpct,))
        if at < len(self.drains):
            return self.drains[at][1]
        # Newer than every drain: the end of the run.
        return self.frames[-1]["ts"] if self.frames else 0

    def at(self, ts: int) -> dict[str, dict]:
        """Every topic's latest reading as of `ts`.

        Applied forward from the nearest checkpoint, so the cost is the
        checkpoint interval rather than the length of the run.
        """
        state: dict[str, dict] = {}
        start = 0
        for mark in self.marks:
            if mark.ts > ts:
                break
            state, start = dict(mark.topics), mark.at
        for index in range(start, len(self.frames)):
            frame = self.frames[index]
            if frame["ts"] > ts:
                break
            if _readings(frame):
                state[frame["topic"]] = frame
        return state


def fold(frames: list[dict], every: int = CHECKPOINT_EVERY) -> list[Checkpoint]:
    """Build the seek checkpoints by walking the stream.

    Written into the file they would be a cache of it, free to disagree
    after any edit and invisible when they do, because the summary is
    what gets read. Folded at load there is one description of the run.
    """
    marks: list[Checkpoint] = []
    state: dict[str, dict] = {}
    for index, frame in enumerate(frames):
        if index % every == 0:
            marks.append(Checkpoint(at=index, ts=frame["ts"], topics=dict(state)))
        if _readings(frame):
            state[frame["topic"]] = frame
    return marks


def _run_index(directory: Path) -> tuple[int, str]:
    """Sort key for a `run-N` directory: the number the recorder assigned.

    Names that do not fit the pattern sort first and by name, which is a
    stable answer rather than a guess.
    """
    suffix = directory.name.removeprefix("run-")
    return (int(suffix), "") if suffix.isdigit() else (-1, directory.name)


def load_all(directory: Path) -> list[Recording]:
    """Load every run under a `--record` directory in recorded order; a single run's directory loads as one.

    Orders by the recorder's run number, not mtime, skips files no machine ran in, and raises `Unreadable`
    when none remain.
    """
    directory = Path(directory)
    if (directory / META).is_file():
        return [load(directory)]
    opened = sorted(
        (child for child in directory.glob("run-*") if (child / META).is_file()),
        key=_run_index,
    )
    runs = [run for run in map(load, opened) if run.meta.get("run_id") is not None]
    if not runs:
        raise Unreadable(f"{directory} holds no run a machine ran in")
    return runs


# What parsing or checking a line of somebody's file can raise.
_MALFORMED = (ValueError, TypeError, RecursionError)


def _checked_meta(path: Path) -> dict:
    try:
        meta = json.loads(path.read_bytes())
    except _MALFORMED as error:
        raise Unreadable(f"{path}: {error}") from error
    if not isinstance(meta, dict):
        raise Unreadable(f"{path}: no recording's meta")
    for name, what, expected in (("v", "recording", VERSION), ("trace", "trace record", trace.VERSION)):
        if meta.get(name) != expected:
            raise Unreadable(f"{what} version {meta.get(name)}, expected {expected}")
    for name in ("run_id", "freq_hz"):
        if type(meta.get(name, 0)) is not int:
            raise Unreadable(f"{path}: {name} is {meta[name]!r}, not a whole number")
    return meta


def _checked_frame(frame: object) -> dict:
    """One envelope as the recorder wrote it; everything past `load()` trusts these shapes. Raises `ValueError`."""
    shape = {"topic": str, "kind": str, "src": str, "ts": int, "data": dict}
    if not isinstance(frame, dict) or any(type(frame.get(name)) is not kind for name, kind in shape.items()):
        raise ValueError("not an envelope")
    span = frame["data"].get("span", {}) if frame["topic"] == Topic.TRACE else {}
    if not isinstance(span, dict) or type(span.get("to", 0)) is not int:
        raise ValueError("a trace summary without a span")
    if frame["topic"] == Topic.SESSION and any(
        type(frame["data"].get(name)) is not kind for name, kind in RECORDED.items()
    ):
        raise ValueError("a session without its state")
    return frame


def load(directory: Path) -> Recording:
    """Read a recording whole, or the newest run under a `--record` root.

    Raises `Unreadable` for a bad meta, another version, or a line that is no envelope.
    """
    directory = Path(directory)
    meta_path = directory / META
    if not meta_path.is_file():
        # A `--record` directory holds one subdirectory per run, so what
        # a reader has in hand is as often the root as a single run. The
        # newest is the one a replay wants.
        return load_all(directory)[-1]
    meta = _checked_meta(meta_path)
    frames = []
    wire_path = directory / WIRE
    # Cut at the byte the recorder joins lines with: text the guest printed may hold any other line separator.
    # What follows the last one is a write a killed run never finished, which the meta already reports.
    lines = wire_path.read_bytes().split(b"\n")[:-1] if wire_path.is_file() else []
    for number, line in enumerate(lines, 1):
        try:
            frames.append(_checked_frame(json.loads(line)))
        except _MALFORMED as error:
            raise Unreadable(f"{wire_path}:{number}: {error}") from error

    blob = (directory / RECORDS).read_bytes() if (directory / RECORDS).is_file() else b""
    records = [
        trace.unpack_from(blob, at)
        for at in range(0, len(blob) - len(blob) % trace.REC_SIZE, trace.REC_SIZE)
    ]
    return Recording(directory=directory, meta=meta, frames=frames, records=records)
