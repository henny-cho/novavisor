"""Answering for part of the history, at the resolution asked for.

The summary throws away the ring's order and a window request gets it back: the records while there are
no more than the caller takes, and the density of all of them beyond that, so nothing is truncated.
"""

from __future__ import annotations

import asyncio
import itertools
import json
import threading
import time
import unittest
from unittest import mock

from novakit.services.workbench import client, events, trace
from novakit.services.workbench.protocol import PROTOCOL_VERSION, Kind
from novakit.services.workbench.server import interleaved
from tests.support import bridge as support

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


class ClientOwnershipTest(unittest.TestCase):
    class Socket:
        def __init__(self, speaks: int = PROTOCOL_VERSION):
            self.speaks = speaks
            self.request_id = ""
            self.sent = False

        def send(self, payload: str) -> None:
            self.request_id = json.loads(payload)["request_id"]

        def recv(self, timeout: float):
            del timeout
            if self.sent:
                raise TimeoutError
            self.sent = True
            record = {"event": "trap", "cpu": 0, "ts": 0}
            return json.dumps([
                {
                    "v": self.speaks,
                    "seq": 7,
                    "topic": "life",
                    "kind": "event",
                    "data": {"event": "uplink-rejected", "reason": "cmd: said to everyone"},
                },
                {
                    "v": self.speaks,
                    "topic": "records",
                    "kind": "snapshot",
                    "reply_to": self.request_id,
                    "data": {"window": {"from": 0, "n": 1}, "records": [record]},
                },
            ])

    def test_the_terminal_client_consumes_only_its_answer(self):
        records_, dense = client._records(self.Socket(), 0, 10, 10, itertools.count(1))

        self.assertEqual(len(records_), 1)
        self.assertEqual(dense, 0)

    def test_a_bridge_of_another_version_is_said_and_not_read(self):
        with self.assertRaisesRegex(RuntimeError, f"speaks protocol {PROTOCOL_VERSION + 1}, "):
            client._records(self.Socket(PROTOCOL_VERSION + 1), 0, 10, 10, itertools.count(1))


class WindowRequestTest(unittest.IsolatedAsyncioTestCase):
    """The uplink, against a bridge whose history is seeded directly."""

    def bridge(self, stamps=range(0, 100)):
        # No UI root and no phase: a window is answered from the history
        # alone, which is why its handler asks the session for nothing.
        bridge = support.bridge(trace_history=4096)
        bridge._history.append(records(stamps))
        bridge.store.drain()
        return bridge

    async def answer(self, bridge, **request) -> dict:
        """The reply, once the worker that built it is done.

        A window is answered off the loop, so the call that asks for one
        returns before the answer exists.
        """
        support.ask(bridge, json.dumps({
            "topic": "trace",
            "data": {"op": "window", **request},
            "request_id": "window:1",
        }))
        await bridge.settled()
        frames = support.heard(bridge)
        replies = [f for f in frames if f["topic"] == "trace" and f["kind"] == "snapshot"]
        self.assertEqual(len(replies), 1, f"expected one reply, got {frames}")
        return replies[0]["data"]

    async def rejection(self, bridge, **request) -> str:
        support.ask(bridge, json.dumps({
            "topic": "trace",
            "data": {"op": "window", **request},
            "request_id": "window:2",
        }))
        await bridge.settled()
        reasons = [
            f["data"]["reason"]
            for f in support.heard(bridge)
            if f["data"].get("event") == "uplink-rejected"
        ]
        self.assertEqual(len(reasons), 1)
        return reasons[0]

    async def test_a_narrow_window_carries_the_records_and_only_those(self):
        """Once the records fit they are sent, and a histogram of them
        is a loop the client already has the data for. Sending both put
        1200 mostly-zero buckets beside four marks."""
        data = await self.answer(self.bridge(), **{"from": 10, "to": 19, "buckets": 100})
        self.assertEqual(data["window"]["n"], 10)
        self.assertEqual(data["cols"]["ts"], list(range(10)))
        self.assertNotIn("hist", data)

    async def test_a_wide_window_carries_density_and_no_marks(self):
        """More points than pixels is a density. The reader narrows the
        window to see marks, which is what dragging one is for."""
        data = await self.answer(self.bridge(), **{"from": 0, "to": 99, "buckets": 10})
        self.assertNotIn("cols", data)
        self.assertEqual(sum(data["hist"]["trap"]), 100, "a wide window still counts all of it")

    async def test_a_caller_with_few_columns_may_still_take_the_records(self):
        """The strip asks for the quarter second since it last asked, a sliver of its width. It wants those
        records whatever the sliver's width, and where there are too many, no finer a density than it draws."""
        asked = {"from": 0, "to": 99, "buckets": 10}
        listed = await self.answer(self.bridge(), **asked, limit=100)
        self.assertEqual(listed["cols"]["ts"], list(range(100)))
        counted = await self.answer(self.bridge(), **asked, limit=99)
        self.assertEqual(counted["hist"]["trap"], [10] * 10)

    async def test_the_answer_states_the_horizon_it_was_taken_from(self):
        data = await self.answer(self.bridge(), **{"from": 0, "to": 99})
        self.assertEqual(data["span"]["n"], 100)
        self.assertFalse(data["span"]["full"])

    async def test_an_event_filter_narrows_what_comes_back(self):
        bridge = self.bridge()
        bridge._history.append(records([200], BIND))
        support.heard(bridge)
        data = await self.answer(bridge, **{"from": 0, "to": 500, "events": ["vgic.bind"]})
        self.assertEqual(data["window"]["n"], 1)
        self.assertEqual(data["cols"]["code"], [BIND])

    async def test_a_filter_applies_to_the_density_too(self):
        bridge = self.bridge()
        bridge._history.append(records([200], BIND))
        support.heard(bridge)
        data = await self.answer(bridge, **{"from": 0, "to": 500, "events": ["trap"], "buckets": 4})
        self.assertEqual(set(data["hist"]), {"trap"})
        self.assertEqual(sum(data["hist"]["trap"]), 100)

    async def test_an_absurd_resolution_is_refused_not_quietly_reduced(self):
        """The response arrays are as long as this number, and a caller
        that asked for a million columns has misunderstood something."""
        for name in ("buckets", "limit"):
            with self.subTest(name=name):
                self.assertIn(name, await self.rejection(self.bridge(), **{name: 10**6}))

    async def records(self, bridge, **request) -> list[dict]:
        support.ask(bridge, json.dumps({"topic": "records", "data": request, "request_id": "records:1"}))
        await bridge.settled()
        return [frame for frame in support.heard(bridge) if frame.get("reply_to") == "records:1"]

    async def test_a_stretch_is_answered_as_what_its_records_say(self):
        """Decoded where the terminal's are, so a page needs no layout; a timer goes by the image's name for it."""
        bridge = self.bridge(stamps=[])
        late = events.BY_ID["timer.late"].code
        bridge._history.append([
            trace.Record(ts=10, code=TRAP, cpu=1, a=0x24 | 5 << 16, b=0x9200_0046, c=0xFFFF_8000_1234_5678),
            trace.Record(ts=10, code=late, cpu=0, a=0, b=4, c=0x4008_0040),
            trace.Record(ts=11, code=TRAP, cpu=0, a=0, b=0, c=0),
        ])
        bridge.store.set_topology(bridge.store.topology | {"timers": {"0x40080040": "g_slice[1]"}})
        support.heard(bridge)
        [frame] = await self.records(bridge, **{"from": 10, "to": 10})
        self.assertEqual((frame["topic"], frame["src"]), ("records", "T"))
        self.assertEqual(frame["data"], {
            "window": {"from": 10, "to": 10, "n": 2},
            "records": [
                {"event": "trap", "cpu": 1, "ts": 10, "ec": 0x24, "slot": 5,
                 "esr": "0x92000046", "far": "0xffff800012345678"},
                {"event": "timer.late", "cpu": 0, "ts": 10, "ticks": 6, "timer": "g_slice[1]"},
            ],
        })

    async def test_more_records_than_asked_for_are_counted_and_not_sent(self):
        [frame] = await self.records(self.bridge(), **{"from": 0, "to": 99, "limit": 99})
        self.assertEqual(frame["data"], {"window": {"from": 0, "to": 99, "n": 100}})
        for request in ({"limit": 0}, {"limit": "x"}, {"from": 9, "to": 1}):
            with self.subTest(request=request):
                [frame] = await self.records(self.bridge(), **request)
                self.assertEqual(frame["data"]["event"], "uplink-rejected")

    async def test_a_backwards_window_is_refused(self):
        self.assertIn(
            "ends before", await self.rejection(self.bridge(), **{"from": 50, "to": 10})
        )

    async def test_an_unknown_op_is_refused_rather_than_guessed(self):
        bridge = self.bridge()
        support.ask(bridge, '{"topic":"trace","data":{"op":"everything"},"request_id":"window:3"}')
        await bridge.settled()
        reasons = [
            f["data"].get("reason")
            for f in support.heard(bridge)
            if f["data"].get("event") == "uplink-rejected"
        ]
        self.assertEqual(len(reasons), 1)
        self.assertIn("unknown op", reasons[0])

    async def test_asking_before_anything_ran_answers_empty(self):
        """A client may ask at any time; an empty history is an answer,
        not a fault."""
        bridge = self.bridge(stamps=[])
        data = await self.answer(bridge, **{"from": 0, "to": 10})
        self.assertEqual(data["window"]["n"], 0)
        self.assertEqual(data["cols"]["ts"], [])

    async def test_one_connection_keeps_one_worker_and_only_the_latest_replacement(self):
        from novakit.services.workbench import server

        bridge = self.bridge()
        connection = object()
        support.join(bridge, connection)
        active = 0
        peak = 0
        calls = []
        lock = threading.Lock()

        def build(_packed, _span, first, last, _buckets, _limit, _wanted):
            nonlocal active, peak
            with lock:
                active += 1
                peak = max(peak, active)
                calls.append(first)
            time.sleep(0.02)
            with lock:
                active -= 1
            return {"window": {"from": first, "to": last, "n": 0}, "cols": {}}

        with mock.patch.object(server, "_window_payload", side_effect=build):
            for index in range(3):
                bridge._dispatcher.handle(
                    json.dumps({
                        "topic": "trace",
                        "data": {"op": "window", "from": index, "to": 10},
                        "request_id": f"burst:{index}",
                    }),
                    connection,
                )
            await bridge.settled()

        frames = support.heard(bridge, connection)
        replies = [frame["reply_to"] for frame in frames if frame["topic"] == "trace"]
        rejected = [
            frame["reply_to"]
            for frame in frames
            if frame["data"].get("event") == "uplink-rejected"
        ]
        self.assertEqual(calls, [0, 2])
        self.assertEqual(peak, 1)
        self.assertEqual(replies, ["burst:0", "burst:2"])
        self.assertEqual(rejected, ["burst:1"])

    async def test_each_page_hears_its_own_answer_and_everyone_the_broadcast(self):
        from novakit.services.workbench import server

        bridge = self.bridge()
        slow, fast = object(), object()
        fast_answered = threading.Event()

        def build(_packed, _span, first, last, _buckets, _limit, _wanted):
            if first == 1:
                fast_answered.wait(5)
            return {"window": {"from": first, "to": last, "n": 0}, "cols": {}}

        def heard_by(page):
            return [
                (frame["reply_to"], frame["data"]["window"]["from"]) if "reply_to" in frame else frame["topic"]
                for frame in support.heard(bridge, page)
            ]

        with mock.patch.object(server, "_window_payload", side_effect=build):
            for page, first in ((slow, 1), (fast, 2)):
                support.join(bridge, page)
                bridge._dispatcher.handle(json.dumps({
                    "topic": "trace", "data": {"op": "window", "from": first, "to": 10}, "request_id": "1",
                }), page)
            async with asyncio.timeout(5):
                while not (first_heard := heard_by(fast)):
                    await asyncio.sleep(0.001)
            bridge.store.publish("sched.cpu", Kind.SNAPSHOT, {"values": []})
            fast_answered.set()
            await bridge.settled()

        self.assertEqual(first_heard, [("1", 2)])
        self.assertEqual(heard_by(slow), ["sched.cpu", ("1", 1)])
        self.assertEqual(heard_by(fast), ["sched.cpu"])

    def test_an_answer_keeps_its_place_among_the_broadcast(self):
        said = [{"seq": 4}, {"seq": 5}, {"seq": 6}]
        answers = [(3, {"reply_to": "1"}), (5, {"reply_to": "2"}), (5, {"reply_to": "3"}), (6, {"reply_to": "4"})]
        order = [frame.get("seq") or frame["reply_to"] for frame in interleaved(said, answers)]
        self.assertEqual(order, ["1", 4, 5, "2", "3", 6, "4"])
        self.assertEqual(interleaved([], answers), [frame for _, frame in answers])

    async def test_a_run_change_terminates_the_old_question_as_cancelled(self):
        from novakit.services.workbench import server

        bridge = self.bridge()

        def changes_run(*_args):
            support.relaunch(bridge)
            return {"window": {}, "cols": {}}

        with mock.patch.object(server, "_window_payload", side_effect=changes_run):
            support.ask(bridge, json.dumps({
                "topic": "trace",
                "data": {"op": "window", "from": 0, "to": 10},
                "request_id": "old-run:1",
            }))
            await bridge.settled()

        terminal = [
            frame
            for frame in support.heard(bridge)
            if frame.get("reply_to") == "old-run:1"
        ]
        self.assertEqual(len(terminal), 1)
        self.assertEqual(terminal[0]["data"]["event"], "query-cancelled")

    async def test_a_disconnected_question_publishes_no_orphaned_answer(self):
        from novakit.services.workbench import server

        bridge = self.bridge()
        connection = object()
        support.join(bridge, connection)
        started = threading.Event()
        release = threading.Event()

        def build(*_args):
            started.set()
            release.wait(1)
            return {"window": {}, "cols": {}}

        with mock.patch.object(server, "_window_payload", side_effect=build):
            bridge._dispatcher.handle(json.dumps({
                "topic": "trace",
                "data": {"op": "window", "from": 0, "to": 10},
                "request_id": "gone:1",
            }), connection)
            self.assertTrue(await asyncio.to_thread(started.wait, 1))
            del bridge._pages[connection]
            bridge._dispatcher.forget(connection)
            release.set()
            await bridge.settled()

        self.assertEqual(support.heard(bridge), [])

    async def test_a_third_question_supersedes_the_second_and_says_so(self):
        """One question per client per topic is answered at a time and one
        more waits. A third takes the waiting slot, and the one it
        displaced is refused by name — a client that dragged the window
        twice is otherwise left waiting for an answer nobody will build.
        """
        bridge = self.bridge()
        for number in (1, 2, 3):
            support.ask(bridge, json.dumps({
                "topic": "trace",
                "data": {"op": "window", "from": 0, "to": 9},
                "request_id": f"q-{number}",
            }))
        await bridge.settled()

        frames = support.heard(bridge)
        self.assertEqual(
            [frame["reply_to"] for frame in frames if frame["kind"] == "snapshot"],
            ["q-1", "q-3"],
        )
        self.assertEqual(
            [
                (frame["reply_to"], frame["data"]["reason"])
                for frame in frames
                if frame["data"].get("event") == "uplink-rejected"
            ],
            [("q-2", "trace: superseded by a newer request")],
        )
