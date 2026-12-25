"""The bridge's memory of a run: an overwriting ring of drained records, kept as their raw 32 bytes.

A wrap here is the horizon working, not a loss, so it is published as a `span`, never as `dropped`:

    the firmware ring wrapped before a drain   the bridge was late
    this history wrapped onto its own oldest   the horizon, working
"""

from __future__ import annotations

from dataclasses import dataclass

from ...machine import trace

# Records the history holds: 2^19 * 32 B = 16 MiB of the bridge's memory. Stated
# in records, which is the cost; the seconds that buys depend on the run.
DEFAULT_CAPACITY = 1 << 19


@dataclass(frozen=True)
class Span:
    """What the history still holds, as the wire states it."""

    first: int  # oldest timestamp retained, 0 when empty
    last: int  # newest timestamp retained, 0 when empty
    count: int  # records retained
    full: bool  # has wrapped: nothing before `first` exists any more
    # Ticks per second, so the two ends above form a duration rather than
    # two opaque counters. Both consumers ask for "the last N seconds",
    # and without this both computed with a frequency of zero.
    freq_hz: int = 0

    def as_dict(self) -> dict:
        return {
            "from": self.first,
            "to": self.last,
            "n": self.count,
            "full": self.full,
            "freq_hz": self.freq_hz,
        }


class History:
    """Drained records in time order, in one allocation only `adopt()` replaces, so a window is found by bisection.

    `append()` enforces the order: each batch is sorted, but the boundary between two can step backwards.
    """

    def __init__(self, capacity: int = DEFAULT_CAPACITY):
        self._allocate(capacity)
        # The clock the timestamps are in, learned when a reader attaches
        # and reads the region header. Published with the span.
        self.freq_hz = 0

    def _allocate(self, capacity: int) -> None:
        if capacity < 1:
            raise ValueError("history capacity must be at least one record")
        self.capacity = capacity
        self._bytes = bytearray(capacity * trace.REC_SIZE)
        # Total ever appended. The live window is the last `capacity` of
        # them, so "how much was forgotten" is arithmetic rather than a
        # counter that could drift from the buffer it describes.
        self._head = 0

    def adopt(self, records: list[trace.Record]) -> None:
        """Hold a finished run whole: sized to it, so none of it is past the horizon."""
        self._allocate(max(1, len(records)))
        self.append(records)

    def reset(self) -> None:
        """Start a new run's epoch: empty the history and forget its clock, keeping the allocation."""
        self._head = 0
        self.freq_hz = 0

    def __len__(self) -> int:
        return min(self._head, self.capacity)

    @property
    def full(self) -> bool:
        return self._head > self.capacity

    def append(self, records: list[trace.Record]) -> None:
        """Add a drained batch, keeping the buffer in time order.

        In practice a comparison and nothing else: the drain reads every
        ring head before copying anything, so an out-of-order record is
        rare and lands one or two slots back when it happens.
        """
        for record in records:
            self._insert(record)

    def _push(self, record: trace.Record) -> None:
        trace.pack_into(self._bytes, (self._head % self.capacity) * trace.REC_SIZE, record)
        self._head += 1

    def _insert(self, record: trace.Record) -> None:
        held = len(self)
        if not held or record.ts >= self._at(held - 1):
            self._push(record)
            return
        if self.full and record.ts < self._at(0):
            return  # behind the horizon: it belongs with what was already let go
        # Lift the few newer records, lay this one under them, put them back. The head moves once they are
        # read, since what is held is counted from it.
        later = []
        while len(later) < held and self._at(held - 1 - len(later)) > record.ts:
            later.append(self._record(held - 1 - len(later)))
        self._head -= len(later)
        self._push(record)
        for held_back in reversed(later):
            self._push(held_back)

    def span(self) -> Span:
        held = len(self)
        if held == 0:
            return Span(0, 0, 0, False, self.freq_hz)
        return Span(self._at(0), self._at(held - 1), held, self.full, self.freq_hz)

    def _slot(self, index: int) -> int:
        """Where the index'th oldest retained record sits in the ring."""
        return (self._head - len(self) + index) % self.capacity

    def _at(self, index: int) -> int:
        """Timestamp of the index'th oldest retained record, read from the buffer, never a mirror."""
        return trace.timestamp_at(self._bytes, self._slot(index) * trace.REC_SIZE)

    def _record(self, index: int) -> trace.Record:
        return trace.unpack_from(self._bytes, self._slot(index) * trace.REC_SIZE)

    def _bisect(self, ts: int) -> int:
        """First retained index whose timestamp is >= ts.

        Written out rather than handed to the bisect module because the
        sequence is a ring: index 0 is wherever the oldest survivor
        landed, and there is no contiguous list to slice.
        """
        low, high = 0, len(self)
        while low < high:
            middle = (low + high) // 2
            if self._at(middle) < ts:
                low = middle + 1
            else:
                high = middle
        return low

    def slice(self, first: int, last: int) -> bytes:
        """Copy out the packed records with `first` <= ts <= `last`, in at most two runs.

        Must run where the drain cannot interleave; decoding the bytes can happen anywhere.
        """
        start, stop = self._bisect(first), self._bisect(last + 1)
        if start >= stop:
            return b""
        head, count = self._slot(start), stop - start
        ahead = min(count, self.capacity - head)
        # Through a memoryview so each run is copied once: slicing the
        # bytearray itself would build a bytearray and then a bytes of it.
        held = memoryview(self._bytes)
        out = bytes(held[head * trace.REC_SIZE : (head + ahead) * trace.REC_SIZE])
        if ahead < count:
            out += bytes(held[: (count - ahead) * trace.REC_SIZE])
        return out
