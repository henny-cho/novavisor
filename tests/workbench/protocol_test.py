"""Envelope, batching, and static-file contracts of the bridge."""

from __future__ import annotations

import asyncio  # noqa: TID251 — a query's handler is a coroutine
import json
import tempfile
import unittest
from pathlib import Path

from novakit.services.workbench import protocol, static
from novakit.services.workbench.dispatcher import Dispatcher, Handler
from novakit.services.workbench.regions import NotYet, Refused
from novakit.services.workbench.state import Act
from novakit.services.workbench.store import FrameWindow, StateStore
from tests.support import bridge as support


class FakeClock:
    def __init__(self):
        self.value = 0

    def monotonic_ns(self):
        return self.value

def envelopes(clock: FakeClock | None = None) -> protocol.Envelopes:
    return protocol.Envelopes(protocol.Clock((clock or FakeClock()).monotonic_ns))


class EnvelopeTest(unittest.TestCase):
    def test_shape_sequence_and_time_axis(self):
        clock = FakeClock()
        clock.value = 1_000
        factory = envelopes(clock)  # ts anchors at construction
        clock.value = 3_500
        first = factory.make(protocol.Topic.CONSOLE, protocol.Kind.EVENT, {"vm": 0})
        second = factory.make(
            protocol.Topic.EV,
            protocol.Kind.EVENT,
            {},
            src=protocol.Src.SERIAL,
        )

        self.assertEqual(
            first,
            {
                "v": protocol.PROTOCOL_VERSION,
                "seq": 1,
                "topic": "console",
                "kind": "event",
                "ts": 2_500,
                "src": "bridge",
                "data": {"vm": 0},
            },
        )
        self.assertEqual((second["seq"], second["src"]), (2, "serial"))

    def test_encode_is_always_an_array(self):
        frame = envelopes().make(protocol.Topic.LIFE, protocol.Kind.EVENT, {"event": "booted"})
        decoded = json.loads(protocol.encode([frame]))
        self.assertIsInstance(decoded, list)
        self.assertEqual(decoded, [frame])
        self.assertEqual(json.loads(protocol.encode([])), [])


class UplinkTest(unittest.TestCase):
    def test_every_topic_a_client_may_send_reaches_its_own_handler(self):
        """Acceptance and dispatch are one table, so no accepted topic can fall through and be refused as malformed."""
        reached = []
        accepted = [handler.topic for handler in support.bridge()._handlers()]
        handlers = tuple(
            Handler(topic, lambda request, own=topic: reached.append((own, request.topic, request.asker.request_id)))
            for topic in accepted
        )
        refused = []
        dispatcher = Dispatcher(
            handlers, require=lambda _act: None, is_live=lambda _request: True,
            reject=lambda _asker, reason: refused.append(reason), cancel=lambda *_: None, spawn=lambda _: None,
        )
        for topic in protocol.Topic:
            dispatcher.handle(json.dumps({"topic": topic, "data": {}, "request_id": f"{topic}:1"}), object())
        self.assertCountEqual(reached, [(topic, topic, f"{topic}:1") for topic in accepted])
        self.assertEqual(len(refused), len(protocol.Topic) - len(accepted))

    def test_an_act_the_session_refuses_never_reaches_its_handler(self):
        def require(act):
            raise Refused(f"not {act.value} now")

        reached, refused = [], []
        dispatcher = Dispatcher(
            (Handler(protocol.Topic.STOP, reached.append, Act.STOP),
             Handler(protocol.Topic.CURSOR, reached.append, Act.SEEK, query=True)),
            require=require, is_live=lambda _request: True,
            reject=lambda asker, reason: refused.append((asker.request_id, reason)), cancel=lambda *_: None, spawn=reached.append,
        )
        for topic in ("stop", "cursor"):
            dispatcher.handle(json.dumps({"topic": topic, "data": {}, "request_id": f"{topic}:1"}), object())
        self.assertEqual(reached, [])
        self.assertEqual(refused, [("stop:1", "stop: not stop now"), ("cursor:1", "cursor: not seek now")])

    def test_a_refusal_gives_its_reason_and_a_defect_says_it_is_one(self):
        told = []

        def says(error, query):
            def handler(_request):
                raise error

            async def question(_request):
                raise error

            dispatcher = Dispatcher(
                (Handler(protocol.Topic.PROBE, question if query else handler, query=query),),
                require=lambda _act: None, is_live=lambda _request: True,
                reject=lambda _asker, reason: told.append(reason), cancel=lambda *_: None, spawn=asyncio.run,
            )
            dispatcher.handle('{"topic":"probe","data":{},"request_id":"probe:1"}', object())
            return told.pop()

        for query in (False, True):
            with self.subTest(query=query):
                self.assertEqual(says(Refused("no regime 'x'"), query), "probe: no regime 'x'")
                self.assertEqual(says(NotYet("no RAM file"), query), "probe: no RAM file")
                self.assertEqual(says(KeyError("regimes"), query), "probe: internal failure: KeyError: 'regimes'")
                self.assertEqual(says(ValueError("bad"), query), "probe: internal failure: ValueError: bad")

    def test_a_number_out_of_a_request_is_taken_as_it_is_or_refused(self):
        self.assertEqual(protocol.number({"n": 5}, "n", 1, 1, 9), 5)
        self.assertEqual(protocol.number({}, "n", 1, 1, 9), 1)
        self.assertEqual(protocol.number({"n": 0.5}, "n", 0, 0, 9, whole=False), 0.5)
        for value, whole in ((True, True), (True, False), (2.0, True), ("5", True), (None, True), (0, True), (10, True),
                             (float("nan"), False), (float("inf"), False)):
            with self.subTest(value=value, whole=whole), self.assertRaisesRegex(Refused, "^n must be"):
                protocol.number({"n": value}, "n", 1, 1, 9, whole=whole)
        with self.assertRaisesRegex(Refused, "^n must be a whole number, not None$"):
            protocol.number({}, "n")

    def test_data_defaults_to_an_empty_object(self):
        self.assertEqual(
            protocol.parse_uplink(
                '{"topic":"uart","request_id":"test:2"}',
                frozenset({protocol.Topic.UART}),
            ).data,
            {},
        )

    def test_identified_rejections(self):
        accepted = frozenset({protocol.Topic.UART})
        for text in (
            '{"topic":"console","data":{},"request_id":"test:3"}',
            '{"topic":"target","data":{},"request_id":"test:3"}',
            '{"topic":"nope","data":{},"request_id":"test:3"}',
            '{"topic":[],"data":{},"request_id":"test:3"}',
            '{"topic":"uart","data":[1],"request_id":"test:3"}',
        ):
            with self.subTest(text=text):
                with self.assertRaises(protocol.UplinkError):
                    protocol.parse_uplink(text, accepted)

    def test_requests_without_a_safe_identity_are_protocol_errors(self):
        accepted = frozenset({protocol.Topic.UART})
        for text in (
            "not json",
            "[1,2]",
            '{"topic":"uart"}',
            '{"topic":"uart","request_id":""}',
            '{"topic":"uart","request_id":"spaces are unsafe"}',
            json.dumps({"topic": "uart", "request_id": "x" * 65}),
            "[" * 100_000,  # deeper than the parser recurses
            '{"n":' + "9" * 5000 + "}",  # more digits than int() takes
            '{"topic":"uart","data":{"bytes":"\\ud800"},"request_id":"x"}',  # half a surrogate pair
        ):
            with self.subTest(text=text):
                with self.assertRaises(protocol.ProtocolError):
                    protocol.parse_uplink(text, accepted)

    def test_only_the_bridges_own_page_may_connect(self):
        here = "127.0.0.1:8787"
        for origin, host, bound, admitted in (
            (None, here, "127.0.0.1", True),  # a terminal, which is no page
            (f"http://{here}", here, "127.0.0.1", True),
            ("http://localhost:9000", "localhost:9000", "127.0.0.1", True),  # a forwarded port
            ("http://evil.example", here, "127.0.0.1", False),
            ("http://127.0.0.1:3000", here, "127.0.0.1", False),
            ("null", here, "127.0.0.1", False),  # a sandboxed frame or a local file
            ("http://evil.example:8787", "evil.example:8787", "127.0.0.1", False),  # rebound DNS
            ("http://evil.example:8787", "evil.example:8787", "127.0.0.2", False),
            ("http://[", here, "127.0.0.1", False),
            ("http://[::1]:8787", "[::1]:8787", "::1", True),
            ("http://board.lan:8787", "board.lan:8787", "0.0.0.0", True),
        ):
            with self.subTest(origin=origin, host=host, bound=bound):
                self.assertIs(protocol.may_connect(origin, host, bound), admitted)

    def test_control_bytes_decode(self):
        self.assertEqual(protocol.decode_bytes("ping\n"), b"ping\n")
        self.assertEqual(protocol.decode_bytes("\u0014"), b"\x14")


class FrameWindowTest(unittest.TestCase):
    def test_overflow_sheds_console_first(self):
        window = FrameWindow(max_frames=2)
        factory = envelopes()
        life = factory.make(protocol.Topic.LIFE, protocol.Kind.EVENT, {"event": "booted"})
        console = factory.make(protocol.Topic.CONSOLE, protocol.Kind.EVENT, {"vm": 0})
        extra = factory.make(protocol.Topic.EV, protocol.Kind.EVENT, {})

        window.add(life)
        window.add(console)
        window.add(extra)

        self.assertEqual(window.drain(), [life, extra])
        self.assertEqual(window.dropped, 1)

    def test_overflow_without_console_sheds_oldest(self):
        window = FrameWindow(max_frames=1)
        factory = envelopes()
        first = factory.make(protocol.Topic.EV, protocol.Kind.EVENT, {"n": 1})
        second = factory.make(protocol.Topic.EV, protocol.Kind.EVENT, {"n": 2})

        window.add(first)
        window.add(second)

        self.assertEqual(window.drain(), [second])
        self.assertEqual(window.dropped, 1)

    def test_drain_clears(self):
        window = FrameWindow()
        window.add(envelopes().make(protocol.Topic.EV, protocol.Kind.EVENT, {}))
        self.assertEqual(len(window.drain()), 1)
        self.assertEqual(window.drain(), [])


class StateStoreTest(unittest.TestCase):
    def test_a_joiner_is_told_the_state_and_the_log_however_busy_the_run_was(self):
        store = StateStore(envelopes())
        said = [
            store.publish(protocol.Topic.LIFE, protocol.Kind.EVENT, {"event": "booted"}),
            store.publish(protocol.Topic.CONSOLE, protocol.Kind.EVENT, {"vm": 0, "text": "up"}),
            store.publish("ivc.page", protocol.Kind.SNAPSHOT, {"values": 1}),
        ]
        for value in range(10_000):
            store.publish("sched.cpu", protocol.Kind.SNAPSHOT, {"values": value})
            store.publish(protocol.Topic.TRACE, protocol.Kind.EVENT, {"span": {"to": value}})
            store.drain()
        told = store.connect_frames()[1:]
        self.assertEqual(told[:3], said)
        self.assertEqual([frame["data"] for frame in told[3:]], [{"values": 9999}, {"span": {"to": 9999}}])

    def test_a_joiner_hears_a_reading_and_what_followed_it_in_the_order_they_were_said(self):
        store = StateStore(envelopes())
        store.publish(protocol.Topic.LIFE, protocol.Kind.EVENT, {"event": "stopped"})
        store.publish(protocol.Topic.SYSREG, protocol.Kind.SNAPSHOT, {"values": {}, "changed": {}})
        store.publish(protocol.Topic.LIFE, protocol.Kind.EVENT, {"event": "resumed"})
        self.assertEqual([frame["seq"] for frame in store.connect_frames()[1:]], [1, 2, 3])

    def test_a_joiner_is_told_nothing_of_the_last_machine(self):
        store = StateStore(envelopes())
        store.set_topology({"demo": "next"})
        store.publish(protocol.Topic.CONSOLE, protocol.Kind.EVENT, {"vm": 0})
        store.publish("sched.cpu", protocol.Kind.SNAPSHOT, {"values": 1})
        store.forget_run()
        (world,) = store.connect_frames()
        self.assertEqual(world["data"], {"demo": "next"})

    def test_a_loss_that_outlives_the_machine_is_told_to_every_joiner_after(self):
        store = StateStore(envelopes())
        store.announce(protocol.LifeEvent.BOOTED)
        lost = store.announce(protocol.LifeEvent.RECORDING_FAILED, {"error": "disk full"})
        store.forget_run()
        self.assertEqual(store.connect_frames()[1:], [lost])

    def test_drain_reports_dropped_frames_once(self):
        store = StateStore(envelopes(), window=FrameWindow(max_frames=1))
        store.publish(protocol.Topic.CONSOLE, protocol.Kind.EVENT, {"vm": 0})
        store.publish(protocol.Topic.CONSOLE, protocol.Kind.EVENT, {"vm": 1})

        drained = store.drain()
        self.assertEqual(drained[-1]["topic"], "life")
        self.assertEqual(drained[-1]["data"], {"event": "frames-dropped", "count": 1})
        self.assertEqual(store.drain(), [])

    def test_dropped_notice_survives_into_replay(self):
        store = StateStore(envelopes(), window=FrameWindow(max_frames=1))
        store.publish(protocol.Topic.CONSOLE, protocol.Kind.EVENT, {"vm": 0})
        store.publish(protocol.Topic.CONSOLE, protocol.Kind.EVENT, {"vm": 1})

        notice = store.drain()[-1]

        self.assertEqual(notice["data"]["event"], "frames-dropped")
        self.assertIn(notice, store.connect_frames())

    def test_connect_replays_topology_first(self):
        store = StateStore(envelopes())
        store.set_topology({"cpus": 2})
        published = store.publish(protocol.Topic.LIFE, protocol.Kind.EVENT, {"event": "booted"})
        store.drain()  # broadcast consumed before this client connected

        replay = store.connect_frames({"phase": "running", "paused": False})

        self.assertEqual(replay[0]["topic"], "topo")
        self.assertEqual(replay[0]["data"], {"cpus": 2, "phase": "running", "paused": False})
        self.assertEqual(replay[-1], published)
        # Made for this socket: no number was taken for it, so no other client sees a hole or a second world.
        self.assertNotIn("seq", replay[0])
        self.assertEqual(replay[0]["as_of"], published["seq"])
        self.assertEqual(store.drain(), [])
        after = store.publish(protocol.Topic.CONSOLE, protocol.Kind.EVENT, {"vm": 0})
        self.assertEqual(after["seq"], published["seq"] + 1)

    def test_a_joiner_is_handed_one_world(self):
        store = StateStore(envelopes())
        store.set_topology({"cpus": 1})
        store.set_topology({"cpus": 2})
        worlds = [f["data"] for f in store.connect_frames() if f["topic"] == "topo"]
        self.assertEqual(worlds, [{"cpus": 2}])

    def test_live_state_never_sticks_to_the_topology(self):
        store = StateStore(envelopes())
        store.set_topology({"cpus": 2})
        store.connect_frames({"phase": "running"})

        replay = store.connect_frames()

        self.assertEqual(replay[0]["data"], {"cpus": 2})


class StaticTest(unittest.TestCase):
    def setUp(self):
        self._directory = tempfile.TemporaryDirectory()
        self.addCleanup(self._directory.cleanup)
        self.root = Path(self._directory.name) / "ui"
        self.root.mkdir()
        (self.root / "index.html").write_text("<title>wb</title>")
        (self.root / "css").mkdir()
        (self.root / "css" / "tokens.css").write_text(":root {}")
        (self.root.parent / "secret.txt").write_text("keep out")

    def test_root_serves_index(self):
        reply = static.resolve(self.root, "/")
        self.assertEqual((reply.status, reply.content_type), (200, "text/html; charset=utf-8"))
        self.assertEqual(reply.body, b"<title>wb</title>")

    def test_mime_types_and_query_strings(self):
        reply = static.resolve(self.root, "/css/tokens.css?v=1")
        self.assertEqual((reply.status, reply.content_type), (200, "text/css; charset=utf-8"))

    def test_traversal_is_forbidden(self):
        for target in ("/../secret.txt", "/%2e%2e/secret.txt", "/css/../../secret.txt"):
            with self.subTest(target=target):
                self.assertEqual(static.resolve(self.root, target).status, 403)

    def test_missing_file_is_not_found(self):
        self.assertEqual(static.resolve(self.root, "/nope.js").status, 404)

    def test_malformed_path_is_bad_request(self):
        # An embedded NUL makes Path.resolve() raise; that is the
        # requester's fault, not a 500.
        self.assertEqual(static.resolve(self.root, "/%00").status, 400)
