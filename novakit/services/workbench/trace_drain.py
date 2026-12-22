"""Drain firmware trace rings and dynamically pace turnaround budgets."""

from __future__ import annotations

import asyncio  # noqa: TID251 — the event loop lives here
import time
from collections.abc import Callable
from typing import TYPE_CHECKING

from . import trace
from .protocol import Kind, LifeEvent, Phase, Src, Topic
from .regions import LayoutMismatch, NotYet

if TYPE_CHECKING:
    from .history import History
    from .recording import Recorder
    from .session import Session
    from .store import StateStore

# The trace loop's period: the interval that has to fit inside the ring
# depth, set by the peak fill rather than the average, since a guest boot
# bursts to tens of times the run's mean rate. An idle look costs two
# eight-byte reads, because the drain is skipped when nothing is waiting.
TRACE_DRAIN_SECONDS = 0.005
# How often to look when there is no reader to feed.
POLL_INTERVAL_SECONDS = 0.05
# What one drain may cost the loop it runs on. Stated as a duration
# because that is the thing at stake: a record count would encode how
# fast this machine decodes one, and the ring depth such a count would
# have been chosen against has already moved by sixty-four times once.
TRACE_TURN_SECONDS = 0.008
# Where the allowance starts and how low it may fall. A floor can only
# make a turn shorter than the budget, never longer, so it cannot bring
# back the stall it is here to prevent.
TRACE_DRAIN_FLOOR = 64
# How long the tail drain waits for cursors to reach heads that have
# stopped moving. Sized well above the work — a full ring at the measured
# decode rate is tens of milliseconds — because exceeding it means the
# heads were not still after all, which is a wrong answer, not a slow one.
TAIL_DEADLINE_S = 2.0


class TraceDrain:
    """Manages trace ring attachment, draining, and dynamic pacing."""

    def __init__(
        self,
        store: StateStore,
        history_fn: Callable[[], History],
        session: Session,
        recorder: Recorder | None,
        board_numbers_fn: Callable[[], dict[str, int]],
        image_has_tracing_fn: Callable[[], bool],
    ) -> None:
        self.store = store
        self._get_history = history_fn
        self.session = session
        self.recorder = recorder
        self._board_numbers = board_numbers_fn
        self._image_has_tracing = image_has_tracing_fn

        self.tracer: trace.TraceReader | None = None
        # The run the history and the ledger hold, and the run whose rings broke.
        self.tracer_run: int | None = None
        self.failed_run: int | None = None
        self.ledger = trace.RunLedger()
        self.budget: trace.Budget | None = None
        self.drain_limit = TRACE_DRAIN_FLOOR
        self.trace_state = ""

    @property
    def history(self) -> History:
        return self._get_history()

    def drop(self) -> None:
        """Let go of the rings; the records they gave stay until the next run."""
        if self.tracer is not None:
            self._close()
            self.set_trace_state("inactive" if self.session.phase is Phase.RUNNING else "")

    def fail(self, error: Exception) -> None:
        """End this run's trace where its rings stopped reading."""
        self.failed_run = self.session.run_id
        self._close()
        self.set_trace_state("failed", reason=str(error))

    def _close(self) -> None:
        tracer, self.tracer = self.tracer, None
        self.budget = None
        if tracer is not None:
            tracer.close()

    def set_trace_state(self, state: str, **detail) -> None:
        if state == self.trace_state:
            return
        self.trace_state = state
        self.store.announce(LifeEvent.TRACE, {"state": state, **detail}, replay=False)

    def attach(self) -> bool:
        """This run's trace reader, opened once the header is formatted."""
        session = self.session
        if session.surfaces is None:
            return False
        if self.tracer_run != session.run_id:
            self.drop()
            # A new machine's timestamps are a new epoch.
            self.history.reset()
            self.ledger = trace.RunLedger()
            self.tracer_run = session.run_id
        if self.tracer is not None:
            return True
        if self.failed_run == session.run_id:
            return False
        board = self._board_numbers()
        try:
            self.tracer = trace.TraceReader(
                session.surfaces.shm_path,
                board["NOVA_BOARD_PHYS_RAM_BASE"],
                board["NOVA_BOARD_TRACE_PA"],
                board["NOVA_BOARD_TRACE_SIZE"],
            )
        except NotYet as error:
            self.set_trace_state(
                "waiting" if self._image_has_tracing() else "none", reason=str(error)
            )
            return False
        except LayoutMismatch as error:
            self.set_trace_state("mismatch", reason=str(error))
            return False

        hist = self.history
        hist.freq_hz = self.tracer.geometry.freq_hz
        self.budget = trace.Budget(
            self.tracer.geometry.capacity, self.tracer.geometry.freq_hz
        )
        self.drain_limit = TRACE_DRAIN_FLOOR
        if self.recorder is not None:
            self.recorder.note(freq_hz=self.tracer.geometry.freq_hz)

        self.set_trace_state(
            "active",
            early=self.tracer.geometry.early,
            rings=self.tracer.geometry.rings,
            capacity=self.tracer.geometry.capacity,
            region_bytes=board["NOVA_BOARD_TRACE_SIZE"],
        )
        self.session.regrade_paths(tracing=True)
        return True

    def pump(self) -> bool:
        """Drain the rings once and publish the per-path summary with span and budget.

        Returns whether records still wait, the caller's cue to come straight back. Records, holes included,
        go to the history rather than the wire.
        """
        if not self.attach() or self.tracer is None or self.budget is None:
            return False
        arrived = time.monotonic()
        waiting = self.tracer.pending()
        records = self.tracer.drain(limit=self.drain_limit) if waiting else []
        self.budget.looked(records, arrived)
        if not records:
            return False
        self.consume(records)
        self.store.publish(
            Topic.TRACE,
            Kind.EVENT,
            trace.summarise(records)
            | {
                "span": self.history.span().as_dict(),
                "budget": self.budget.as_dict(),
            },
            src=Src.TRACE,
        )
        self.pace(time.monotonic() - arrived, capped=waiting > self.drain_limit)
        return bool(self.tracer.pending())

    def newest_ts(self) -> int | None:
        """The last record's clock, or None without a ring to read."""
        return None if self.tracer is None else self.tracer.newest_ts()

    def consume(self, records: list[trace.Record]) -> None:
        """The one way a record reaches history, the recording and the ledger.

        Both the periodic drain and the terminal flush go through here, so
        a record the run ended on is counted exactly like every other.
        """
        if not records:
            return
        self.history.append(records)
        self.ledger.consume(records)
        if self.recorder is not None:
            self.recorder.drained(records)

    def drain_to_head(self, producer_dead: bool) -> trace.RunTotals:
        """Drain what the rings still hold once the producer is confirmed gone, then seal the run.

        Without that confirmation, or with no reader to attach, it seals incomplete rather than raising; once
        drained to the head or to `TAIL_DEADLINE_S`, held losses are flushed as gap records.
        """
        if not producer_dead:
            return self.ledger.seal(producer_dead=False, tail_drained=False)
        try:
            return self._drain_tail()
        except (OSError, ValueError) as error:
            self.fail(error)
            return self.ledger.seal(producer_dead=True, tail_drained=False)

    def _drain_tail(self) -> trace.RunTotals:
        if self.tracer is None and not self.attach():
            # No ring in the image is not a failed measurement; no ring
            # where one was expected is.
            return self.ledger.seal(
                producer_dead=True, tail_drained=False, absent=not self._image_has_tracing()
            )
        deadline = time.monotonic() + TAIL_DEADLINE_S
        heads = self.tracer.snapshot_heads()
        while self.tracer.behind(heads) and time.monotonic() < deadline:
            self.pump()
        self.consume(self.tracer.flush_held())
        return self.ledger.seal(
            producer_dead=True, tail_drained=not self.tracer.behind(heads)
        )

    def pace(self, took: float, capped: bool) -> None:
        """Move the allowance so a turn keeps landing inside its budget."""
        if self.tracer is None:
            return
        if took > TRACE_TURN_SECONDS:
            self.drain_limit = max(TRACE_DRAIN_FLOOR, self.drain_limit // 2)
        elif capped and took < TRACE_TURN_SECONDS / 2:
            self.drain_limit = min(self.tracer.geometry.capacity, self.drain_limit * 2)

    async def loop(self) -> None:
        """Drain the firmware's rings on the T layer's own clock."""
        try:
            behind = False
            while True:
                hurry = self.tracer is not None or self.trace_state in ("", "waiting")
                if behind:
                    await asyncio.sleep(0)
                else:
                    await asyncio.sleep(
                        TRACE_DRAIN_SECONDS if hurry else POLL_INTERVAL_SECONDS
                    )
                if self.session.phase is not Phase.RUNNING:
                    behind = False
                    continue
                try:
                    behind = self.pump()
                except (OSError, ValueError) as error:
                    behind = False
                    self.fail(error)
        finally:
            self.drop()
