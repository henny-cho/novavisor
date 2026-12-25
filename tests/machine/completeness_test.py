"""What a reader's own counts say: every record either read or known lost."""

from __future__ import annotations

import unittest
from unittest import mock

from novakit.machine import events, trace
from tests.machine.trace_test import BIND, Region

# A record that covers a stretch; `BIND` beside it is an instant.
LATE = events.BY_ID["timer.late"].code


class SpanSampleTest(unittest.TestCase):
    """The samples a run's span records are, and the quantile they support.

    Kept by the ledger rather than re-walked per question: a second walk
    is a second chance to disagree about which records were in it."""

    def late(self, ts: int, due: int, timer: int = 1) -> trace.Record:
        return trace.Record(ts=ts, code=LATE, cpu=0, a=0, b=due, c=timer)

    def ledger(self, *records: trace.Record) -> trace.RunLedger:
        book = trace.RunLedger()
        book.consume(list(records))
        return book

    def test_a_whole_run_seals_the_quantile_its_samples_support(self):
        book = self.ledger(self.late(110, 100), self.late(230, 200), self.late(305, 300))
        totals = book.seal(producer_dead=True, tail_drained=True)
        self.assertEqual(totals.latency, {(LATE, 1): 30})

    def test_any_permille_is_answered_from_the_kept_samples(self):
        """The wire carries the SLO's own quantile; a report may ask for
        another, and both read the samples this one walk collected."""
        book = self.ledger(self.late(110, 100), self.late(230, 200), self.late(305, 300))
        book.seal(producer_dead=True, tail_drained=True)
        self.assertEqual(book.quantile_of((LATE, 1), 500), 10)
        self.assertEqual(book.quantile_of((LATE, 1), trace.SLO_PERMILLE), 30)

    def test_an_incomplete_run_seals_no_quantile(self):
        """A lost record is a lost sample; a quantile over holes overstates."""
        book = self.ledger(self.late(110, 100), self.late(230, 200))
        totals = book.seal(producer_dead=True, tail_drained=False)
        self.assertEqual(totals.latency, {})
        self.assertIsNone(book.quantile_of((LATE, 1), trace.SLO_PERMILLE))

    def test_a_run_that_lost_a_record_counts_on_and_keeps_no_samples(self):
        """None can be claimed any more, and a long run would hold them for nothing."""
        lost = trace.Record(ts=240, code=trace.GAP_CODE, cpu=0, a=3, b=0, c=0)
        book = self.ledger(self.late(110, 100), lost, self.late(305, 300))
        self.assertEqual(book._samples, {})
        totals = book.seal(producer_dead=True, tail_drained=True)
        self.assertEqual((totals.events, totals.lost, totals.latency), ({(LATE, 1): 2}, 3, {}))

    def test_a_point_event_keeps_no_sample(self):
        """Its `b` is an argument, not a start."""
        book = self.ledger(trace.Record(ts=5, code=BIND, cpu=0, a=0, b=1, c=0))
        self.assertEqual(book.seal(producer_dead=True, tail_drained=True).latency, {})
        self.assertIsNone(book.quantile_of((BIND, 0), trace.SLO_PERMILLE))

    def test_a_record_with_no_start_is_counted_but_not_sampled(self):
        """A stretch that opened before anything was recorded has no
        width; sampled, one record would read as the whole counter."""
        book = self.ledger(self.late(110, 0), self.late(230, 200))
        totals = book.seal(producer_dead=True, tail_drained=True)
        self.assertEqual(totals.events, {(LATE, 1): 2})
        self.assertEqual(totals.latency, {(LATE, 1): 30})

    def test_each_breakdown_is_its_own_pool(self):
        """A late slice and a late watchdog are not one distribution."""
        book = self.ledger(self.late(110, 100, timer=1), self.late(500, 100, timer=2))
        totals = book.seal(producer_dead=True, tail_drained=True)
        self.assertEqual(totals.latency, {(LATE, 1): 10, (LATE, 2): 400})


class LedgerTest(unittest.TestCase):
    """What the totals add up to, and what makes them incomplete."""

    def ledger(self, *records: trace.Record) -> trace.RunLedger:
        book = trace.RunLedger()
        book.consume(list(records))
        return book

    def gap(self, count: int, *, ts: int = 1, ring: int = 0, opened: int = 0) -> trace.Record:
        return trace.Record(ts=ts, code=trace.GAP_CODE, cpu=ring, a=count, b=opened, c=0)

    def event(self, ts: int = 1) -> trace.Record:
        return trace.Record(ts=ts, code=BIND, cpu=0, a=0, b=0, c=0)

    def test_a_run_with_nothing_missed_and_a_drained_tail_is_complete(self):
        totals = self.ledger(self.event(), self.event()).seal(producer_dead=True, tail_drained=True)
        self.assertEqual(totals.lost, 0)
        self.assertTrue(totals.complete)
        self.assertEqual(sum(totals.events.values()), 2)

    def test_every_kind_of_loss_adds_to_one_count(self):
        """Early, lapped and terminal holes are summed, never told apart.

        They can be written identically in the raw stream, so a ledger
        that claimed to separate them would claim more than the records
        say — and completeness does not need them separated.
        """
        totals = self.ledger(
            self.gap(3, opened=0),  # early: nothing precedes it
            self.event(),
            self.gap(5, ring=1, opened=7),  # a lapped ring
            self.gap(2, ring=1, opened=9),  # the terminal flush
        ).seal(producer_dead=True, tail_drained=True)
        self.assertEqual(totals.lost, 10)
        self.assertFalse(totals.complete)

    def test_a_gap_is_not_counted_as_an_event(self):
        totals = self.ledger(self.gap(4), self.event()).seal(producer_dead=True, tail_drained=True)
        self.assertEqual(sum(totals.events.values()), 1)

    def test_an_undrained_tail_is_incomplete_even_with_nothing_lost(self):
        self.assertFalse(self.ledger(self.event()).seal(producer_dead=True, tail_drained=False).complete)

    def test_the_two_ways_of_not_draining_stay_told_apart(self):
        """A stop that failed and a deadline that passed are both
        incomplete, and the fix for one is not the fix for the other."""
        stopped = self.ledger(self.event()).seal(producer_dead=False, tail_drained=False)
        timed_out = self.ledger(self.event()).seal(producer_dead=True, tail_drained=False)
        self.assertFalse(stopped.complete)
        self.assertFalse(timed_out.complete)
        self.assertNotEqual(stopped.raw(), timed_out.raw())

    def test_the_raw_facts_are_the_ones_the_records_cannot_answer(self):
        """What a recording has to carry for its totals to be re-derived."""
        totals = self.ledger(self.event()).seal(producer_dead=True, tail_drained=True)
        self.assertEqual(set(totals.raw()), set(trace.RunTotals.RAW))
        self.assertNotIn("lost", totals.raw())
        self.assertNotIn("events", totals.raw())

    def test_an_image_without_a_ring_is_absent_rather_than_incomplete(self):
        totals = self.ledger().seal(producer_dead=True, tail_drained=False, absent=True)
        self.assertTrue(totals.absent)
        self.assertFalse(totals.complete)


class CountingDimensionTest(unittest.TestCase):
    """Which word a run's totals break an event down by, and who decides.

    The catalogue does. A branch here naming "trap" and reading `a` would
    keep answering after the catalogue moved the EC to another word, so
    every expectation below is read out of the catalogue itself.
    """

    def record(self, code: int) -> trace.Record:
        """Distinguishable words, so the wrong one cannot pass as the right one."""
        return trace.Record(ts=1, code=code, cpu=0, a=11, b=22, c=33)

    def test_the_word_counted_is_the_one_the_catalogue_names(self):
        grouped = [event for event in events.EVENTS if event.code and event.group]
        self.assertTrue(grouped, "no event declares a breakdown: the dimension is gone")
        for event in grouped:
            with self.subTest(event=event.id):
                record = self.record(event.code)
                self.assertEqual(trace.key_of(record), (event.code, event.places[event.group].of(record)))

    def test_an_event_with_no_breakdown_counts_under_its_code_alone(self):
        plain = next(event for event in events.EVENTS if event.code and not event.group)
        self.assertEqual(trace.key_of(self.record(plain.code)), (plain.code, 0))

    def test_the_breakdown_map_is_exactly_what_the_catalogue_declares(self):
        self.assertEqual(
            set(trace._GROUPED),
            {event.code for event in events.EVENTS if event.code and event.group},
        )

    def test_a_total_is_per_value_and_not_per_vcpu_it_came_with(self):
        """Two vCPUs taking one kind of trap are one line, which is the key a measured baseline holds."""
        trap = events.BY_ID["trap"].code
        keys = {trace.key_of(trace.Record(ts=1, code=trap, cpu=0, a=0x16 | slot << 16, b=0, c=0)) for slot in (0, 5)}
        self.assertEqual(keys, {(trap, 0x16)})

    def test_the_two_breakdowns_the_audit_asked_for_are_declared(self):
        """A trap count is a number; a trap count per EC is a cause."""
        self.assertEqual(events.BY_ID["trap"].group, "ec")
        self.assertEqual(events.BY_ID["gic.ack"].group, "intid")

    def test_one_code_with_two_argument_values_is_two_totals(self):
        trap = events.BY_ID["trap"]
        book = trace.RunLedger()
        book.consume(
            [
                trace.Record(ts=1, code=trap.code, cpu=0, a=0x16, b=0, c=0),
                trace.Record(ts=2, code=trap.code, cpu=0, a=0x16, b=0, c=0),
                trace.Record(ts=3, code=trap.code, cpu=0, a=0x24, b=0, c=0),
            ]
        )
        totals = book.seal(producer_dead=True, tail_drained=True)
        self.assertEqual(totals.events, {(trap.code, 0x16): 2, (trap.code, 0x24): 1})

    def test_a_row_says_its_value_the_way_a_record_of_it_does(self):
        names = {"esr_ec": {11: "HvcAa64"}, "timers": {33: "g_slice[1]"}}
        for event in events.EVENTS:
            if not event.code or event.code == trace.GAP_CODE:
                continue
            with self.subTest(event=event.id):
                record = self.record(event.code)
                said = trace.decode(record, names)
                self.assertEqual(trace.name_of(trace.key_of(record), names),
                                 (event.id, {event.group: said[event.group]} if event.group else {}))
        self.assertEqual(trace.name_of((events.BY_ID["trap"].code, 11), names), ("trap", {"ec": "HvcAa64"}))
        self.assertEqual(trace.name_of((events.BY_ID["trap"].code, 12), names), ("trap", {"ec": 12}))
        self.assertEqual(trace.name_of((999, 27), names), ("999", {}))


class FlushHeldTest(unittest.TestCase):
    """The losses no record could carry, emitted once at the end."""

    def setUp(self):
        self.region = Region(rings=2)
        self.addCleanup(self.region.cleanup)

    def lap(self, reader: trace.TraceReader, ring: int) -> None:
        """Write past the ring's depth so the drain recovers nothing."""
        for index in range(self.region.capacity * 2):
            self.region.emit(ring, ts=100 + index, code=BIND)
        self.region.flush()
        reader.drain()

    def test_a_held_count_becomes_a_gap_record_at_the_end(self):
        reader = self.region.reader()
        self.addCleanup(reader.close)
        # A ring that lapped with nothing surviving holds its count: the
        # drain has no timestamp to close the hole on.
        self.region.emit(0, ts=10, code=BIND)
        self.region.flush()
        reader.drain()
        with mock.patch.object(trace.TraceReader, "_oldest_intact", return_value=1 << 40):
            self.lap(reader, 0)
        held = reader.flush_held()
        self.assertTrue(held)
        self.assertTrue(all(record.code == trace.GAP_CODE for record in held))
        self.assertEqual(reader.flush_held(), [], "flushing twice would double-count")

    def test_pre_placement_drops_are_flushed_even_with_no_records_at_all(self):
        region = Region(rings=1, early=6)
        self.addCleanup(region.cleanup)
        reader = region.reader()
        self.addCleanup(reader.close)
        held = reader.flush_held()
        self.assertEqual([record.a for record in held], [6])

    def test_behind_says_whether_a_cursor_still_trails_the_snapshot(self):
        reader = self.region.reader()
        self.addCleanup(reader.close)
        self.region.emit(0, ts=1, code=BIND)
        self.region.flush()
        heads = reader.snapshot_heads()
        self.assertTrue(reader.behind(heads))
        reader.drain()
        self.assertFalse(reader.behind(heads))
