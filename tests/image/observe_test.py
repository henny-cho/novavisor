"""The observation view as a written document: what it keeps, and what it refuses.

The view lets the walk happen once, in the build. That is safe only if reading it back answers
as the walk did and a document answering another question (an older manifest, another image, a
shape this reader predates) is refused rather than believed.
"""

from __future__ import annotations

import dataclasses
import importlib.util
import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from novakit.image import elfsym, observe
from tests.support import image as shared_image

ELF = shared_image.ELF

_U64 = elfsym.TypeInfo("uint", 8, name="unsigned long")
_STATE = elfsym.TypeInfo("enum", 4, name="State", enumerators=((0, "kOff"), (2, "kOn")))
_SLOT = elfsym.TypeInfo(
    "struct",
    16,
    name="Slot",
    fields=(
        elfsym.Field("deadline", 0, _U64),
        elfsym.Field("state", 8, _STATE),
        elfsym.Field("armed", 12, elfsym.TypeInfo("bool", 1)),
    ),
)


def _view() -> observe.View:
    """A view with one of every shape the encoder has a branch for."""
    return observe.View(
        {
            "timer.queue": elfsym.ResolvedSymbol(
                "nova::soft_timer::(anonymous)::g_queue",
                0x4008_0000,
                32,
                elfsym.TypeInfo("array", 32, element=_SLOT, count=2, index="Cpu"),
            ),
            "sched.cpu": elfsym.ResolvedSymbol("nova::vcpu::g_sched", 0x4008_1000, 8, _U64),
            # A per-core table: each element padded out to its own cache line.
            "timer.programmed": elfsym.ResolvedSymbol(
                "nova::soft_timer::(anonymous)::g_programmed",
                0x4008_3000,
                128,
                elfsym.TypeInfo("array", 128, element=dataclasses.replace(_U64, stride=64), count=2),
            ),
        },
        elfsym.SymbolTable({"_ZN4nova4vcpu7g_schedE": (0x4008_1000, 8)}),
        {"nova::(anonymous)::g_vttbr": elfsym.ResolvedSymbol("g_vttbr", 0x4008_2000, 8, _U64)},
        {"nova::vcpu::g_sched": 0x4008_1000},
        {observe.EC_ENUM: {0x16: "kHvcAa64", 0x24: "kDataAbortLower"}},
        timers={0x4008_4000: "nova::vcpu::g_slice[0]", 0x4008_4040: "nova::vcpu::g_slice[1]"},
    )


def _same(case: unittest.TestCase, left: observe.View, right: observe.View) -> None:
    case.assertEqual(left.resolved, right.resolved)
    case.assertEqual(left.walk, right.walk)
    case.assertEqual(left.addresses, right.addresses)
    case.assertEqual(left.enums, right.enums)
    case.assertEqual(left.symbols.entries, right.symbols.entries)
    case.assertEqual(left.timers, right.timers)


class RoundTripTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.elf = Path(directory.name) / "novavisor.elf"
        self.elf.write_bytes(b"\x7fELF pretend")
        self.artifact = observe.artifact_of(self.elf)

    def write(self, view: observe.View | None = None) -> None:
        self.artifact.write_text(observe.dumps(view or _view(), self.elf))

    def test_what_comes_back_is_what_went_in(self):
        self.write()
        _same(self, _view(), observe.load(self.artifact, self.elf))

    def test_a_document_this_reader_predates_is_refused(self):
        self.write()
        document = json.loads(self.artifact.read_text())
        document["format"] = observe.FORMAT + 1
        self.artifact.write_text(json.dumps(document))
        with self.assertRaises(observe.Stale):
            observe.load(self.artifact, self.elf)

    def test_a_view_of_another_image_is_refused(self):
        """The rebuild writes the same path, so the image has to be told
        apart by what is in it."""
        self.write()
        self.elf.write_bytes(b"\x7fELF pretend, relinked")
        with self.assertRaises(observe.Stale):
            observe.load(self.artifact, self.elf)

    def test_a_document_that_is_not_one_is_refused(self):
        self.artifact.write_text("{not json")
        with self.assertRaises(observe.Stale):
            observe.load(self.artifact, self.elf)

    def test_a_document_missing_what_it_claims_to_carry_is_refused(self):
        """Past the three names, so it says it is this document. A
        fragment decoded into panels is worse than a refusal."""
        self.write()
        document = json.loads(self.artifact.read_text())
        del document["walk"]
        self.artifact.write_text(json.dumps(document))
        with self.assertRaises(observe.Stale):
            observe.load(self.artifact, self.elf)

    def test_a_view_answering_an_older_manifest_is_refused(self):
        """The quiet one. Adding a topic changes no image and moves no
        file, so every other check passes and the new panel is simply
        absent."""
        self.write()
        asked = (*observe.OBSERVED, observe.Want("sched.ghost", "nova::vcpu::g_sched"))
        with mock.patch.object(observe, "OBSERVED", asked):
            with self.assertRaises(observe.Stale):
                observe.load(self.artifact, self.elf)


# The generator records which CPU pairing configure settled on, so
# every invocation here states one. The default board's is enough: what
# these cases are about is the walk, not the pairing.
CPU_PAIR = ("--build-cpu", "a57-baseline", "--runtime-cpu", "a57")


@unittest.skipUnless(ELF.is_file(), "debug ELF not built")
@unittest.skipUnless(importlib.util.find_spec("elftools"), "pyelftools is not installed")
class AgainstTheImageTest(unittest.TestCase):
    """The document survives the real thing, not just a fixture."""

    def test_the_walk_and_the_document_answer_alike(self):
        view = shared_image.view()
        with tempfile.TemporaryDirectory() as directory:
            artifact = Path(directory) / "novavisor.observe.json"
            artifact.write_text(observe.dumps(view, ELF))
            _same(self, view, observe.load(artifact, ELF))

    def test_the_generator_writes_a_view_and_what_it_read(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "novavisor.observe.json"
            depfile = Path(directory) / "novavisor.observe.json.d"
            code = observe.main(
                ["--elf", str(ELF), "--out", str(out), "--depfile", str(depfile),
                 *CPU_PAIR]
            )
            self.assertEqual(code, 0)
            self.assertEqual(observe.load(out, ELF).enums, shared_image.view().enums)

            # The build reruns the generator when any of these move, and
            # the manifest is the one that never relinks the image.
            rule = depfile.read_text()
            self.assertTrue(rule.startswith(f"{out}:"), rule[:120])
            for module in ("image/observe.py", "image/elfsym.py"):
                self.assertIn(module, rule)

    def test_a_name_the_image_does_not_carry_is_recorded_as_absent(self):
        """A profile composing no SMMU has no stream table, and that is
        a fact about the composition, not a broken manifest. The full
        profile is where an absence means a rename, and the manifest
        check is what holds it to having none."""
        asked = (*observe.OBSERVED, observe.Want("sched.ghost", "nova::vcpu::g_no_such_global"))
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "novavisor.observe.json"
            with mock.patch.object(observe, "OBSERVED", asked):
                self.assertEqual(observe.main(["--elf", str(ELF), "--out", str(out), *CPU_PAIR]), 0)
                view = observe.load(out, ELF)
                # Absence is relative to the manifest in force, so it is
                # read where that manifest is.
                self.assertIn("sched.ghost", view.absent)
                self.assertNotIn("sched.ghost", view.resolved)

    def test_a_member_the_image_no_longer_has_stops_the_build(self):
        """The rename that still resolves: the global is there and the
        member the manifest reads out of it is not. That one fails at
        the change that caused it, not in a lane later."""
        asked = (
            *observe.OBSERVED,
            observe.Want("sched.ghost", "nova::vcpu::g_vcpus", ("no_such_member",)),
        )
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / "novavisor.observe.json"
            with mock.patch.object(observe, "OBSERVED", asked):
                self.assertEqual(observe.main(["--elf", str(ELF), "--out", str(out), *CPU_PAIR]), 1)
            self.assertFalse(out.exists(), "a refused resolve left a view behind")

    def test_every_soft_timer_is_named_by_the_variable_that_holds_it(self):
        """The image is the table of owners: a per-core timer is labelled
        per core at its padded stride, a per-vCPU one per slot, and a lone
        one by its name, anonymous namespaces dropped."""
        timers = shared_image.view().timers
        by_label = {label: address for address, label in timers.items()}
        for label in ("nova::vcpu::g_slice[0]", "nova::g_timer_set[0]", "nova::g_heartbeat[0]",
                      "nova::vm_power::g_quiesce_timer[0]", "nova::command::g_tick"):
            with self.subTest(timer=label):
                self.assertIn(label, by_label)
        self.assertEqual(by_label["nova::vcpu::g_slice[1]"] - by_label["nova::vcpu::g_slice[0]"], 64)
        self.assertEqual(len(set(timers)), len(timers))

    def test_an_array_says_what_indexes_it(self):
        """The type is the only place that says it: two arrays of eight can be eight vCPUs or eight of anything."""
        resolved = shared_image.view().resolved
        for topic, index in {
            "sched.cpu": "Cpu", "sched.slots": "VcpuSlot", "timer.cntvoff": "Vm", "smmu.stream": "", "sched.slice": "",
        }.items():
            with self.subTest(topic=topic):
                self.assertEqual(resolved[topic].type.index, index)

    def test_every_enum_the_ui_speaks_is_in_the_view(self):
        view = shared_image.view()
        for name in observe.ENUMS:
            with self.subTest(enum=name):
                self.assertTrue(view.enums[name])
        # Two the board leans on: the guest gate and the MMIO trap path.
        labels = view.enums[observe.EC_ENUM]
        self.assertGreater(len(labels), 10)
        self.assertEqual(labels[0x16], "kHvcAa64")
        self.assertEqual(labels[0x24], "kDataAbortLower")
        # The lifecycle claim's phases, which the PSCI·SMP drawer names.
        self.assertEqual(
            view.enums[observe.PHASE_ENUM], {0: "kIdle", 1: "kReserved", 2: "kQuiescing", 3: "kBooting", 4: "kIsolated"}
        )
