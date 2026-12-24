"""Writing a run down, and getting the same run back.

A recording holds what the wire held: same envelopes, order and records, and more than a client
saw, because the tee sits ahead of the window that drops frames when a batch overruns.
"""

from __future__ import annotations

import asyncio
import json
import os
import shutil
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from novakit.image import abi
from novakit.services.workbench import events, recording, trace
from novakit.services.workbench.protocol import (
    Clock,
    Envelopes,
    Kind,
    Phase,
    Topic,
)
from novakit.services.workbench.state import Machine, SessionState
from novakit.services.workbench.store import FrameWindow, StateStore
from tests.support import bridge as support
from tests.support.regions import trace_region


def records(count: int, first: int = 100) -> list[trace.Record]:
    return [
        trace.Record(ts=first + index, code=1, cpu=index % 2, a=index, b=index * 2, c=index * 3)
        for index in range(count)
    ]


def life(seq: int, phase: str, **data) -> dict:
    return {"seq": seq, "topic": "life", "kind": "event", "ts": seq, "src": "bridge", "data": {"phase": phase, **data}}


def launched(run_id: int, seq: int = 0) -> dict:
    """The frame that numbers a run, as the session says it."""
    return life(seq, "running", run_id=run_id)


def state(seq: int, run_id: int, **said) -> dict:
    """What the session says of itself, as `Session._become` publishes it."""
    data = SessionState(Phase.RUNNING, machine=Machine(run_id=run_id, **said)).as_dict()
    return {"seq": seq, "topic": "session", "kind": "snapshot", "ts": seq, "src": "bridge", "data": data}


def topo(seq: int, demo: str, **data) -> dict:
    return {"seq": seq, "topic": "topo", "kind": "snapshot", "ts": seq, "src": "bridge", "data": {"demo": demo, **data}}


class Recorded(unittest.TestCase):
    """A directory to record into, and a UI root to serve a bridge from.

    Every class below wants one or both, made and removed the same way.
    """

    def setUp(self):
        self.directory = self.tmpdir("run")
        self.ui = self.tmpdir("ui")

    def tmpdir(self, name: str) -> Path:
        made = Path(tempfile.mkdtemp(prefix=f"nova-{name}-"))
        self.addCleanup(shutil.rmtree, made, ignore_errors=True)
        return made

    def recorder(self, meta: dict | None = None) -> recording.Recorder:
        """A recorder whose file names its run, which is what a replay asks of one."""
        made = recording.Recorder(self.directory, meta)
        made.note(run_id=1)
        return made


class RoundTripTest(Recorded):
    def test_the_envelopes_come_back_exactly_as_they_went_out(self):
        """Not "equivalent": identical. A replay that reconstructed
        frames would be a second bridge, free to answer differently
        about one run."""
        recorder = self.recorder({"demo": "13_linux"})
        sent = []
        for index in range(5):
            frame = {"seq": index, "topic": "life", "kind": "event",
                     "ts": index * 10, "src": "bridge", "data": {"event": "x", "n": index}}
            if index == 2:
                frame["reply_to"] = "recorded:2"
            sent.append(frame)
            recorder.frame(frame)
        recorder.close()

        back = recording.load(self.directory)
        self.assertEqual(back.frames, sent)
        self.assertEqual(back.meta["demo"], "13_linux")
        self.assertTrue(back.meta["complete"])

    def test_records_come_back_at_the_firmwares_own_width(self):
        recorder = self.recorder()
        written = records(7)
        recorder.drained(written)
        recorder.close()

        back = recording.load(self.directory)
        self.assertEqual(back.records, written)

    def test_a_reader_sees_what_a_flush_has_not_reached_yet_as_absent(self):
        """Buffered on purpose: publish() is synchronous and on the
        bridge's only thread, so the disk write belongs to the loop that
        was already waking every 50 ms."""
        recorder = self.recorder({})
        recorder.frame({"seq": 1, "topic": "life", "kind": "event", "ts": 0, "src": "bridge", "data": {}})
        wire = recorder.directory / recording.WIRE
        self.assertEqual(wire.read_text(), "")
        recorder.flush()
        self.assertEqual(len(wire.read_text().splitlines()), 1)
        recorder.close()

    def test_a_run_killed_mid_line_still_loads(self):
        """An ordinary way for a recording to end. Refusing the whole
        file over its last half-written line would throw away the run
        that was worth recording."""
        recorder = self.recorder({})
        recorder.frame({"seq": 1, "topic": "life", "kind": "event", "ts": 0, "src": "bridge", "data": {}})
        recorder.close()
        wire = recorder.directory / recording.WIRE
        wire.write_text(wire.read_text() + '{"seq": 2, "topic": "li')

        back = recording.load(self.directory)
        self.assertEqual(len(back.frames), 1)

    def test_a_guest_may_print_any_line_separator(self):
        recorder = self.recorder({})
        text = "a\u0085b\u2028c\u2029d\x1ce"
        recorder.frame({"seq": 1, "topic": "console", "kind": "event", "ts": 0, "src": "serial",
                        "data": {"vm": 0, "text": text}})
        recorder.close()
        (frame,) = recording.load(self.directory).frames
        self.assertEqual(frame["data"]["text"], text)

    def test_a_file_of_any_other_shape_is_unreadable_and_nothing_else(self):
        envelope = {"seq": 1, "topic": "trace", "kind": "event", "ts": 0, "src": "T", "data": {}}
        recorder = self.recorder({})
        recorder.close()
        wire, meta = recorder.directory / recording.WIRE, recorder.directory / recording.META
        good = json.loads(meta.read_text())
        for damage in (b"[]", b"7", b"\xff", b"[" * 100_000, *(
            json.dumps(envelope | broken).encode()
            for broken in ({"topic": 5}, {"ts": "0"}, {"ts": True}, {"data": None}, {"data": {"span": {"to": "x"}}})
        )):
            with self.subTest(wire=damage[:40]):
                wire.write_bytes(damage + b"\n")
                with self.assertRaises(recording.Unreadable):
                    recording.load(self.directory)
        wire.write_bytes(b"")
        for damage in ([], None, good | {"freq_hz": "fast"}, good | {"run_id": {}}):
            with self.subTest(meta=damage):
                meta.write_text(json.dumps(damage))
                with self.assertRaises(recording.Unreadable):
                    recording.load(self.directory)

    def test_a_disk_that_refuses_a_write_ends_the_recording_and_says_so_once(self):
        recorder = self.recorder({})
        said = []
        recorder.on_failure = said.append
        frame = {"seq": 1, "topic": "life", "kind": "event", "ts": 0, "src": "bridge", "data": {}}
        with mock.patch.object(recorder, "_records") as full:
            full.write.side_effect = OSError("No space left on device")
            recorder.drained(records(2))
            recorder.flush()
        recorder.frame(frame)
        recorder.note(freq_hz=1)
        recorder.close()
        self.assertEqual(said, ["No space left on device"])
        self.assertFalse(recording.load(self.directory).meta["complete"])

    def test_damage_anywhere_but_the_end_is_refused(self):
        recorder = self.recorder({})
        for index in range(3):
            recorder.frame({"seq": index, "topic": "life", "kind": "event", "ts": 0, "src": "bridge", "data": {}})
        recorder.close()
        wire = recorder.directory / recording.WIRE
        lines = wire.read_text().splitlines()
        lines[0] = '{"seq": 0, "top'
        wire.write_text("\n".join(lines) + "\n")

        with self.assertRaises(recording.Unreadable):
            recording.load(self.directory)

    def test_another_version_is_refused_rather_than_decoded(self):
        """The recording's own, or that of the ring records it holds as they were."""
        recorder = self.recorder({})
        recorder.close()
        path = recorder.directory / recording.META
        meta = json.loads(path.read_text())
        recording.load(self.directory)
        for other in ({"v": recording.VERSION + 1}, {"trace": trace.VERSION - 1}, {"trace": None}):
            with self.subTest(other=other):
                path.write_text(json.dumps(meta | other))
                with self.assertRaises(recording.Unreadable):
                    recording.load(self.directory)

    def test_a_directory_that_is_not_a_recording_says_so(self):
        with self.assertRaises(recording.Unreadable):
            recording.load(self.directory)

    def test_a_restart_starts_a_new_recording(self):
        """Everything downstream reads a recording as one monotonic
        stream, and a restart begins the machine's clock again.
        Concatenated, two runs make a file whose span reads 1000 -> 59
        and whose windows answer with the wrong records — and which says
        nothing about it until somebody replays it.
        """
        recorder = recording.Recorder(self.directory, {})
        recorder.frame(life(1, "building"))
        recorder.frame(launched(1))
        recorder.drained(records(10, first=1_000))
        recorder.frame(life(2, "building"))  # the machine restarted
        recorder.frame(launched(2))
        recorder.drained(records(10, first=10))
        recorder.close()

        runs = sorted(child.name for child in self.directory.iterdir())
        self.assertEqual(runs, ["run-1", "run-2"])
        first = recording.load(self.directory / "run-1")
        second = recording.load(self.directory / "run-2")
        self.assertEqual(first.meta["run_id"], 1)
        self.assertEqual(second.meta["run_id"], 2)
        # Each is monotonic on its own, which is the property the
        # history's bisection needs and the concatenation destroyed.
        for run in (first, second):
            stamps = [record.ts for record in run.records]
            self.assertEqual(stamps, sorted(stamps))

    def test_the_first_launch_does_not_start_a_second_recording(self):
        """The frames before it — the build, the topology, the launch —
        are that run's opening, not a recording of their own."""
        recorder = recording.Recorder(self.directory, {})
        recorder.frame(life(1, "building"))
        recorder.frame(topo(2, "01_hello"))
        recorder.frame(launched(1))
        recorder.close()
        self.assertEqual([child.name for child in self.directory.iterdir()], ["run-1"])
        self.assertEqual(len(recording.load(self.directory).frames), 3)

    def test_a_run_opens_its_own_file_where_it_opens(self):
        """A run opens with its build, publishes its topology, and only the
        launch after that numbers it. Rolling on the number put a run's
        opening in the previous run's file — a replay ended on a world with
        no machine; rolling on the build keeps each opening in its own."""
        recorder = recording.Recorder(self.directory, {"demo": "01_hello"})
        recorder.frame(life(1, "building"))
        recorder.frame(topo(2, "01_hello", guests=[{"name": "hello"}]))
        recorder.frame(launched(1, seq=3))
        recorder.frame({"seq": 4, "topic": "console", "kind": "event", "ts": 4, "src": "bridge", "data": {}})
        recorder.frame(life(5, "exited"))
        # The reader picks a second demo: built, published, then launched.
        recorder.frame(life(6, "building"))
        recorder.frame(topo(7, "02_timer", guests=[{"name": "timer"}]))
        recorder.frame(launched(2, seq=8))
        recorder.close()

        first = recording.load(self.directory / "run-1")
        second = recording.load(self.directory / "run-2")
        self.assertEqual([frame["seq"] for frame in first.frames], [1, 2, 3, 4, 5])
        self.assertEqual([frame["seq"] for frame in second.frames], [6, 7, 8])
        world = [frame["data"]["demo"] for frame in second.frames if frame["topic"] == "topo"]
        self.assertEqual(world, ["02_timer"])

    def test_a_new_file_starts_with_none_of_the_previous_runs_facts(self):
        """The id, the clock and the seal are a run's own. Carried over,
        a run killed before its seal replayed as sealed by the run before
        it — the loader seals from exactly these fields."""
        recorder = recording.Recorder(self.directory, {"host": "ci"})
        recorder.frame(life(1, "building"))
        recorder.frame(launched(1))
        recorder.note(freq_hz=62_500_000, producer_dead=True, tail_drained=True, absent=False)
        recorder.frame(life(2, "building"))
        recorder.close()

        first = recording.load(self.directory / "run-1").meta
        second = recording.load(self.directory / "run-2").meta
        self.assertEqual((first["run_id"], first["tail_drained"]), (1, True))
        for name in ("run_id", "freq_hz", "producer_dead", "tail_drained", "absent"):
            self.assertNotIn(name, second, name)
        self.assertEqual(second["host"], "ci")  # what the recording knew as a whole

    def test_a_directory_no_launch_numbered_is_not_a_run(self):
        """A verify, or a build that failed, opens a file of its own; a
        measurement reading the root as a set of runs must not count it
        as a run that saw nothing, and a replay of the root must not open
        it as the newest machine."""
        recorder = recording.Recorder(self.directory, {})
        recorder.frame(life(1, "building"))
        recorder.frame(launched(1))
        recorder.drained(records(3))
        recorder.frame(life(2, "building"))  # a verify: built, never launched
        recorder.frame(life(3, "verifying"))
        recorder.close()

        self.assertEqual(sorted(c.name for c in self.directory.iterdir()), ["run-1", "run-2"])
        runs = recording.load_all(self.directory)
        self.assertEqual([run.meta["run_id"] for run in runs], [1])
        self.assertEqual(recording.load(self.directory).meta["run_id"], 1)
        # Named directly, the file still opens: it is evidence of the build.
        self.assertEqual(len(recording.load(self.directory / "run-2").frames), 2)

    def test_a_run_after_a_verify_opens_its_own_file(self):
        """Two machines in one file would be drawn as one."""
        recorder = recording.Recorder(self.directory, {})
        recorder.frame(life(1, "building"))
        recorder.frame(life(2, "verifying", run_id=1))
        recorder.frame(life(3, "building"))
        recorder.frame(launched(2, seq=4))
        recorder.close()

        (run,) = recording.load_all(self.directory)
        self.assertEqual((run.directory.name, len(run.frames), run.meta["run_id"]), ("run-2", 2, 2))

    def test_a_root_where_no_machine_ran_says_so(self):
        recorder = recording.Recorder(self.directory, {})
        recorder.frame(life(1, "building"))
        recorder.close()
        with self.assertRaises(recording.Unreadable):
            recording.load_all(self.directory)

    def test_a_run_is_named_by_the_world_it_recorded(self):
        """Not by the target the bridge was launched with, which names
        only the first run of a session."""
        recorder = recording.Recorder(self.directory, {"demo": "01_hello"})
        recorder.frame(life(1, "building"))
        recorder.frame(launched(1))
        recorder.frame(life(2, "building"))
        recorder.frame(topo(3, "02_timer", variant="smp"))
        recorder.frame(launched(2))
        recorder.close()

        self.assertEqual(recording.load(self.directory / "run-1").meta["demo"], "01_hello")
        second = recording.load(self.directory / "run-2").meta
        self.assertEqual((second["demo"], second["variant"]), ("02_timer", "smp"))

    def test_the_newest_run_is_what_a_root_loads(self):
        """`--record DIR` leaves a directory of runs, so the thing a
        reader has in hand is as often the root as a run."""
        recorder = recording.Recorder(self.directory, {})
        recorder.frame(life(1, "building"))
        recorder.frame(launched(1))
        recorder.frame(life(2, "building"))
        recorder.frame(launched(2))
        recorder.close()
        self.assertEqual(recording.load(self.directory).meta["run_id"], 2)

    def test_the_newest_run_is_the_one_the_writer_numbered_last(self):
        """The newest run is the one the recorder numbered last, not by mtime or by name.

        A copied recording re-stamps every mtime in walk order, and a name sort puts run-9 last.
        """
        recorder = recording.Recorder(self.directory, {})
        for run_id in range(1, 11):
            recorder.frame(life(run_id, "building"))
            recorder.frame(launched(run_id))
        recorder.close()

        for age, child in enumerate(sorted(self.directory.iterdir())):
            os.utime(child / recording.META, (1_000 - age, 1_000 - age))
        self.assertEqual(recording.load(self.directory).meta["run_id"], 10)

    def test_a_directory_holding_a_recording_is_not_opened_for_writing(self):
        """It is somebody's evidence, and "w" would have taken it."""
        recording.Recorder(self.directory, {}).close()
        with self.assertRaises(FileExistsError):
            recording.Recorder(self.directory, {})


class KilledTest(Recorded):
    """A recording is readable from the moment it is opened.

    Readability must not depend on how the process ended: the run somebody
    most wants back is the one that ended badly.
    """

    def killed(self) -> None:
        """A recorder that got as far as a flush and no further."""
        recorder = recording.Recorder(self.directory, {"demo": "13_linux"})
        recorder.note(run_id=1, freq_hz=62_500_000)
        for index in range(3):
            recorder.frame({"seq": index, "topic": "console", "kind": "event",
                            "ts": index, "src": "bridge", "data": {"line": index}})
        recorder.drained(records(4))
        recorder.flush()
        # What a SIGKILL leaves behind: everything flushed, nothing
        # finished. The handles are released the way the kernel would
        # have released them — close(), which is what a clean exit
        # calls, is deliberately not called.
        recorder._wire.close()
        recorder._records.close()

    def test_a_run_that_was_killed_is_still_a_recording(self):
        self.killed()
        back = recording.load(self.directory)
        self.assertEqual(len(back.frames), 3)
        self.assertEqual(len(back.records), 4)

    def test_it_says_that_it_is_one(self):
        """The one fact the files cannot answer: a killed run looks
        exactly like a finished one, minus a line. A reader who is not
        told reads the end of the file as the end of the run."""
        self.killed()
        self.assertFalse(recording.load(self.directory).meta["complete"])
        recording.load(self.directory)  # and it is readable either way

    def test_the_clock_its_timestamps_are_in_survives_the_kill(self):
        """Learned from the region header partway through the run. Held
        until close, a killed recording is a pile of counter values with
        nothing to turn them back into a duration."""
        self.killed()
        self.assertEqual(recording.load(self.directory).meta["freq_hz"], 62_500_000)

    def test_a_killed_recording_is_not_opened_for_writing(self):
        """A recording whose run was killed is refused for writing, not truncated.

        It is the one recording that cannot be reproduced, so the guard sees it before any close."""
        self.killed()
        with self.assertRaises(FileExistsError):
            recording.Recorder(self.directory, {})
        self.assertGreater((self.directory / "run-1" / recording.WIRE).stat().st_size, 0)


class TeeTest(Recorded):
    """Where the tee sits decides what it can be missing."""

    def test_the_recording_holds_what_the_frame_window_dropped(self):
        """The window sheds console frames when a batch overruns, and a
        recording taken from what a client received would be missing
        exactly what the busiest moment produced."""
        recorder = self.recorder({})
        store = StateStore(Envelopes(Clock()), FrameWindow(max_frames=4), on_frame=recorder.frame)
        for index in range(20):
            store.publish(Topic.CONSOLE, Kind.EVENT, {"line": index})
        delivered = store.drain()
        recorder.close()

        back = recording.load(self.directory)
        self.assertLess(len(delivered), 20, "the window was expected to shed frames")
        self.assertEqual(len(back.frames), 20)

    def test_a_bridge_with_no_recorder_publishes_exactly_as_before(self):
        store = StateStore(Envelopes(Clock()))
        store.publish(Topic.LIFE, Kind.EVENT, {"event": "x"})
        self.assertEqual(len(store.drain()), 1)

    def test_numbering_a_recorded_frame_tells_nobody(self):
        """Its moment and source are the recording's; its place in the sequence is this session's."""
        store = StateStore(Envelopes(Clock()))
        recorded = {"seq": 900, "topic": "console", "kind": "gossip", "ts": 3, "src": "martian", "data": {"line": "a"}}
        first, second = store.number(recorded), store.number(recorded)
        self.assertEqual(store.drain(), [])
        self.assertEqual((first["seq"], second["seq"]), (1, 2))
        self.assertEqual({k: first[k] for k in ("topic", "kind", "ts", "src", "data")},
                         {k: recorded[k] for k in ("topic", "kind", "ts", "src", "data")})


class IdentityTest(Recorded):
    """A replay is answered by the live code.

    A separate path would be a second bridge, and from its first
    divergence there are two accounts of one run with nothing to settle
    which is right.
    """

    def answer(self, bridge, request):
        bridge.store.drain()  # discard whatever setup published

        async def asked():
            # Built on a worker, so the call that asks returns first.
            support.ask(bridge, json.dumps({
                "topic": "trace",
                "data": request,
                "request_id": "identity:1",
            }))
            await bridge.settled()

        asyncio.run(asked())
        for frame in bridge.store.drain():
            if frame["topic"] == "trace" and frame["kind"] == "snapshot":
                return frame["data"]
        return None

    def test_one_window_has_one_answer_live_or_replayed(self):
        written = records(600, first=1_000)
        recorder = self.recorder({"freq_hz": 62_500_000})
        recorder.frame({"seq": 1, "topic": "life", "kind": "event", "ts": 5,
                        "src": "bridge", "data": {"phase": "running", "run_id": 1}})
        recorder.drained(written)
        recorder.close()

        live = support.bridge(ui_root=self.ui)
        live._history.freq_hz = 62_500_000
        live._history.append(written)

        replayed = support.bridge(ui_root=self.ui)
        replayed.load_replay(recording.load(self.directory))

        for buckets in (16, 8192):
            with self.subTest(buckets=buckets):
                request = {"op": "window", "from": 1_000, "to": 1_500, "buckets": buckets}
                self.assertEqual(self.answer(live, request), self.answer(replayed, request))
        # Including the filtered form a path tour uses.
        request = {"op": "window", "from": 1_000, "to": 1_600, "buckets": 8192,
                   "events": ["trap"]}
        self.assertEqual(self.answer(live, request), self.answer(replayed, request))

    def test_what_one_page_was_answered_is_no_part_of_the_run(self):
        """Given to a replay's page, an old window lands on the strip as the newest records, and a refusal reads
        as the run's own trouble."""
        recorder = self.recorder({"freq_hz": 1})
        recorder.frame({"seq": 1, "topic": "sched.cpu", "kind": "snapshot", "ts": 4, "src": "S", "data": {"values": []}})
        recorder.frame({"seq": 2, "topic": "trace", "kind": "snapshot", "ts": 5, "src": "T", "reply_to": "past:1",
                        "data": {"window": {}}})
        recorder.frame({"seq": 3, "topic": "life", "kind": "event", "ts": 6, "src": "bridge", "reply_to": "past:2",
                        "data": {"event": "uplink-rejected", "reason": "past"}})
        recorder.close()

        loaded = recording.load(self.directory)
        self.assertEqual(list(loaded.at(1 << 40)), ["sched.cpu"])
        self.assertEqual(loaded.topics, ("sched.cpu",))
        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(loaded)
        self.assertEqual([frame["topic"] for frame in bridge._connect_payload()], ["topo", "sched.cpu"])

    def test_a_replay_holds_the_whole_run_whatever_the_recording_bridge_had_let_go_of(self):
        written = records(600, first=1_000)
        recorder = self.recorder({"freq_hz": 1})
        recorder.drained(written)
        for ts, span in ((5, {"from": 1_000, "to": 1_200, "n": 200}), (9, {"from": 1_400, "to": 1_599, "n": 200})):
            recorder.frame({"seq": ts, "topic": "trace", "kind": "event", "ts": ts, "src": "T",
                            "data": {"span": span, "budget": {"overrun": False}}})
        recorder.close()

        bridge = support.bridge(ui_root=self.ui, trace_history=200)
        bridge.load_replay(recording.load(self.directory))
        first, last = [frame["data"] for frame in bridge._connect_payload() if frame["topic"] == "trace"]
        self.assertEqual(first["span"]["n"], 200, "the summaries before the last are the run's own account")
        self.assertEqual(last["span"], {"from": 1_000, "to": 1_599, "n": 600, "full": False, "freq_hz": 1})
        self.assertEqual(last["budget"], {"overrun": False})

    def test_opening_a_replay_does_not_report_the_bridge_falling_behind(self):
        """Opening a replay sheds no frames and publishes no `frames-dropped`.

        The whole run reaches a client without the broadcast window, which sheds on overrun and
        would light the "bridge could not keep up" badge on merely opening a recording.
        """
        recorder = self.recorder({"freq_hz": 1})
        for index in range(9_000):
            recorder.frame({"seq": index, "topic": "console", "kind": "event",
                            "ts": index, "src": "serial", "data": {"line": index}})
        recorder.close()

        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(recording.load(self.directory))
        payload = bridge._connect_payload()

        self.assertEqual(len(payload), 9_001)  # the run, plus this connect's topo
        self.assertEqual([frame["topic"] for frame in bridge.store.drain()], ["session"])

    def test_a_kind_or_src_this_build_never_heard_of_survives(self):
        """A kind or src this build does not know is kept, not coerced:
        failing on it would drop the connection over a value the reader
        never looks at."""
        recorder = self.recorder({"freq_hz": 1})
        recorder.frame({"seq": 1, "topic": "console", "kind": "gossip", "ts": 3,
                        "src": "martian", "data": {"line": "from a later build"}})
        recorder.close()

        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(recording.load(self.directory))
        odd = [f for f in bridge._connect_payload() if f["topic"] == "console"]
        self.assertEqual(len(odd), 1)
        self.assertEqual((odd[0]["kind"], odd[0]["src"]), ("gossip", "martian"))

    def test_a_replay_shows_the_world_the_run_ended_up_describing(self):
        """A replay draws the last topology the run published, not the first.

        A run republishes its world as what it can witness changes (EL2 places the trace rings
        after the first topology), so the first copy draws the board before anything was proved."""
        recorder = self.recorder({"freq_hz": 1})
        for seq, grade in enumerate(("none", "direct"), start=1):
            recorder.frame({"seq": seq, "topic": "topo", "kind": "snapshot", "ts": seq, "src": "bridge",
                            "data": {"board": {"edges": [{"id": "post", "grade": grade}]}}})
        recorder.close()

        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(recording.load(self.directory))
        self.assertEqual(
            bridge.store.topology["board"]["edges"], [{"id": "post", "grade": "direct"}]
        )

    def test_a_connection_puts_nothing_in_the_recording(self):
        """What a joiner is told about the session is for that socket, so a replay has no session to undo."""
        recorder = self.recorder({"freq_hz": 1})
        bridge = support.Bridge(ui_root=self.ui, recorder=recorder)
        bridge.store.set_topology({"image": "abc"})
        bridge._connect_payload()
        recorder.close()
        worlds = [f["data"] for f in recording.load(self.directory).frames if f["topic"] == "topo"]
        self.assertEqual(worlds, [{"image": "abc"}])

    def test_a_reconnect_to_a_replay_is_the_same_run_again(self):
        recorder = self.recorder({"freq_hz": 1})
        recorder.frame(life(5, "verifying", run_id=4))
        recorder.frame(state(6, run_id=4))
        recorder.frame({"seq": 7, "topic": "console", "kind": "event", "ts": 7, "src": "serial", "data": {"line": "a"}})
        recorder.close()
        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(recording.load(self.directory))
        first, again = bridge._connect_payload(), bridge._connect_payload()
        self.assertEqual(first[1:], again[1:])
        self.assertEqual(first[0]["data"]["session"]["run_id"], 4, "the run its frames name, verify runs included")
        answer = bridge.store.publish(Topic.CONSOLE, Kind.EVENT, {"line": "b"})
        self.assertEqual(answer["seq"], first[0]["as_of"] + 1, "a second reader made the first one count a loss")

    def test_a_connect_topology_is_not_replayed_to_the_next_joiner(self):
        """A topology made for one connect is not replayed to the next joiner.

        Every connect gets its own; kept, a stale phase and run identity would arrive after the
        fresh copy."""
        recorder = self.recorder({"freq_hz": 1})
        recorder.close()
        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(recording.load(self.directory))

        for _ in range(3):
            payload = bridge._connect_payload()
        self.assertEqual([frame["topic"] for frame in payload].count("topo"), 1)

    def test_a_replay_says_it_is_one_and_what_became_of_its_machine(self):
        recorder = self.recorder({"freq_hz": 1})
        recorder.frame(state(1, run_id=0, halted=True))  # the machine before it, seen as the run's build began
        recorder.frame(launched(1, seq=2))
        recorder.frame(state(3, run_id=1, booted=True, panic="PANIC here", rest="trap"))
        recorder.close()
        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(recording.load(self.directory))
        opening, *run = bridge._connect_payload()
        self.assertEqual(opening["data"]["session"], {
            "phase": "replay", "code": None, "run_id": 1, "booted": True, "halted": False, "panic": "PANIC here",
            "rest": None, "hold": None, "can": ["seek"],
        })
        self.assertEqual([frame["topic"] for frame in run], ["life"], "a recorded state would turn the controls on")
        self.assertEqual(bridge._replay.at(1 << 40), {}, "a move of the cursor would bring it back")

    def test_a_state_that_is_no_state_is_refused_at_the_door(self):
        recorder = self.recorder({"freq_hz": 1})
        said = state(1, run_id=1)
        recorder.frame(said | {"data": said["data"] | {"panic": None}})
        recorder.close()
        with self.assertRaisesRegex(recording.Unreadable, "a session without its state"):
            recording.load(self.directory)

    def test_a_recording_cannot_be_driven(self):
        """Every handler that drives a machine refuses a replay with a reason, not silence.

        Walked off the dispatch table rather than named one by one, so a new driving handler is
        covered the day it is written.
        """
        recorder = self.recorder({"freq_hz": 1})
        recorder.close()
        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(recording.load(self.directory))

        driving = [handler for handler in bridge._handlers() if not handler.query]
        self.assertTrue(driving)
        for handler in driving:
            with self.subTest(topic=handler.topic.value):
                bridge.store.drain()
                support.ask(bridge, json.dumps({
                    "topic": handler.topic.value,
                    "data": {"cmd": "stop"},
                    "request_id": f"replay:{handler.topic.value}",
                }))
                said = [
                    frame["data"].get("reason", "")
                    for frame in bridge.store.drain()
                    if frame["topic"] == "life"
                ]
                self.assertTrue(
                    any(text.startswith(f"{handler.topic.value}: ") for text in said), said
                )
                self.assertTrue(any("replay" in text for text in said), said)

    def test_the_recorded_world_is_the_one_the_client_is_given(self):
        """Its catalogue, its board map, its limits — not this process's
        guesses about a machine that is not here. And exactly one
        topology, or the recorded run's phase would overwrite the
        replay's and the reader would be told it is live."""
        recorder = self.recorder({"freq_hz": 1})
        recorder.frame({"seq": 900, "topic": "topo", "kind": "snapshot", "ts": 0,
                        "src": "bridge", "data": {"stops": [{"id": "trap"}]}})
        recorder.frame({"seq": 901, "topic": "console", "kind": "event", "ts": 3,
                        "src": "serial", "data": {"line": "hello"}})
        recorder.frame({"seq": 902, "topic": "console", "kind": "event", "ts": 4,
                        "src": "serial", "data": {"line": "world"}})
        recorder.close()

        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(recording.load(self.directory))
        payload = bridge._connect_payload()
        topos = [frame for frame in payload if frame["topic"] == "topo"]
        self.assertTrue(topos)
        for frame in topos:
            self.assertEqual(frame["data"]["stops"], [{"id": "trap"}])
        # Exactly one carries a session, and it is this connection's.
        said = [frame["data"]["session"]["phase"] for frame in topos if "session" in frame["data"]]
        self.assertEqual(said, ["replay"])
        # The recorded moment, not this process's clock: a replay
        # wearing "now" puts yesterday on screen as if it were live.
        console = [frame for frame in payload if frame["topic"] == "console"]
        self.assertEqual([frame["ts"] for frame in console], [3, 4])
        # The sequence, though, is this bridge's. Carried over, the
        # recorded numbers would read to the client as a rewind and
        # every frame after the first would be dropped as a duplicate.
        seqs = [frame["seq"] for frame in console]
        self.assertEqual(seqs, sorted(seqs))
        self.assertTrue(all(seq < 900 for seq in seqs), seqs)


# The region a board reserves is a board number; a fixture states its
# own, big enough for the one small ring below and nothing more.
REGION_SIZE = 0x10000
RING = abi.read_defines(
    abi.TRACE_RING,
    ["NOVA_TRACE_HEADER_SIZE", "NOVA_TRACE_HEAD_OFF", "NOVA_TRACE_RECORDS_OFF"],
)


class DrainJoinTest(Recorded):
    """The index a seek moves on is read off the frames a drain publishes.

    The seek tests build the summary by hand, so only this join catches a drain that stops stamping
    its span, which would land every cursor move at the end of the run.
    """

    def region(self, count: int) -> bytes:
        """A formatted region with `count` records in its one ring."""
        buffer = bytearray(REGION_SIZE)
        trace_region(buffer, 0, rings=1, capacity=64, freq_hz=62_500_000)
        ring = RING["NOVA_TRACE_HEADER_SIZE"]
        for index, record in enumerate(records(count)):
            at = ring + RING["NOVA_TRACE_RECORDS_OFF"] + index * trace.REC_SIZE
            trace.pack_into(buffer, at, record)
        head = ring + RING["NOVA_TRACE_HEAD_OFF"]
        buffer[head : head + 8] = count.to_bytes(8, "little")
        return bytes(buffer)

    def test_the_span_a_drain_publishes_is_what_the_seek_index_reads(self):
        from novakit.services.surfaces import Surfaces
        surfaces = Surfaces(self.directory)
        surfaces.shm_path.write_bytes(self.region(8))
        bridge = support.bridge(ui_root=self.ui, surfaces=surfaces)
        # The region sits at the start of the RAM aperture, so the
        # fixture is the region rather than half a gigabyte of run-up.
        bridge._board = {
            "NOVA_BOARD_PHYS_RAM_BASE": 0,
            "NOVA_BOARD_TRACE_PA": 0,
            "NOVA_BOARD_TRACE_SIZE": REGION_SIZE,
        }
        self.addCleanup(bridge._trace_service.drop)

        bridge._trace_service.pump()

        published = bridge.store.drain()
        summary = [frame for frame in published if frame["topic"] == "trace"]
        rec = recording.Recording(directory=self.directory, meta={}, frames=published)
        # One pair: the newest record that drain took in, against the
        # frame that reported it.
        self.assertEqual(rec.drains, ((records(8)[-1].ts, summary[-1]["ts"]),))


class SeekTest(unittest.TestCase):
    """Going back to a moment, from an index the stream produced.

    The index is folded from the frames at load, not stored as keyframes, so it is a function of
    the one description of the run and cannot silently disagree with it.
    """

    def stream(self, count: int) -> list[dict]:
        frames = []
        for index in range(count):
            frames.append({
                "seq": index, "topic": "sched.cpu", "kind": "snapshot", "ts": index * 10,
                "src": "S", "data": {"values": [{"current": index}]},
            })
            frames.append({
                "seq": index, "topic": "trace", "kind": "event", "ts": index * 10 + 1,
                "src": "T", "data": {"span": {"to": index * 1000}},
            })
        return frames

    def test_the_state_at_a_moment_is_the_stream_folded_to_it(self):
        rec = recording.Recording(directory=Path("."), meta={}, frames=self.stream(900))
        self.assertEqual(rec.at(0)["sched.cpu"]["data"]["values"], [{"current": 0}])
        self.assertEqual(rec.at(5_000)["sched.cpu"]["data"]["values"], [{"current": 500}])
        self.assertEqual(rec.at(1 << 40)["sched.cpu"]["data"]["values"], [{"current": 899}])

    def test_the_checkpoint_interval_cannot_change_an_answer(self):
        """The index accelerates the fold; it never replaces it. Checked
        at every interval including the degenerate one — a single
        checkpoint at the start, equivalent to having none.
        """
        frames = self.stream(900)
        at_every = {
            every: recording.Recording(
                directory=Path("."), meta={}, frames=frames,
                marks=recording.fold(frames, every=every),
            )
            for every in (1, 7, 256, len(frames) + 1)
        }
        self.assertGreater(len(at_every[7].marks), len(at_every[256].marks))
        self.assertEqual(len(at_every[len(frames) + 1].marks), 1)
        for ts in (0, 137, 4_321, 8_990, 1 << 40):
            answers = [rec.at(ts) for rec in at_every.values()]
            with self.subTest(ts=ts):
                self.assertTrue(all(answer == answers[0] for answer in answers))

    def test_an_index_cannot_be_held_without_being_derived(self):
        """The same argument as not writing keyframes into the file, one
        level in: a Recording that had to be handed its index would have
        a caller who could forget, and a stale index is invisible
        because it is what gets read."""
        rec = recording.Recording(directory=Path("."), meta={}, frames=self.stream(900))
        self.assertEqual(rec.marks, recording.fold(rec.frames))
        self.assertEqual(rec.topics, ("sched.cpu",))
        self.assertEqual(len(rec.drains), 900)

    def test_the_topology_is_not_folded_into_the_state(self):
        """It is the world, published once and answered from the store;
        replaying it as a panel value would put a phase in a table."""
        frames = [{"seq": 1, "topic": "topo", "kind": "snapshot", "ts": 0,
                   "src": "bridge", "data": {"stops": []}}]
        rec = recording.Recording(directory=Path("."), meta={}, frames=frames)
        self.assertNotIn("topo", rec.at(1 << 40))
        self.assertEqual(rec.topics, ())

    def test_a_record_is_placed_at_the_drain_that_took_it_in(self):
        """Two clocks. Records carry the machine's, frames the bridge's,
        and every drain summary carries both — so the pairs are already
        in the stream and nothing has to be interpolated."""
        frames = self.stream(10)
        rec = recording.Recording(directory=Path("."), meta={}, frames=frames)
        # Stamped 3500: the first drain whose span reached it is the one
        # at 4000, published at ts 41.
        self.assertEqual(rec.wire_ts(3_500), 41)
        self.assertEqual(rec.wire_ts(0), 1)
        # Past the end of the run: the last frame there is.
        self.assertEqual(rec.wire_ts(1 << 40), frames[-1]["ts"])


class CursorTest(Recorded):
    """One number moves the strip, the panels and the console."""

    def recorded(self):
        recorder = self.recorder({"freq_hz": 1_000_000})
        for index in range(4):
            recorder.frame({"seq": index * 2, "topic": "sched.cpu", "kind": "snapshot",
                            "ts": index * 10, "src": "S",
                            "data": {"values": [{"current": index}]}})
            recorder.frame({"seq": index * 2 + 1, "topic": "trace", "kind": "event",
                            "ts": index * 10 + 1, "src": "T",
                            "data": {"span": {"to": index * 100}}})
        # A topic the run only reads once, late: the S poller publishes
        # on change, so a value first seen halfway through is ordinary.
        recorder.frame({"seq": 99, "topic": "dev.dma", "kind": "snapshot", "ts": 35,
                        "src": "S", "data": {"values": {"count_": 1}}})
        recorder.close()
        return recording.load(self.directory)

    def bridge(self):
        bridge = support.bridge(ui_root=self.ui)
        bridge.load_replay(self.recorded())
        return bridge

    @staticmethod
    def ask(bridge, ts: int) -> None:
        async def answered():
            support.ask(bridge, json.dumps({
                "topic": "cursor",
                "data": {"ts": ts},
                "request_id": "cursor:1",
            }))
            await bridge.settled()

        asyncio.run(answered())

    def test_a_seek_answers_with_the_panels_of_that_moment(self):
        bridge = self.bridge()
        bridge.store.drain()
        self.ask(bridge, 150)
        frames = bridge.store.drain()

        panels = [f for f in frames if f["topic"] == "sched.cpu"]
        self.assertEqual(len(panels), 1)
        # ts 150 falls in the drain whose span reached 200, published at
        # wire 21 — by then the reading had advanced to 2.
        self.assertEqual(panels[0]["data"]["values"], [{"current": 2}])
        cursor = [f for f in frames if f["topic"] == "cursor"]
        self.assertEqual(cursor[0]["data"], {"ts": 150, "wire": 21, "unread": ["dev.dma"]})

    def test_a_moment_before_a_topic_was_read_says_so(self):
        """Silence about it would leave the topic's later reading on
        screen — a value the machine had not produced at the moment the
        reader asked to be returned to."""
        bridge = self.bridge()
        bridge.store.drain()
        self.ask(bridge, 0)
        cursor = [f for f in bridge.store.drain() if f["topic"] == "cursor"]
        self.assertEqual(cursor[0]["data"]["unread"], ["dev.dma"])

        # And once the run has read it, it stops being unread.
        bridge.store.drain()
        self.ask(bridge, 1 << 40)
        cursor = [f for f in bridge.store.drain() if f["topic"] == "cursor"]
        self.assertEqual(cursor[0]["data"]["unread"], [])

    def test_the_panels_arrive_as_ordinary_snapshots(self):
        """A seek that sent a payload of its own would teach the client
        a second way to take a value, and the two would come to
        disagree about which is a reading."""
        bridge = self.bridge()
        bridge.store.drain()
        self.ask(bridge, 0)
        for frame in bridge.store.drain():
            if frame["topic"] == "sched.cpu":
                self.assertEqual(frame["kind"], "snapshot")
                self.assertIn("values", frame["data"])
                self.assertEqual(frame["src"], "S")

    def test_a_live_bridge_has_only_now(self):
        """A panel returned to an earlier reading on a running machine
        would be showing a value nothing can be checked against."""
        bridge = support.bridge(ui_root=self.ui)
        bridge.store.drain()
        support.ask(bridge, json.dumps({
            "topic": "cursor",
            "data": {"ts": 5},
            "request_id": "cursor:2",
        }))
        said = [f["data"].get("reason", "") for f in bridge.store.drain()]
        self.assertTrue(any("only a replay" in text for text in said), said)


class WrittenRunTest(Recorded):
    """A whole run built by the writer rather than kept as a file.

    A recording stored in the tree has a version somebody types; written
    here, both version and shape are whatever the code produces."""

    def kinds(self) -> list[trace.Record]:
        """One record of every kind the catalogue names."""
        return [
            trace.Record(ts=10_000 + index, code=entry.code, cpu=index % 2,
                         a=index + 1, b=1_000, c=5_000)
            for index, entry in enumerate(events.EVENTS)
        ]

    def written(self) -> recording.Recording:
        """The run a bridge writes: a world, two topics first read at
        different moments, and the whole record family."""
        recorder = self.recorder({"freq_hz": 62_500_000})
        recorder.frame({"seq": 1, "topic": "topo", "kind": "snapshot", "ts": 0,
                        "src": "bridge", "data": {"demo": "10_console_mux"}})
        recorder.frame({"seq": 2, "topic": "sched.cpu", "kind": "snapshot", "ts": 10,
                        "src": "S", "data": {"values": [{"current": 0}]}})
        recorder.frame({"seq": 3, "topic": "dev.dma", "kind": "snapshot", "ts": 30,
                        "src": "S", "data": {"values": {"count_": 1}}})
        recorder.drained(self.kinds())
        recorder.close()
        return recording.load(self.directory)

    def test_the_version_a_reader_takes_is_the_one_the_writer_stamped(self):
        """Nothing between the two names a number: the writer stamps
        what it wrote and the loader refuses anything else."""
        run = self.written()
        self.assertEqual(run.meta["v"], recording.VERSION)
        self.assertTrue(run.meta["complete"])

    def test_every_record_kind_survives_the_file(self):
        """A file holds whichever kinds its run happened to emit; the
        catalogue is what the writer has to carry unchanged."""
        run = self.written()
        self.assertEqual({record.code for record in run.records}, set(events.BY_CODE))
        self.assertEqual(run.records, self.kinds())

    def test_a_cursor_late_in_the_run_reads_more_than_one_early(self):
        """Topics are read as the run produces them, so a moment early
        in it holds fewer readings than its end."""
        run = self.written()
        first, last = run.frames[0]["ts"], run.frames[-1]["ts"]
        self.assertLess(len(run.at(first)), len(run.at(last)))
