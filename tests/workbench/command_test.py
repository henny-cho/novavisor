"""What the bridge does with the command ring a machine published."""

from __future__ import annotations

import asyncio  # noqa: TID251 — the bridge under test is an event loop
import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from novakit.machine import commands
from novakit.services.surfaces import Surfaces
from novakit.services.workbench import server
from tests.support import bridge as support
from tests.support.command_ring import (
    PERIOD_US,
    RAM_BASE,
    Machine,
)


class PublishedRingTest(unittest.IsolatedAsyncioTestCase):
    """What a run tells a reader about the commands it will take, and about one it left.

    Opening the write window and saying so are one act: the panel is
    built from the published rows, so a window opened quietly is a
    machine that accepts commands nobody is offered.
    """

    class Resolved:
        """The S layer's answer about where the page is.

        A stand-in for the symbol table rather than for the page: the
        address comes from the image and the bytes from the machine, and
        a test that derived both from one place would agree with itself.
        """

        def __init__(self, extent: tuple[int, int] | None):
            self.symbols = self
            self._extent = extent

        def has(self, _name: str) -> bool:
            return self._extent is not None

        def extent_of(self, _name: str) -> tuple[int, int]:
            return self._extent

    def bridge_at(self, directory: str, *, carries_page: bool = True, **machine):
        self.machine = Machine(directory, **machine)
        bridge = support.bridge(surfaces=Surfaces(Path(directory)))
        support.stand_running(bridge)
        bridge._board = {"NOVA_BOARD_PHYS_RAM_BASE": RAM_BASE}
        # Machine places the page one page into the aperture, which is
        # what the image would report having put it there.
        extent = (RAM_BASE + commands.PAGE, commands.PAGE) if carries_page else None
        bridge.session.view = self.Resolved(extent)
        bridge.store.drain()
        return bridge

    def refusals(self, bridge) -> list[str]:
        return [
            frame["data"]["reason"]
            for frame in support.heard(bridge)
            if frame["data"].get("event") == "uplink-rejected"
        ]

    def issued(self) -> server.Bridge:
        """A bridge that has just put one command in its machine's ring, impatient enough for a test."""
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        for name, seconds in (("COMMAND_PATIENCE_SECONDS", 0.04), ("COMMAND_POLL_SECONDS", 0.005)):
            patched = mock.patch.object(server, name, seconds)
            patched.start()
            self.addCleanup(patched.stop)
        bridge = self.bridge_at(directory.name)
        support.ask(bridge, json.dumps({"topic": "cmd", "data": {"op": "mark", "a": 7}, "request_id": "command:1"}))
        self.assertEqual((self.machine.widx, self.refusals(bridge)), (1, []))
        return bridge

    async def test_a_command_nobody_takes_is_said(self):
        bridge = self.issued()
        await bridge.settled()
        self.assertRegex("".join(self.refusals(bridge)), "^cmd: EL2 took nothing")

    async def test_a_command_that_is_taken_is_answered_by_its_record_alone(self):
        bridge = self.issued()
        self.machine.take(1)
        await bridge.settled()
        self.assertEqual(self.refusals(bridge), [])

    async def test_the_time_a_machine_is_at_rest_is_not_held_against_it(self):
        bridge = self.issued()
        bridge.session.rest("trap")
        await asyncio.sleep(0.12)
        self.assertEqual(self.refusals(bridge), [], "a stopped machine drains nothing, and that is not a fault")
        bridge.session.rest(None)
        await bridge.settled()
        self.assertEqual(len(self.refusals(bridge)), 1)

    async def test_losing_the_snapshots_does_not_lose_a_command(self):
        """The ring needs nothing of the layer that reads memory, and a waiting command outlives it."""
        bridge = self.issued()
        bridge.session.rest("trap")  # its time stands still until the other layer is gone
        service = bridge._poller_service
        with mock.patch.object(service, "ensure_poller", side_effect=RuntimeError("torn")):
            polling = asyncio.create_task(service.loop())
            while not service.unobservable:
                await asyncio.sleep(0.005)
        bridge.session.rest(None)
        await bridge.settled()
        said = [frame["data"] for frame in support.heard(bridge) if frame["topic"] == "life"]
        self.assertEqual([one["event"] for one in said], ["snapshot-unavailable", "uplink-rejected"])
        polling.cancel()

    async def test_a_command_is_not_followed_into_the_next_run(self):
        bridge = self.issued()
        support.relaunch(bridge)
        await bridge.settled()
        self.assertEqual(self.refusals(bridge), [])

    async def test_a_command_the_ring_cannot_hold_is_refused_in_its_own_words(self):
        bridge = self.issued()
        for number, data in enumerate([{"a": -1}] + [{}] * commands.SLOTS):
            support.ask(bridge, json.dumps({"topic": "cmd", "data": {"op": "mark", **data}, "request_id": f"c:{number}"}))
        self.assertEqual(self.refusals(bridge), [
            "cmd: a command word must be 0..0xffffffffffffffff, not -1",
            f"cmd: full — {commands.SLOTS} commands already waiting",
        ])
        self.machine.take(commands.SLOTS)
        await bridge.settled()

    def test_a_machine_at_rest_is_handed_nothing(self):
        """In the ring it would be carried out at the resume, long after the reader asked."""
        with tempfile.TemporaryDirectory() as directory:
            bridge = self.bridge_at(directory)
            bridge.session.rest("")
            support.ask(bridge, json.dumps({"topic": "cmd", "data": {"op": "mark"}, "request_id": "command:1"}))
            self.assertEqual(self.refusals(bridge), ["cmd: machine is paused"])
            self.assertEqual(self.machine.widx, 0)

    def test_a_page_placed_late_is_waited_for_and_then_published(self):
        """EL2 formats the page after the bridge starts looking. Until it
        does, nothing is settled and nothing is said — a run refused for
        a page that arrives a tick later would never be driveable."""
        with tempfile.TemporaryDirectory() as directory:
            bridge = self.bridge_at(directory, placed=False)
            self.assertIsNone(bridge._poller_service.ensure_writer())
            self.assertEqual(self.refusals(bridge), [])
            self.assertNotIn("command", bridge.store.topology)

            Machine(directory)  # the machine places its page
            writer = bridge._poller_service.ensure_writer()
            self.assertIsNotNone(writer)
            self.addCleanup(writer.close)

            offered = bridge.store.topology["command"]
            self.assertEqual([row["name"] for row in offered["ops"]], ["spi", "slice", "mark"])
            self.assertEqual(offered["period_us"], PERIOD_US)
            self.assertEqual(self.refusals(bridge), [])

    def test_a_layout_this_build_cannot_read_is_said_once(self):
        """A version skew is the one refusal looking again cannot fix. The
        run is settled on the first answer, so the reason is given once
        rather than twenty times a second for as long as the run lasts."""
        with tempfile.TemporaryDirectory() as directory:
            bridge = self.bridge_at(directory, version=commands.VERSION + 1)
            for _ in range(50):
                self.assertIsNone(bridge._poller_service.ensure_writer())

            said = self.refusals(bridge)
            self.assertEqual(len(said), 1, said)
            self.assertIn("cmd:", said[0])
            self.assertNotIn("command", bridge.store.topology)

    def test_a_page_that_may_not_be_written_costs_the_commands_and_nothing_else(self):
        with tempfile.TemporaryDirectory() as directory:
            bridge = self.bridge_at(directory)
            with mock.patch.object(commands, "Writer", side_effect=PermissionError("read-only")) as opened:
                for _ in range(3):
                    self.assertIsNone(bridge._poller_service.ensure_writer())
            self.assertEqual(opened.call_count, 1)
            self.assertEqual(self.refusals(bridge), ["cmd: read-only"])

    def test_an_image_carrying_no_page_is_not_asked_again(self):
        """A build without the command component takes no commands, and
        the absent block says so. Nothing is refused — there was no
        request — and nothing is reopened for the rest of the run."""
        with tempfile.TemporaryDirectory() as directory:
            bridge = self.bridge_at(directory, carries_page=False)
            for _ in range(10):
                self.assertIsNone(bridge._poller_service.ensure_writer())
            self.assertEqual(self.refusals(bridge), [])
            self.assertNotIn("command", bridge.store.topology)


class UplinkTest(unittest.TestCase):
    """What a reader is told when a command cannot be issued.

    Every path here ends in a reason on the wire. Nothing is published
    when one *is* issued: EL2 answers with a trace record, so the
    acknowledgement arrives beside the effects instead of ahead of them.
    """

    def _bridge(self):
        # The UI root is only ever read by the HTTP path, which nothing
        # here goes through.
        bridge = support.bridge()
        support.stand_running(bridge)
        return bridge

    def _reasons(self, bridge, data: dict) -> list[str]:
        support.ask(bridge, json.dumps({"topic": "cmd", "data": data, "request_id": "command:1"}))
        return [
            frame["data"].get("reason", "")
            for frame in support.heard(bridge)
            if frame["topic"] == "life"
        ]

    def test_an_op_this_build_does_not_name_is_refused(self):
        said = self._reasons(self._bridge(), {"op": "detonate"})
        self.assertTrue(any("unknown op 'detonate'" in text for text in said), said)

    def test_an_argument_that_is_not_a_whole_number_is_refused(self):
        # A float would be truncated by int(), which is the same quiet
        # reinterpretation EL2 refuses rather than narrow.
        for value in ("soon", 1.5, None, True):
            with self.subTest(a=value):
                said = self._reasons(self._bridge(), {"op": "mark", "a": value})
                self.assertTrue(any("whole number" in text for text in said), said)

    def test_a_run_with_no_ring_says_so_rather_than_failing_silently(self):
        said = self._reasons(self._bridge(), {"op": "mark"})
        self.assertTrue(any("no command ring" in text for text in said), said)
