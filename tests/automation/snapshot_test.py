"""What an image has to carry when it is copied, and what waiting cannot fix.

`observe` and `walk` steps read an image through the view beside it, so a copy must carry it.
A run's own image and both evidence bundles copy through `observe.copy_image`: the rule is
checked once, then each caller is checked to reach it.
"""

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
from novakit.image import elfsym, observe
from novakit.machine import regions
from novakit.services import artifacts, cmake, expect, report, steps


class CopyImageTest(unittest.TestCase):
    """The one rule every copy site shares."""

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="nova-img-")))
        (self.root / "kept").mkdir()
        self.elf = self.root / "novavisor.elf"
        self.elf.write_bytes(b"an image")

    def test_the_view_travels_with_the_elf(self):
        observe.artifact_of(self.elf).write_text("{}")
        into = self.root / "kept" / "novavisor.elf"
        copied = observe.copy_image(self.elf, into)
        self.assertEqual(copied, (into, observe.artifact_of(into)))
        self.assertTrue(all(path.is_file() for path in copied))

    def test_a_rename_carries_the_view_to_the_matching_name(self):
        """Only observe.artifact_of names a view, at both ends."""
        observe.artifact_of(self.elf).write_text("{}")
        into = self.root / "kept" / "variant-1-novavisor.elf"
        copied = observe.copy_image(self.elf, into)
        self.assertEqual(copied[1].name, "variant-1-novavisor.observe.json")

    def test_a_source_without_a_view_copies_the_elf_alone(self):
        """No invented view: the reader reports the real absence by name."""
        into = self.root / "kept" / "novavisor.elf"
        self.assertEqual(observe.copy_image(self.elf, into), (into,))
        self.assertFalse(observe.artifact_of(into).exists())
        with self.assertRaises(observe.Stale):
            observe.view_of(into)

    def test_a_directory_that_went_away_is_not_made_again(self):
        """A build that outlived its run would leave an image nobody removes."""
        with self.assertRaises(FileNotFoundError):
            observe.copy_image(self.elf, self.root / "gone" / "novavisor.elf")
        self.assertFalse((self.root / "gone").exists())


class EvidenceTest(unittest.TestCase):
    """A failure bundle holds images the same way a snapshot does."""

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="nova-ev-")))
        self.paths = report.ArtifactPaths(self.root)
        self.paths.initialize()

    def image(self, at: Path) -> Path:
        at.parent.mkdir(parents=True, exist_ok=True)
        at.write_bytes(b"an image")
        observe.artifact_of(at).write_text("{}")
        return at

    def test_a_kept_image_checksums_both_files(self):
        """Or the bundle's sha256sums would not cover what it copied."""
        evidence = report.Evidence(self.paths)
        evidence.keep_image(self.image(self.root / "src" / "novavisor.elf"), "variant-1-novavisor.elf")
        evidence.finish()
        sums = (evidence.root / "sha256sums.txt").read_text()
        self.assertIn("variant-1-novavisor.elf\n", sums)
        self.assertIn("variant-1-novavisor.observe.json\n", sums)

    def test_a_second_collector_keeps_the_first_ones_checksums(self):
        """A failed soak inside a lane collects twice into one directory."""
        first = report.Evidence(self.paths)
        first.keep_image(self.image(self.root / "src" / "novavisor.elf"), "variant-1-novavisor.elf")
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
        evidence.keep_image(self.root / "absent.elf")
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
        self.assertEqual(sorted(self.root.iterdir()), sorted((built, observe.artifact_of(built))))

    def test_attempts_of_one_variant_keep_one_image(self):
        first, second, other = (self.paths.repeat_run(*run) for run in ((1, 1), (2, 1), (2, 2)))
        self.assertEqual(first.image, second.image)
        self.assertNotIn(other.image, (first.image, second.image))
        self.assertEqual(len({first.trace, second.trace, other.trace}), 3)

    def test_a_kept_preset_carries_the_view_too(self):
        with mock.patch.object(report.config, "BUILD_ROOT", self.root / "build"):
            self.image(self.root / "build" / "p" / "novavisor.elf")
            evidence = report.Evidence(self.paths)
            evidence.keep_preset("p")
        self.assertTrue((evidence.root / "p-novavisor.observe.json").is_file())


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
            observe.artifact_of(self.built).write_text(f"{spec}'s view")
            return self.built

        with mock.patch.object(cmake, "_build", side_effect=build):
            self.assertEqual(cmake.build("one", self.own), self.own)
            self.assertEqual(cmake.build("two"), self.built)
        self.assertEqual((self.own.read_text(), self.built.read_text()), ("one", "two"))
        self.assertEqual(observe.artifact_of(self.own).read_text(), "one's view")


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
            found[name] = steps.handlers_for(machine)[name](step)()
        return found

    def test_a_machine_not_there_yet_is_waited_for(self):
        for error in (regions.NotYet("no ring"), elfsym.TornRead("mid-copy")):
            for name, outcome in self.outcomes(error).items():
                self.assertEqual((outcome.done, outcome.error), (False, ""), name)

    def test_a_layout_no_wait_would_change_fails_at_once(self):
        said = self.outcomes(regions.LayoutMismatch("version 9"))
        self.assertEqual(said, dict.fromkeys(self.STEPS, expect.step_failed("version 9")))

    def test_a_stale_view_is_not_something_to_wait_for(self):
        """Every Stale says "rebuild", so no amount of polling makes it true."""
        self.assertFalse(issubclass(observe.Stale, regions.NOT_YET))


if __name__ == "__main__":
    unittest.main()
