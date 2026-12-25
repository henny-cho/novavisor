"""The command vocabulary, and what a machine says it did with one.

The opcodes and the refusal reasons are one numbering shared with EL2,
so these are about the reader keeping step with the header rather than
about any behaviour of its own.
"""

from __future__ import annotations

import asyncio  # noqa: TID251 — the bridge under test is an event loop
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from novakit.image import abi
from novakit.services.surfaces import Surfaces
from novakit.services.workbench import commands, events, regions, server, trace
from novakit.services.workbench.regions import Refused
from tests.support import bridge as support
from tests.support.regions import command_page

_OFFSETS = abi.read_defines(
    abi.COMMAND_RING,
    ["NOVA_CMD_WIDX_OFF", "NOVA_CMD_RIDX_OFF", "NOVA_CMD_RECORDS_OFF", "NOVA_CMD_NROWS_OFF"],
)
WIDX_OFF = _OFFSETS["NOVA_CMD_WIDX_OFF"]
RIDX_OFF = _OFFSETS["NOVA_CMD_RIDX_OFF"]
RECORDS_OFF = _OFFSETS["NOVA_CMD_RECORDS_OFF"]
NROWS_OFF = _OFFSETS["NOVA_CMD_NROWS_OFF"]
RAM_BASE = 0x4000_0000
PERIOD_US = 10_000
# What a machine of this shape would publish: one op with two bounded
# arguments, one with a bounded duration, one with a free tag. Built
# from the header's vocabulary so a renamed opcode fails here.
OPS = (
    commands.Op(
        code=commands.OPS["spi"],
        words=2,
        a=commands.Band(kind=commands.ARGS["vm"], lo=0, hi=1),
        b=commands.Band(kind=commands.ARGS["plain"], lo=32, hi=63, default=32),
    ),
    commands.Op(
        code=commands.OPS["slice"],
        words=1,
        a=commands.Band(kind=commands.ARGS["micros"], lo=500, hi=50_000, default=5_000),
    ),
    commands.Op(code=commands.OPS["mark"], words=1),
)

# A machine that answers to the whole vocabulary, for the join that asks
# whether every opcode the header defines can be drawn as a control.
ALL_OPS = tuple(commands.Op(code=code, words=1) for code in commands.OPS.values())


class VocabularyTest(unittest.TestCase):
    def test_an_opcode_this_build_does_not_know_still_reads(self):
        # A newer image may offer an op this header does not name; the rest of its page is still good.
        unknown = max(commands.OPS.values()) + 1000
        self.assertEqual(commands.Op(code=unknown, words=1).name, str(unknown))


class RecordTest(unittest.TestCase):
    """EL2 answers a command with a trace record and nothing else."""

    def _record(self, op: int, result: int, a: int = 0, b: int = 0) -> trace.Record:
        word = op | result << events.BY_ID["command"].places["result"].shift
        return trace.Record(ts=1, code=events.BY_ID["command"].code, cpu=0, a=word, b=a, c=b)

    def test_an_opcode_too_wide_for_its_half_is_reported_as_none(self):
        # Truncated it would name some other op against this one's
        # verdict; zero is no opcode, so it reads as unnameable.
        decoded = trace.decode(self._record(0, commands.RESULTS["unknown"]))
        self.assertEqual((decoded["op"], decoded["result"]), ("0", "unknown"))

    def test_the_verdict_and_the_opcode_share_one_word(self):
        decoded = trace.decode(self._record(commands.OPS["mark"], commands.RESULTS["ok"], 7, 9))
        self.assertEqual(decoded["event"], "command")
        self.assertEqual(decoded["op"], "mark")
        self.assertEqual(decoded["result"], "ok")
        # The arguments travel unchanged, so a record explains itself
        # without the request that produced it.
        self.assertEqual((decoded["a"], decoded["b"]), (7, 9))


class Machine:
    """A RAM file with a command page in it, standing in for EL2.

    The page is laid out by the same packer the bridge reads back, so
    what a machine would place and what these tests place cannot differ
    in spelling — only in the values a reader has to judge.
    """

    def __init__(
        self,
        directory: str,
        *,
        version: int = commands.VERSION,
        placed: bool = True,
        ops=OPS,
    ):
        self.path = Path(directory) / "guest-ram"
        # Two pages of slack after it, so a writer that mapped more than
        # it should would find room rather than an error.
        self.page_pa = RAM_BASE + commands.PAGE
        raw = bytearray(commands.PAGE * 4)
        if placed:
            command_page(
                raw,
                commands.PAGE,
                version=version,
                period_us=PERIOD_US,
                ops=ops,
            )
        self.path.write_bytes(raw)

    def writer(self, page_bytes: int = commands.PAGE) -> commands.Writer:
        return commands.Writer(self.path, RAM_BASE, self.page_pa, page_bytes)

    def _at(self, offset: int) -> int:
        return struct.unpack_from("<Q", self.path.read_bytes(), commands.PAGE + offset)[0]

    @property
    def widx(self) -> int:
        return self._at(WIDX_OFF)

    def take(self, count: int) -> None:
        """What EL2's drain does to the page: free the slots."""
        raw = bytearray(self.path.read_bytes())
        struct.pack_into("<Q", raw, commands.PAGE + RIDX_OFF, count)
        self.path.write_bytes(raw)

    def slot(self, index: int) -> tuple[int, int, int]:
        offset = commands.PAGE + RECORDS_OFF + (index % commands.SLOTS) * commands.REC_SIZE
        return struct.unpack_from("<QQQ", self.path.read_bytes(), offset)


class WriterTest(unittest.TestCase):
    def test_the_write_window_is_the_ring_and_nothing_else(self):
        # The boundary on what this process can reach into a running
        # machine is the length of this mapping, not any rule about
        # where it points. QEMU shares the whole of guest RAM; this is
        # what makes that irrelevant.
        with tempfile.TemporaryDirectory() as directory:
            writer = Machine(directory).writer()
            self.addCleanup(writer.close)
            self.assertEqual(len(writer._window), commands.PAGE)

    def test_a_page_that_is_not_a_page_is_refused(self):
        # The image says how big the object really is. A global that
        # outgrew its page would put whatever follows it in the window.
        with tempfile.TemporaryDirectory() as directory:
            machine = Machine(directory)
            with self.assertRaises(regions.LayoutMismatch):
                machine.writer(page_bytes=commands.PAGE * 2)

    def test_an_unplaced_page_is_a_moment_not_a_verdict(self):
        with tempfile.TemporaryDirectory() as directory:
            machine = Machine(directory, placed=False)
            with self.assertRaises(regions.NotYet):
                machine.writer()

    def test_a_version_this_writer_does_not_know_stops_it(self):
        # Distinct from the above: asking again will never help, and
        # writing anyway would put rubbish where commands go.
        with tempfile.TemporaryDirectory() as directory:
            machine = Machine(directory, version=commands.VERSION + 1)
            with self.assertRaises(regions.LayoutMismatch):
                machine.writer()

    def test_what_a_control_may_offer_is_read_from_the_machine(self):
        # EL2 owns the period and the bands it checks against, so every
        # bound a reader is shown comes from the page this run placed
        # rather than from a constant on this side.
        with tempfile.TemporaryDirectory() as directory:
            writer = Machine(directory).writer()
            self.addCleanup(writer.close)
            self.assertEqual(writer.geometry.period_us, PERIOD_US)
            facts = writer.as_dict()
            self.assertEqual(facts["period_us"], PERIOD_US)
            self.assertEqual([op["name"] for op in facts["ops"]], ["spi", "slice", "mark"])
            # Each op carries as many arguments as it reads, and each
            # one says what it means and what it takes. A panel offers
            # what this machine said, never what this side was built with.
            spi, quantum, mark = facts["ops"]
            self.assertEqual([arg["kind"] for arg in spi["args"]], ["vm", "plain"])
            self.assertEqual((spi["args"][1]["lo"], spi["args"][1]["hi"]), (32, 63))
            self.assertEqual(quantum["args"][0], {
                "kind": "micros", "lo": 500, "hi": 50_000, "default": 5_000, "free": False,
            })
            # A free tag is not a band of nothing: lo > hi says so, and
            # a reader has to be able to tell those apart.
            self.assertTrue(mark["args"][0]["free"])

    def test_every_row_the_machine_publishes_names_itself(self):
        # Header opcode, this side's prose and the page's rows must join: an op
        # without prose would reach a panel as bare opcode shorthand.
        with tempfile.TemporaryDirectory() as directory:
            writer = Machine(directory, ops=ALL_OPS).writer()
            self.addCleanup(writer.close)
            for row in writer.as_dict()["ops"]:
                with self.subTest(op=row["name"]):
                    self.assertTrue(row.get("label"), f"{row['name']} has no label")
                    self.assertTrue(row.get("action"), f"{row['name']} has no action")

    def test_an_op_this_build_does_not_carry_out_is_not_offered(self):
        # The header names every opcode the two sides can spell; the
        # rows are what this firmware answers to. A machine that
        # published no row for an op must not have it offered.
        with tempfile.TemporaryDirectory() as directory:
            writer = Machine(directory, ops=OPS[:1]).writer()
            self.addCleanup(writer.close)
            offered = {op["name"] for op in writer.as_dict()["ops"]}
            self.assertEqual(offered, {"spi"})
            self.assertIn("slice", commands.OPS)  # nameable, and still not offered

    def test_more_rows_than_the_page_holds_is_refused(self):
        # The count is the producer's, and this reader trusts none of
        # its numbers: reading past the rows would walk into records.
        with tempfile.TemporaryDirectory() as directory:
            machine = Machine(directory)
            raw = bytearray(machine.path.read_bytes())
            struct.pack_into("<I", raw, commands.PAGE + NROWS_OFF, commands.OPS_CAP + 1)
            machine.path.write_bytes(raw)
            with self.assertRaises(regions.LayoutMismatch):
                machine.writer()

    def test_a_command_lands_in_its_slot_before_the_index_moves(self):
        with tempfile.TemporaryDirectory() as directory:
            machine = Machine(directory)
            writer = machine.writer()
            self.addCleanup(writer.close)
            self.assertEqual(writer.issue(commands.OPS["spi"], 1, 42), 0)
            self.assertEqual(machine.slot(0), (commands.OPS["spi"], 1, 42))
            self.assertEqual(machine.widx, 1)

    def test_a_word_too_wide_for_the_record_is_refused_in_so_many_words(self):
        # struct's own failure is no refusal: it would be told as the bridge's defect, and not why the word was.
        with tempfile.TemporaryDirectory() as directory:
            machine = Machine(directory)
            writer = machine.writer()
            self.addCleanup(writer.close)
            for bad in (1 << 64, -1):
                with self.subTest(word=bad), self.assertRaises(Refused):
                    writer.issue(commands.OPS["mark"], bad)
            self.assertEqual(machine.widx, 0)

    def test_a_full_ring_refuses_and_writes_nothing(self):
        # The whole point of this direction. A command that vanished is
        # a control that did nothing.
        with tempfile.TemporaryDirectory() as directory:
            machine = Machine(directory)
            writer = machine.writer()
            self.addCleanup(writer.close)
            for _ in range(commands.SLOTS):
                writer.issue(commands.OPS["mark"])
            with self.assertRaises(commands.Full) as refused:
                writer.issue(commands.OPS["mark"], 0xDEAD)
            # Named from the vocabulary EL2 shares: this is the one
            # reason no answering record can carry.
            self.assertIn("full", str(refused.exception))
            self.assertEqual(machine.widx, commands.SLOTS)

            # Depth, not exhaustion: what EL2 takes, the host may fill.
            machine.take(commands.SLOTS)
            self.assertEqual(writer.issue(commands.OPS["mark"], 0xBEEF), commands.SLOTS)
            self.assertEqual(machine.slot(commands.SLOTS), (commands.OPS["mark"], 0xBEEF, 0))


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
