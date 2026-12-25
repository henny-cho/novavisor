"""What the page is measured with: taken out of a recording, and refused where the recording lacks it."""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

from novakit.machine import regimes, trace
from novakit.services import webperf
from novakit.services.workbench import recording
from novakit.services.workbench.protocol import MAX_BUCKETS, Phase
from novakit.services.workbench.state import Machine, SessionState

HZ = 4000  # a quarter of a second is a thousand ticks

MEMORY = {
    "regimes": [{
        "id": "vm0.cpu", "label": "VM 0", "role": "cpu", "vm": 0, "kind": "stage2", "root": "0x40000000", "tables": 1,
        "ground": regimes.CAPTURED, "space": "vm0.ipa",
    }],
    "extents": [["0x40000000", 4096]],
    "words": {},
}


class StagedTest(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="nova-perf-")))

    def recorded(self, *, without: str = "", topics=("smp.online", "smmu.stream"), records=()) -> recording.Recording:
        """A run that said one of everything, but for the topic it is `without`."""
        state = SessionState(Phase.RUNNING, machine=Machine(run_id=1, booted=True)).as_dict()
        said = [
            ("life", "event", {"phase": "building"}),
            ("life", "event", {"phase": "running", "run_id": 1}),
            ("topo", "snapshot", {"demo": "test", "observations": {topic: {"rate": 20} for topic in topics},
                                  "memory": MEMORY}),
            ("session", "snapshot", state),
            ("console", "event", {"vm": 0, "text": "hello"}),
            ("ev", "event", {"badge": "TRAP", "severity": "INFO", "message": "a trap", "fields": {}}),
            ("smp.online", "snapshot", {"values": [False], "ts": 1}),
            ("smp.online", "snapshot", {"values": [True], "ts": 2}),
            ("smmu.stream", "snapshot", {"values": [], "ts": 2}),
            ("trace", "event", {"edges": {"trap": 1}, "span": {}}),
            ("trace", "event", {"edges": {"trap": 5}, "span": {}}),
            ("trace", "event", {"edges": {}, "span": {}}),
            ("session", "snapshot", state | {"phase": "idle", "can": []}),
        ]
        into = Path(tempfile.mkdtemp(dir=self.root))
        recorder = recording.Recorder(into, {"demo": "test", "board": "qemu_virt"})
        for seq, (topic, kind, data) in enumerate(said, 1):
            if topic != without:
                recorder.frame({"topic": topic, "kind": kind, "src": "bridge", "seq": seq, "ts": seq, "data": data})
        recorder.drained(list(records))
        recorder.note(freq_hz=HZ)
        recorder.close()
        return recording.load(into)

    @staticmethod
    def at(*counts: int) -> list[trace.Record]:
        """That many records in each quarter of a second, one after another."""
        return [trace.Record(quarter * 1000 + index * 1000 // count, 1, 0, 0, 0, 0)
                for quarter, count in enumerate(counts) for index in range(count)]

    def test_a_page_opens_on_the_machine_as_it_ran_and_not_as_it_ended(self):
        opening = webperf.staged(self.recorded(records=self.at(3)))["opening"]
        self.assertEqual(opening[0]["data"]["session"]["phase"], "running")
        self.assertIn("as_of", opening[0])

    def test_a_topic_is_fed_its_newest_reading_and_the_strip_its_busiest_drain(self):
        staged = webperf.staged(self.recorded(records=self.at(3)))
        self.assertEqual([frame["data"]["values"] for frame in staged["readings"]], [[True], []])
        self.assertEqual(staged["summary"]["data"]["edges"], {"trap": 5})

    def test_the_window_is_the_busiest_one_whose_records_are_listed(self):
        """One over the limit is answered as a density, which draws in no time at all."""
        answer = webperf.staged(self.recorded(records=self.at(3, 40, MAX_BUCKETS + 1, 7)))["window"]["data"]
        self.assertEqual(answer["window"], {"from": 1000, "to": 1999, "n": 40})
        self.assertEqual(len(answer["cols"]["ts"]), 40)
        self.assertEqual(answer["span"]["freq_hz"], HZ)

    def test_what_a_recording_lacks_is_named(self):
        for topic, name in (("console", "console lines"), ("ev", "log rows"), ("smp.online", "smp.online"),
                            ("smmu.stream", "smmu.stream"),
                            ("session", "a running machine"), ("topo", "page tables")):
            with self.subTest(topic), self.assertRaisesRegex(SystemExit, f"lacks {name}$"):
                webperf.staged(self.recorded(without=topic, records=self.at(3)))

    def test_an_image_without_an_smmu_has_no_walk_to_move(self):
        with self.assertRaisesRegex(SystemExit, "lacks smmu.stream$"):
            webperf.staged(self.recorded(without="smmu.stream", topics=("smp.online",), records=self.at(3)))

    def test_a_run_that_recorded_nothing_of_its_trace_is_refused(self):
        with self.assertRaisesRegex(SystemExit, "lacks a stretch of trace short enough to list$"):
            webperf.staged(self.recorded())


if __name__ == "__main__":
    unittest.main()
