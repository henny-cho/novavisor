"""What an evidence bundle keeps, what a run boots, and what waiting cannot fix."""

from __future__ import annotations

import os
import signal
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from novakit.core import config
from novakit.image import elfsym
from novakit.machine import regions
from novakit.services import artifacts, cmake, expect, report, steps


class EvidenceTest(unittest.TestCase):
    """A failure bundle holds images the same way a snapshot does."""

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="nova-ev-")))
        self.paths = report.ArtifactPaths(self.root)
        self.paths.initialize()

    def image(self, at: Path) -> Path:
        at.parent.mkdir(parents=True, exist_ok=True)
        at.write_bytes(b"an image")
        return at

    def test_a_kept_image_is_checksummed(self):
        """Or the bundle's sha256sums would not cover what it copied."""
        evidence = report.Evidence(self.paths)
        evidence.keep(self.image(self.root / "src" / "novavisor.elf"), "variant-1-novavisor.elf")
        evidence.finish()
        sums = (evidence.root / "sha256sums.txt").read_text()
        self.assertIn("variant-1-novavisor.elf\n", sums)

    def test_a_second_collector_keeps_the_first_ones_checksums(self):
        """A failed soak inside a lane collects twice into one directory."""
        first = report.Evidence(self.paths)
        first.keep(self.image(self.root / "src" / "novavisor.elf"), "variant-1-novavisor.elf")
        first.finish()
        second = report.Evidence(self.paths)
        second.keep(self.image(self.root / "other" / "guest.bin"))
        second.finish()
        sums = (second.root / "sha256sums.txt").read_text()
        self.assertIn("variant-1-novavisor.elf\n", sums)
        self.assertIn("guest.bin\n", sums)

    def test_a_new_run_starts_from_an_empty_bundle(self):
        stale = report.Evidence(self.paths)
        stale.keep(self.image(self.root / "old" / "guest.bin"))
        self.paths.initialize()
        self.assertFalse((self.root / "evidence").exists())

    def test_an_image_that_is_not_there_is_skipped_not_raised(self):
        evidence = report.Evidence(self.paths)
        evidence.keep(self.root / "absent.elf")
        self.assertEqual(list(evidence.root.iterdir()), [])

    def test_a_new_run_clears_only_the_names_it_makes(self):
        """`--artifacts` may name a directory that holds more than evidence, a build's own among them."""
        built = self.image(self.root / "novavisor.elf")
        kept = [self.paths.verify_run("10_console_mux", 1), self.paths.repeat_run(3, 2)]
        for run in kept:
            for path in (run.tail, run.diagnostics, run.trace):
                path.touch()
            self.image(run.image)
        self.paths.initialize()
        self.assertEqual(sorted(self.root.iterdir()), [built])

    def test_attempts_of_one_variant_keep_one_image(self):
        first, second, other = (self.paths.repeat_run(*run) for run in ((1, 1), (2, 1), (2, 2)))
        self.assertEqual(first.image, second.image)
        self.assertNotIn(other.image, (first.image, second.image))
        self.assertEqual(len({first.trace, second.trace, other.trace}), 3)

    def test_a_kept_preset_carries_its_image(self):
        with mock.patch.object(report.config, "BUILD_ROOT", self.root / "build"):
            self.image(self.root / "build" / "p" / "novavisor.elf")
            evidence = report.Evidence(self.paths)
            evidence.keep_preset("p")
        self.assertTrue((evidence.root / "p-novavisor.elf").is_file())


class OwnImageTest(unittest.TestCase):
    """What a run boots is its own copy, whatever the build tree holds by then."""

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="nova-own-")))
        self.built = self.root / "novavisor.elf"
        self.own = self.root / "run" / "novavisor.elf"
        self.own.parent.mkdir()

    def test_a_scenario_boots_the_image_its_run_keeps(self):
        with (
            mock.patch.object(artifacts, "build_demos", return_value=self.root),
            mock.patch.object(artifacts.cmake, "build", side_effect=lambda _spec, into: into) as build,
            mock.patch.object(artifacts, "build_qemu_cmd", side_effect=lambda elf, *_: ["qemu", str(elf)]),
            mock.patch.object(artifacts, "prepare_payload_manifest", return_value=config.DEFAULT_PAYLOADS),
        ):
            scenario = artifacts.scenario_for("demo", {}, {}, into=self.own)
        self.assertEqual(build.call_args.args[1], self.own)
        self.assertEqual((scenario.elf, scenario.command), (self.own, ("qemu", str(self.own))))

    def test_the_next_build_leaves_an_earlier_runs_image_alone(self):
        def build(spec) -> Path:
            self.built.write_text(spec)
            return self.built

        with mock.patch.object(cmake, "_build", side_effect=build):
            self.assertEqual(cmake.build("one", self.own), self.own)
            self.assertEqual(cmake.build("two"), self.built)
        self.assertEqual((self.own.read_text(), self.built.read_text()), ("one", "two"))


class SoleBuilderTest(unittest.TestCase):
    """One build at a time in a tree, whichever process runs it."""

    # Builds by writing its own name into the one output, slowly enough for another to come between.
    BUILDER = (
        "import pathlib, signal, sys, time\n"
        "from novakit.core import config\n"
        "from novakit.services import cmake\n"
        "config.REPO = root = pathlib.Path(sys.argv[1])\n"
        "def build(name):\n"
        "    (root / 'built').write_text(name); time.sleep(0.3)\n"
        "    return root / 'built'\n"
        "cmake._build = build\n"
        "signal.signal(signal.SIGINT, signal.default_int_handler)\n"  # a suite in the background ignores it
        "try: cmake.build(sys.argv[2], root / sys.argv[2])\n"
        "except KeyboardInterrupt: sys.exit(130)\n"
    )

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="nova-tree-")))

    def builder(self, name: str) -> subprocess.Popen:
        return subprocess.Popen(
            [sys.executable, "-c", self.BUILDER, str(self.root), name],
            stderr=subprocess.PIPE, text=True, start_new_session=True,
        )

    def test_builds_at_once_each_keep_what_they_built(self):
        names = ("one", "two", "three")
        for builder in [self.builder(name) for name in names]:
            _, said = builder.communicate(timeout=30)
            self.assertEqual(builder.returncode, 0, said)
        self.assertEqual([(self.root / name).read_text() for name in names], list(names))

    def test_an_interrupt_ends_the_wait_for_another_build(self):
        with mock.patch.object(config, "REPO", self.root), cmake.sole_builder():
            waiting = self.builder("late")
            for line in waiting.stderr:
                if line.startswith("$"):  # the wait has begun
                    break
            os.killpg(waiting.pid, signal.SIGINT)
            waiting.communicate(timeout=30)
        self.assertEqual(waiting.returncode, 130)
        self.assertFalse((self.root / "late").exists())


class WaitingTest(unittest.TestCase):
    """What every kind of step makes of a machine that cannot answer it, whichever reader said so."""

    STEPS = {
        "observe": ({"observe": "sched.cpu"}, "reading"),
        "event": ({"event": "smmu.attach"}, "after_anchor"),
        "command": ({"command": "stop 0"}, "writer"),
        "walk": ({"walk": "el2.s1", "address": "0x0"}, "walk"),
    }

    def outcomes(self, error: Exception) -> dict[str, object]:
        found = {}
        for name, (step, asked) in self.STEPS.items():
            machine = mock.Mock(**{f"{asked}.side_effect": error})
            found[name] = steps.handlers_for(machine, ())[name](step)()
        return found

    def test_only_what_the_image_answers_is_read_ahead_of_the_machine(self):
        timer = {"timer": "nova::g_timer_set[0]"}
        for step, reads in (
            ({"pattern": "ready"}, False),
            ({"command": "stop 0"}, False),
            ({"event": "timer.late"}, False),
            ({"event": "vgic.private", "where": {"vintid": 27}}, False),
            ({"event": "timer.late", "where": timer}, True),
            ({"observe": "sched.cpu"}, True),
            ({"walk": "el2.s1", "address": "0x0"}, True),
        ):
            with self.subTest(step=step):
                machine = mock.Mock()
                steps.handlers_for(machine, (step,))
                self.assertEqual(machine.view.called, reads)

    def test_a_walk_step_reads_what_the_named_regime_says(self):
        """Not what the translation beneath says of the same page, and nothing where the walk faulted."""
        beneath = {"output": "0x80001000", "fault": "", "x": True, "memory": "normal-wb"}
        own = {"output": "0x1000", "fault": "", "x": False, "memory": "normal-nc"}
        faulted = {"output": None, "fault": "translation"}
        for probe, through, equals in (
            (own, {"probe": beneath}, {"through": "0x80001000", "x": False, "memory": "normal-nc"}),
            (faulted, None, {"fault": "translation", "x": None, "memory": None}),
        ):
            with self.subTest(equals=equals):
                answer = {"probe": probe, "through": through, "moving": False}
                machine = mock.Mock(**{"walk.return_value": answer})
                step = {"walk": "vm0.v0.el1.low", "address": "0x0", "equals": equals}
                self.assertTrue(steps.handlers_for(machine, ())["walk"](step)().done)

    def test_a_machine_not_there_yet_is_waited_for(self):
        for error in (regions.NotYet("no ring"), elfsym.TornRead("mid-copy")):
            for name, outcome in self.outcomes(error).items():
                self.assertEqual((outcome.done, outcome.error), (False, ""), name)

    def test_a_layout_no_wait_would_change_fails_at_once(self):
        said = self.outcomes(regions.LayoutMismatch("version 9"))
        self.assertEqual(said, dict.fromkeys(self.STEPS, expect.step_failed("version 9")))


if __name__ == "__main__":
    unittest.main()
