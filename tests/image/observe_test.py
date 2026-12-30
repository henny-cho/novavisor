"""What the image answers an observer, and what it is refused for."""

from __future__ import annotations

import importlib.util
import struct
import tempfile
import unittest
from pathlib import Path

from novakit.image import abi, elfsym, observe
from tests.support import image as shared_image

ELF = shared_image.ELF


@unittest.skipUnless(ELF.is_file(), "debug ELF not built")
@unittest.skipUnless(importlib.util.find_spec("elftools"), "pyelftools is not installed")
class AgainstTheImageTest(unittest.TestCase):
    def test_a_name_the_image_does_not_carry_is_absent(self):
        """A profile composing no SMMU has no stream table: a fact about the composition, not a broken manifest."""
        view = observe.resolve(ELF, [("sched.ghost", "nova::vcpu::g_no_such_global", ())], ["nova::no_such_stop"])
        self.assertEqual(view.absent, ("sched.ghost", "nova::no_such_stop"))

    def test_a_member_the_image_no_longer_has_is_refused(self):
        """The rename that still resolves: the global is there and the member the manifest reads out of it is not."""
        with self.assertRaisesRegex(ValueError, "no_such_member"):
            observe.resolve(ELF, [("sched.ghost", "nova::vcpu::g_vcpus", ("no_such_member",))], [])

    def test_a_wire_struct_is_read_as_the_compiler_lays_it_out(self):
        wires = ((abi.TRACE, "trace", ("Record", "Header")), (abi.TELEMETRY_WIRE, "telemetry", ("Header", "Descriptor")),
                 (abi.COMMAND, "command", ("Record", "Header", "Row")))
        with elfsym.opened(ELF) as image:
            index = elfsym.ElfIndex(image)
            for path, space, names in wires:
                for name in names:
                    with self.subTest(space=space, name=name):
                        read = abi.read_struct(path, name)
                        built = index._resolve_type(index._structs()[f"nova::{space}::{name}"][0])  # noqa: SLF001
                        self.assertEqual(
                            {field.name: (field.offset, field.type.size) for field in built.fields},
                            {member: (at, struct.calcsize(code)) for member, (at, code) in read.members.items()},
                        )
                        self.assertEqual(built.size, read.size)

    def test_an_image_that_is_not_whole_says_to_rebuild_it(self):
        """One a link is still writing, and one linked before it carried a section this reads."""
        with tempfile.TemporaryDirectory() as directory:
            cut = Path(directory) / "novavisor.elf"
            cut.write_bytes(ELF.read_bytes()[:4096])
            with self.assertRaisesRegex(ValueError, "rebuild it"):
                observe.resolve(cut, [], [])
        with elfsym.opened(ELF) as image, self.assertRaisesRegex(ValueError, "no .nova_older section; rebuild it"):
            elfsym.section(image, ".nova_older")

    def test_a_stop_reads_its_registers_by_the_names_the_source_gives_them(self):
        taken = shared_image.view().parameters
        self.assertEqual(taken["nova::vgic::post_spi_tracked"], (("vm", 8), ("vintid", 4), ("physical_intid", 4)))
        self.assertEqual(taken["nova::psci_component::handle_hvc"], (("call", 8),))  # a reference: its address
        self.assertEqual(taken["nova::core_gic::drain"], ())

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
            "sched.cpu": "Cpu", "sched.affinity": "VcpuSlot", "timer.cntvoff": "Vm", "smmu.stream": "", "sched.slice": "",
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
        self.assertEqual(labels[0x16], "HvcAa64")
        self.assertEqual(labels[0x24], "DataAbortLower")
        # The lifecycle claim's phases, which the PSCI·SMP drawer names.
        self.assertEqual(
            view.enums[observe.PHASE_ENUM], {0: "Idle", 1: "Reserved", 2: "Quiescing", 3: "Booting", 4: "Isolated"}
        )
