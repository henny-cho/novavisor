"""A stretch of the history in the shape asked for: its records, or the density of all of them."""

from __future__ import annotations

import unittest
from unittest import mock

from novakit.machine import events, trace

BIND = events.BY_ID["vgic.bind"].code
TRAP = events.BY_ID["trap"].code


def records(stamps, code: int = TRAP) -> list[trace.Record]:
    return [trace.Record(ts=ts, code=code, cpu=0, a=ts, b=ts, c=ts) for ts in stamps]


def packed(records_: list[trace.Record]) -> bytes:
    out = bytearray(len(records_) * trace.REC_SIZE)
    for index, record in enumerate(records_):
        trace.pack_into(out, index * trace.REC_SIZE, record)
    return bytes(out)


def density(records_: list[trace.Record], first: int, last: int, buckets: int) -> dict:
    return trace.window(packed(records_), first, last, buckets, buckets, set())[1]


class DensityTest(unittest.TestCase):
    def test_every_record_lands_in_a_column(self):
        """A wide window is answered by summarising all of it. Returning
        the first N and a count of the rest is honest arithmetic about a
        question the reader did not ask."""
        hist = density(records(range(0, 1000)), 0, 999, 10)
        self.assertEqual(sum(hist["trap"]), 1000)
        self.assertEqual(len(hist["trap"]), 10)
        self.assertEqual(hist["trap"], [100] * 10)

    def test_the_last_instant_belongs_to_the_last_column(self):
        hist = density(records([0, 99]), 0, 99, 10)
        self.assertEqual(hist["trap"][0], 1)
        self.assertEqual(hist["trap"][-1], 1)

    def test_lanes_are_events_not_paths(self):
        """Three events share the `post` edge; a lane per path would sum
        them into one column that no longer says which fired."""
        found = records([1], BIND) + records([2], events.BY_ID["vgic.spi"].code)
        hist = density(found, 0, 10, 4)
        self.assertEqual(set(hist), {"vgic.bind", "vgic.spi"})

    def test_an_unknown_code_is_skipped_rather_than_charted(self):
        self.assertEqual(density(records([1], 999), 0, 10, 4), {})

    def test_a_single_instant_window_does_not_divide_by_zero(self):
        hist = density(records([5, 5]), 5, 5, 4)
        self.assertEqual(sum(hist["trap"]), 2)


class ColumnTest(unittest.TestCase):
    def test_timestamps_are_relative_to_the_window(self):
        """Small numbers, and well inside what a JSON number carries
        exactly — which a raw 64-bit counter is not guaranteed to be."""
        _, _, cols = trace.window(packed(records([1000, 1005])), 1000, 1005, 2, 2, set())
        self.assertIsNotNone(cols)
        self.assertEqual(cols["ts"], [0, 5])

    def test_columns_are_parallel_and_complete(self):
        _, _, cols = trace.window(packed(records([1, 2, 3])), 0, 3, 3, 3, set())
        self.assertIsNotNone(cols)
        self.assertEqual({len(values) for values in cols.values()}, {3})
        self.assertEqual(set(cols), {"ts", "code", "cpu", "start", "end"})

    def test_a_record_that_covers_a_stretch_carries_its_two_ends(self):
        """The end is the stamp, or the word the catalogue names; a start nobody recorded is None, and so are
        both ends of an instant."""
        def ends(event: str, **words) -> tuple:
            source = trace.Record(ts=150, code=events.BY_ID[event].code, cpu=0, **words)
            _, _, cols = trace.window(packed([source]), 100, 200, 4, 4, set())
            return cols["start"][0], cols["end"][0]

        self.assertEqual(ends("sched.switch", a=1, b=120, c=0), (20, 50))
        self.assertEqual(ends("sched.switch", a=1, b=60, c=0), (-40, 50))
        self.assertEqual(ends("sched.switch", a=1, b=0, c=0), (None, 50))
        self.assertEqual(ends("irq.latency", a=1, b=120, c=130), (20, 30))
        self.assertEqual(ends("trap", a=1, b=120, c=130), (None, None))


class PackedWindowTest(unittest.TestCase):
    COUNT = 524_288

    @classmethod
    def setUpClass(cls):
        def one(code: int) -> bytes:
            return packed([trace.Record(ts=5, code=code, cpu=1, a=2, b=3, c=4)])

        cls.large = one(TRAP) * (cls.COUNT - 32) + one(BIND) * 32

    def scan(self, wanted: set[str]):
        original = trace._RECORD

        class Counted:
            calls = 0

            def iter_unpack(self, buffer):
                self.calls += 1
                return original.iter_unpack(buffer)

        counted = Counted()
        with mock.patch.object(trace, "_RECORD", counted):
            answer = trace.window(self.large, 0, 9, 128, 128, wanted)
        self.assertEqual(counted.calls, 1)
        return answer

    def test_wide_and_narrow_answers_each_scan_the_large_window_once(self):
        count, hist, cols = self.scan(set())
        self.assertEqual(count, self.COUNT)
        self.assertIsNone(cols)
        self.assertEqual(sum(map(sum, hist.values())), self.COUNT)

        count, _hist, cols = self.scan({"vgic.bind"})
        self.assertEqual(count, 32)
        self.assertIsNotNone(cols)
        self.assertEqual(len(cols["ts"]), 32)

    def test_narrow_columns_keep_duplicates_gaps_and_unknown_codes(self):
        source = [
            trace.Record(ts=5, code=TRAP, cpu=0, a=1, b=2, c=3),
            trace.Record(ts=5, code=999, cpu=1, a=4, b=5, c=6),
            trace.Record(ts=6, code=trace.GAP_CODE, cpu=0, a=7, b=8, c=9),
        ]

        count, hist, cols = trace.window(packed(source), 0, 9, 3, 3, set())

        self.assertEqual(count, 3)
        self.assertEqual(cols["ts"], [5, 5, 6])
        self.assertEqual(cols["code"], [TRAP, 999, trace.GAP_CODE])
        self.assertEqual(sum(map(sum, hist.values())), 2)


if __name__ == "__main__":
    unittest.main()
