"""Whether a run's totals are all of it, and how the answer is reached.

A ring misses before the reader attaches and when the writer laps it (both become gap records),
and at the end when the producer dies holding counts, with no record to follow; `flush_held` and
`drain_to_head` close that last case. The region is `trace_test`'s, the layout the reader reads.
"""

from __future__ import annotations

import asyncio  # noqa: TID251 — the boundaries under test are loop callbacks
import time
import unittest
from pathlib import Path
from unittest import mock

from novakit.machine import events, trace
from novakit.services.workbench import recording, server, trace_drain
from novakit.services.workbench.session import Deps, Prepared, Session, Target
from tests.machine.trace_test import BIND, Region
from tests.support import bridge as support
from tests.workbench.session_test import FakeLive, deps_for, scenario, store

LATE = events.BY_ID["timer.late"].code


class RecordedTotalsTest(unittest.TestCase):
    def test_a_recording_answers_both_questions_from_one_ledger(self):
        run = recording.Recording(
            directory=Path("nowhere"),
            meta={"producer_dead": True, "tail_drained": True},
            records=[trace.Record(ts=ts, code=LATE, cpu=0, a=0, b=due, c=1) for ts, due in ((110, 100), (230, 200))],
        )
        self.assertIs(run.totals(), run.ledger.sealed)
        self.assertEqual(run.totals().latency, {(LATE, 1): 30})
        self.assertEqual(run.latency((LATE, 1), 500), 10)


class SealedWireTest(unittest.TestCase):
    """What a sealed run says on the wire, to whoever was there and to a page that joins later."""

    def totals(self) -> trace.RunTotals:
        book = trace.RunLedger()
        book.consume(
            [trace.Record(ts=ts, code=LATE, cpu=0, a=0, b=ts - 20, c=1) for ts in (100, 200)]
        )
        return book.seal(producer_dead=True, tail_drained=True)

    def test_the_frame_carries_the_quantile_and_the_clock_it_is_in(self):
        """Ticks alone would need a second frame joined against them."""
        made = support.bridge()
        made._history.freq_hz = 1_000_000
        made.store.adopt_topology({"timers": {"0x1": "g_slice[0]"}})
        with mock.patch.object(made._trace_service, "drain_to_head", return_value=self.totals()):
            made.finalize_run(4, True)
        (said,) = made.store.drain()
        self.assertIn(said, made._connect_payload())
        data = said["data"]
        self.assertEqual(data["run_id"], 4)
        self.assertEqual(data["freq_hz"], 1_000_000)
        self.assertEqual(data["rows"], [
            {"event": "timer.late", "by": {"timer": "g_slice[0]"}, "count": 2, "p99_9": 20}])


class _Drain(trace_drain.TraceDrain):
    """A drain wired to a region and nothing else.

    Only the collaborators `drain_to_head` touches are real; the rest
    would drag a whole bridge in to answer a question about a ring.
    """

    def __init__(self, reader: trace.TraceReader | None, *, has_tracing: bool = True):
        self.tracer = reader
        self.ledger = trace.RunLedger()
        self.consumed: list[trace.Record] = []
        self.attached = 0
        self._has_tracing = has_tracing

    def _image_has_tracing(self) -> bool:
        return self._has_tracing

    def attach(self) -> bool:
        self.attached += 1
        return self.tracer is not None

    def consume(self, records: list[trace.Record]) -> None:
        self.consumed.extend(records)
        self.ledger.consume(records)

    def pump(self) -> bool:
        if self.tracer is None:
            return False
        self.consume(self.tracer.drain())
        return bool(self.tracer.pending())


class DrainToHeadTest(unittest.TestCase):
    """What the end of a run seals, and what it refuses to claim."""

    def setUp(self):
        self.region = Region(rings=1)
        self.addCleanup(self.region.cleanup)

    def test_an_unconfirmed_stop_seals_incomplete_without_reading(self):
        """The heads only stop moving when the writer does."""
        reader = self.region.reader()
        self.addCleanup(reader.close)
        drain = _Drain(reader)
        totals = drain.drain_to_head(producer_dead=False)
        self.assertFalse(totals.complete)
        self.assertFalse(totals.tail_drained)
        self.assertEqual(drain.consumed, [])

    def test_a_clean_tail_drains_and_seals_complete(self):
        self.region.emit(0, ts=1, code=BIND)
        self.region.emit(0, ts=2, code=BIND)
        self.region.flush()
        reader = self.region.reader()
        self.addCleanup(reader.close)
        totals = _Drain(reader).drain_to_head(producer_dead=True)
        self.assertTrue(totals.tail_drained)
        self.assertTrue(totals.complete)
        self.assertEqual(sum(totals.events.values()), 2)

    def test_a_held_loss_reaches_the_ledger_through_the_one_consume_path(self):
        """Recovered in full, and still not a complete run.

        tail_drained says every raw fact was collected; complete says
        none was missing. A terminal gap is the case where those differ.
        """
        reader = self.region.reader()
        self.addCleanup(reader.close)
        drain = _Drain(reader)
        # The state a lapped ring leaves behind when no record survived to
        # close the hole. Set directly: arranging it through the writer
        # would test the drain's lapping arithmetic, which trace_test owns.
        reader._pending[0] = 4
        totals = drain.drain_to_head(producer_dead=True)
        self.assertTrue(totals.tail_drained)
        self.assertEqual(totals.lost, 4)
        self.assertFalse(totals.complete)
        self.assertTrue(any(record.code == trace.GAP_CODE for record in drain.consumed))

    def test_a_deadline_that_cannot_be_met_seals_incomplete_and_returns(self):
        reader = self.region.reader()
        self.addCleanup(reader.close)
        drain = _Drain(reader)
        # A writer that never stops: behind() is always true, so only the
        # deadline can end the loop.
        with mock.patch.object(trace.TraceReader, "behind", return_value=True):
            started = time.monotonic()
            with mock.patch.object(trace_drain, "TAIL_DEADLINE_S", 0.05):
                totals = drain.drain_to_head(producer_dead=True)
            elapsed = time.monotonic() - started
        self.assertFalse(totals.tail_drained)
        self.assertFalse(totals.complete)
        self.assertLess(elapsed, 2.0, "the deadline bounds the wait")

    def test_an_unattachable_reader_retries_once_then_seals_without_raising(self):
        drain = _Drain(None, has_tracing=True)
        totals = drain.drain_to_head(producer_dead=True)
        self.assertEqual(drain.attached, 1)
        self.assertFalse(totals.absent, "the image has a ring; failing to read it is a loss")
        self.assertFalse(totals.complete)

    def test_an_image_without_tracing_seals_absent_not_incomplete(self):
        totals = _Drain(None, has_tracing=False).drain_to_head(producer_dead=True)
        self.assertTrue(totals.absent)
        self.assertFalse(totals.complete)


class RunBoundaryTest(unittest.IsolatedAsyncioTestCase):
    """Every way a run can end reports it, and it is sealed once.

    The bridge stopping the machine, a target replacing it, the machine
    exiting on its own, the scenario that judged it ending: a reader that
    only heard about one would drain a live ring or none.
    """

    def session_with(self, live) -> tuple[Session, list[tuple[int, bool]]]:
        session = Session(store(), deps_for(live))
        ended: list[tuple[int, bool]] = []
        session.on_run_end = lambda run, dead: ended.append((run, dead))
        return session, ended

    def fresh_machines(self) -> tuple[Session, list[tuple[int, bool]], list[FakeLive]]:
        """A session that launches a new machine each time, as the real one does."""
        machines: list[FakeLive] = []

        def launch(_command):
            live = FakeLive()
            machines.append(live)
            self.addCleanup(live.terminate)
            return live

        def prepare(target: Target, _into) -> Prepared:
            return Prepared(scenario(), {"demo": target.demo})

        session = Session(store(), Deps(prepare=prepare, launch=launch))
        ended: list[tuple[int, bool]] = []
        session.on_run_end = lambda run, dead: ended.append((run, dead))
        return session, ended, machines

    async def running(self, live) -> tuple[Session, list[tuple[int, bool]]]:
        session, ended = self.session_with(live)
        await session.select(Target(demo="10_console_mux"))
        return session, ended

    async def test_stopping_the_bridge_reports_the_end_with_the_confirmation(self):
        live = FakeLive()
        session, ended = await self.running(live)
        self.assertTrue(await session.stop())
        self.assertEqual(ended, [(session.state.machine.run_id, True)])

    async def test_replacing_the_target_reports_the_run_it_ended(self):
        session, ended, _ = self.fresh_machines()
        await session.select(Target(demo="10_console_mux"))
        first = session.state.machine.run_id
        await session.select(Target(demo="01_hello"))
        self.assertIn((first, True), ended)
        self.assertNotEqual(session.state.machine.run_id, first)

    async def test_a_machine_exiting_on_its_own_reports_the_end(self):
        live = FakeLive()
        session, ended = await self.running(live)
        run = session.state.machine.run_id
        live.peer.close()  # EOF on the pty: the natural-exit path
        for _ in range(200):
            if ended:
                break
            await asyncio.sleep(0.01)
        self.assertEqual(ended, [(run, True)])

    async def test_stopping_a_session_that_never_ran_reports_nothing(self):
        live = FakeLive()
        self.addCleanup(live.terminate)
        session, ended = self.session_with(live)
        self.assertTrue(await session.stop(), "no writer to outlive the reader")
        self.assertEqual(ended, [])

    async def test_a_child_that_survives_termination_is_not_confirmed_dead(self):
        live = FakeLive()
        self.addCleanup(live.terminate)
        live.terminate = lambda: False  # SIGKILL did not take
        session, ended = await self.running(live)
        self.assertFalse(await session.stop())
        self.assertEqual(ended, [(session.state.machine.run_id, False)])


class SealOnceTest(unittest.TestCase):
    """A run's totals are decided by whichever boundary arrives first."""

    def sealing(self) -> tuple[server.Bridge, mock.Mock]:
        made = support.bridge()
        totals = trace.RunLedger().seal(producer_dead=True, tail_drained=True)
        drain = mock.patch.object(made._trace_service, "drain_to_head", return_value=totals)
        return made, self.enterContext(drain)

    def test_the_second_boundary_is_handed_what_the_first_found(self):
        bridge, drain = self.sealing()
        self.assertIs(bridge.finalize_run(3, True), bridge.finalize_run(3, False))
        drain.assert_called_once_with(True)

    def test_a_different_run_is_sealed_on_its_own(self):
        bridge, drain = self.sealing()
        bridge.finalize_run(1, True)
        bridge.finalize_run(2, True)
        self.assertEqual(drain.call_count, 2)


if __name__ == "__main__":
    unittest.main()
