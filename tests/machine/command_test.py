"""The command vocabulary, and what a machine says it did with one.

The opcodes and the refusal reasons are one numbering shared with EL2,
so these are about the reader keeping step with the header rather than
about any behaviour of its own.
"""

from __future__ import annotations

import tempfile
import unittest

from novakit.image import abi
from novakit.machine import commands, events, regions, trace
from novakit.machine.regions import Refused
from tests.support.command_ring import (
    ALL_OPS,
    OPS,
    PERIOD_US,
    Machine,
)
from tests.support.regions import put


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
            put(raw, commands.PAGE, abi.read_struct(abi.COMMAND, "Header"), rows=commands.OPS_CAP + 1)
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
