import json
import tempfile
import unittest
import zlib
from pathlib import Path

from novakit.image import dtb
from tests import REPO

BOARD_LAYOUT = REPO / "src/hal/board/qemu_virt/include/hal/board/active/board_layout.h"

INVENTORY = """\
devices:
  - id: edu0
    device_id: 0
    compatible: qemu,edu
    streams: [0x10]
    mmio: {base: 0x10000000, size: 0x00100000}
    interrupt: {intid: 37, trigger: level}
    coherent: true
"""

TWO_GUESTS = """\
guests:
  - {name: vm0, memory_size: 0x00100000, vcpus: 1, uart: none}
  - {name: vm1, memory_size: 0x00100000, vcpus: 1, uart: none}
devices:
  - {id: edu0, owner: 1, guest_ipa: 0x10000000, virtual_intid: 48}
"""


def tables(guests, assigned, layout, payloads=None):
    return dtb.emit_tables(guests, [b"dtb"] * len(guests), payloads or [None] * len(guests), assigned, layout)


class DevicePolicyTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.inventory_path = self.root / "inventory.yml"
        self.config_path = self.root / "config.yml"
        self.inventory_path.write_text(INVENTORY)
        self.config_path.write_text(TWO_GUESTS)
        self.layout = dtb.read_layout(dtb.DEFAULT_LAYOUT, BOARD_LAYOUT)

    def tearDown(self):
        self.temp.cleanup()

    def load(self):
        inventory = dtb.load_inventory(self.inventory_path, self.layout)
        guests, assigned = dtb.load_config(self.config_path, self.layout, inventory)
        return inventory, guests, assigned

    def test_emits_runtime_policy_and_owner_only_dtb_node(self):
        inventory, guests, assigned = self.load()
        self.assertEqual(guests[0]["devices"], [])
        self.assertEqual(len(guests[1]["devices"]), 1)
        self.assertNotIn(b"qemu,edu\0", dtb.build_guest_dtb(guests[0], self.layout, "arm,cortex-a57"))
        owner_blob = dtb.build_guest_dtb(guests[1], self.layout, "arm,cortex-a57")
        self.assertIn(b"qemu,edu\0", owner_blob)
        self.assertIn(b"nova,dma-window\0", owner_blob)

        policy = tables(guests, assigned, self.layout)
        self.assertIn("AssignedDevice{.id = nova::dma::DeviceId::at<0>(), .owner = nova::VmId::at<1>()", policy)
        self.assertIn("Stream{.id = 0x10U, .owner = nova::VmId::at<1>()}", policy)
        self.assertIn(".ipa_base = 0x10000000ULL", policy)
        self.assertIn(".virtual_intid = 48", policy)

    def test_a_value_may_name_the_header_constant_that_defines_it(self):
        self.inventory_path.write_text(
            INVENTORY.replace("base: 0x10000000", "base: NOVA_BOARD_PCIE_MMIO_BASE")
            .replace("size: 0x00100000", "size: NOVA_EDU_BAR0_SIZE")
            .replace("intid: 37", "intid: NOVA_BOARD_EDU_INTID")
            .replace("streams: [0x10]", "streams: [NOVA_BOARD_EDU_STREAM_ID]")
        )
        self.config_path.write_text(TWO_GUESTS.replace("guest_ipa: 0x10000000", "guest_ipa: NOVA_EDU_BAR0_IPA"))
        inventory, _, assigned = self.load()
        device = inventory["devices"][0]
        self.assertEqual(
            (device["mmio_base"], device["mmio_size"], device["physical_intid"]),
            (self.layout["NOVA_BOARD_PCIE_MMIO_BASE"], self.layout["NOVA_EDU_BAR0_SIZE"], self.layout["NOVA_BOARD_EDU_INTID"]),
        )
        self.assertEqual(assigned[0]["guest_ipa"], self.layout["NOVA_EDU_BAR0_IPA"])
        self.assertEqual(device["streams"], [self.layout["NOVA_BOARD_EDU_STREAM_ID"]])

    def test_a_pci_location_names_the_header_slot_and_function(self):
        self.inventory_path.write_text(
            INVENTORY.replace(
                "streams: [0x10]",
                "streams: [0x10]\n    pci: { slot: NOVA_BOARD_EDU_SLOT, function: NOVA_BOARD_EDU_FUNCTION }",
            )
        )
        inventory, _, _ = self.load()
        self.assertEqual(
            inventory["devices"][0]["pci"],
            {"slot": self.layout["NOVA_BOARD_EDU_SLOT"], "function": self.layout["NOVA_BOARD_EDU_FUNCTION"]},
        )

    def test_a_pci_location_outside_the_requester_id_fields_is_refused(self):
        for pci, message in (
            ("pci: 2", "pci must be a mapping"),
            ("pci: { slot: 32, function: 0 }", "pci.slot 32"),
            ("pci: { slot: 2, function: 8 }", "pci.function 8"),
        ):
            with self.subTest(pci=pci):
                self.inventory_path.write_text(INVENTORY.replace("streams: [0x10]", f"streams: [0x10]\n    {pci}"))
                with self.assertRaisesRegex(SystemExit, message):
                    self.load()

    def test_a_stream_beyond_the_stream_table_is_refused(self):
        self.inventory_path.write_text(INVENTORY.replace("streams: [0x10]", f"streams: [{1 << dtb.STREAM_ID_BITS}]"))
        with self.assertRaisesRegex(SystemExit, "stream table"):
            self.load()

    def test_an_unknown_constant_name_is_refused(self):
        self.inventory_path.write_text(INVENTORY.replace("intid: 37", "intid: NOVA_EDU_SPY"))
        with self.assertRaisesRegex(SystemExit, "interrupt.intid must be an integer or a header constant name"):
            self.load()

    def test_rejects_invalid_owner_and_missing_stream(self):
        self.config_path.write_text(TWO_GUESTS.replace("owner: 1", "owner: 2"))
        with self.assertRaisesRegex(SystemExit, "outside the guest table"):
            self.load()

        self.inventory_path.write_text(INVENTORY.replace("streams: [0x10]", "streams: []"))
        self.config_path.write_text(TWO_GUESTS)
        with self.assertRaisesRegex(SystemExit, "at least one SID"):
            self.load()

    def test_rejects_physical_mmio_and_irq_collisions(self):
        second = """\
  - id: edu1
    device_id: 1
    compatible: qemu,edu
    streams: [0x11]
    mmio: {base: 0x10000000, size: 0x00100000}
    interrupt: {intid: 38, trigger: edge}
    coherent: false
"""
        self.inventory_path.write_text(INVENTORY + second)
        with self.assertRaisesRegex(SystemExit, "mmio overlaps"):
            self.load()

        second = second.replace("base: 0x10000000", "base: 0x11000000")
        second = second.replace("intid: 38", "intid: 37")
        self.inventory_path.write_text(INVENTORY + second)
        with self.assertRaisesRegex(SystemExit, "intid is invalid or duplicated"):
            self.load()

    def test_rejects_protected_and_guest_visible_overlaps(self):
        self.inventory_path.write_text(INVENTORY.replace("base: 0x10000000", "base: 0x40000000"))
        with self.assertRaisesRegex(SystemExit, "protected EL2 RAM"):
            self.load()

        self.inventory_path.write_text(INVENTORY)
        self.config_path.write_text(TWO_GUESTS.replace("guest_ipa: 0x10000000", "guest_ipa: 0x50000000"))
        with self.assertRaisesRegex(SystemExit, "guest_ipa overlaps guest RAM"):
            self.load()

        self.config_path.write_text(TWO_GUESTS.replace("guest_ipa: 0x10000000", "guest_ipa: 0x60000000"))
        with self.assertRaisesRegex(SystemExit, "guest_ipa overlaps IVC"):
            self.load()

    def test_only_the_device_el2_drives_may_be_assigned(self):
        self.inventory_path.write_text(INVENTORY.replace("device_id: 0", "device_id: 1"))
        with self.assertRaisesRegex(SystemExit, "no device EL2 drives"):
            self.load()


class ConfigCase(unittest.TestCase):
    """A guest config loaded against the qemu_virt layout."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.inventory_path = self.root / "inventory.yml"
        self.config_path = self.root / "config.yml"
        self.inventory_path.write_text(INVENTORY)
        self.layout = dtb.read_layout(dtb.DEFAULT_LAYOUT, BOARD_LAYOUT)

    def tearDown(self):
        self.temp.cleanup()

    def load(self, guests: str, top: str = ""):
        self.config_path.write_text(f"{top}guests:\n{guests}")
        inventory = dtb.load_inventory(self.inventory_path, self.layout)
        parsed, assigned = dtb.load_config(self.config_path, self.layout, inventory)
        return inventory, parsed, assigned


class AuthorityTest(ConfigCase):
    """Cross-VM authority: declared once per guest, emitted only for EL2, refused when malformed."""

    def test_grants_reach_the_policy_and_no_guest_dtb(self):
        inventory, guests, assigned = self.load(
            "  - {name: vm0, memory_size: 0x00100000, vcpus: 1, manages: [1], ivc_peers: [1]}\n"
            "  - {name: vm1, memory_size: 0x00100000, vcpus: 1, ivc_peers: [0]}\n",
            top="ivc_page: [0, 1]\n",
        )
        policy = tables(guests, assigned, self.layout)
        self.assertIn(".authority = {.manages = 0x2U, .ivc_peers = 0x2U, .ivc_page = true}", policy)
        self.assertIn(".authority = {.manages = 0x0U, .ivc_peers = 0x1U, .ivc_page = true}", policy)
        for guest in guests:
            blob = dtb.build_guest_dtb(guest, self.layout, "arm,cortex-a57")
            self.assertNotIn(b"manages", blob)
            self.assertNotIn(b"ivc", blob)

    def test_omitted_keys_grant_nothing(self):
        inventory, guests, assigned = self.load("  - {name: vm0, memory_size: 0x00100000, vcpus: 1}\n")
        self.assertIn(
            ".authority = {.manages = 0x0U, .ivc_peers = 0x0U, .ivc_page = false}",
            tables(guests, assigned, self.layout),
        )

    def test_a_guest_may_hold_the_page_without_a_peer(self):
        inventory, guests, assigned = self.load(
            "  - {name: vm0, memory_size: 0x00100000, vcpus: 1}\n"
            "  - {name: vm1, memory_size: 0x00100000, vcpus: 1}\n",
            top="ivc_page: [0]\n",
        )
        policy = tables(guests, assigned, self.layout)
        self.assertIn(".authority = {.manages = 0x0U, .ivc_peers = 0x0U, .ivc_page = true}", policy)
        self.assertIn(".authority = {.manages = 0x0U, .ivc_peers = 0x0U, .ivc_page = false}", policy)

    def test_a_peer_must_be_on_the_page(self):
        with self.assertRaisesRegex(SystemExit, "needs the guest on ivc_page"):
            self.load(
                "  - {name: vm0, memory_size: 0x00100000, vcpus: 1, ivc_peers: [1]}\n"
                "  - {name: vm1, memory_size: 0x00100000, vcpus: 1, ivc_peers: [0]}\n",
                top="ivc_page: [0]\n",
            )

    def test_malformed_sets_are_refused(self):
        two = "  - {{name: vm0, memory_size: 0x00100000, vcpus: 1, {key}}}\n" \
              "  - {{name: vm1, memory_size: 0x00100000, vcpus: 1}}\n"
        for key in ("manages: [2]", "manages: [0]", "manages: [1, 1]", "ivc_peers: [5]", "manages: 1",
                    "manages: [{}]", "manages: [true]", "ivc_peers: [-1]", "ivc_peers: [0]"):
            with self.subTest(key=key), self.assertRaisesRegex(SystemExit, "must list distinct indices"):
                self.load(two.format(key=key))
        one = "  - {name: vm0, memory_size: 0x00100000, vcpus: 1}\n  - {name: vm1, memory_size: 0x00100000, vcpus: 1}\n"
        for top in ("ivc_page: [2]\n", "ivc_page: [0, 0]\n", "ivc_page: 0\n", "ivc_page: [true]\n"):
            with self.subTest(top=top), self.assertRaisesRegex(SystemExit, "ivc_page must list distinct indices of guests"):
                self.load(one, top=top)

    def test_a_peer_that_does_not_list_it_back_is_refused(self):
        with self.assertRaisesRegex(SystemExit, "does not list it back"):
            self.load(
                "  - {name: vm0, memory_size: 0x00100000, vcpus: 1, ivc_peers: [1]}\n"
                "  - {name: vm1, memory_size: 0x00100000, vcpus: 1}\n",
                top="ivc_page: [0, 1]\n",
            )


class PlacementTest(ConfigCase):
    """Where each guest lands, and which cores run it."""

    GUEST = "  - {{name: vm{i}, memory_size: {size:#x}, vcpus: {vcpus}}}\n"

    def guests(self, *sizes_mib: int, vcpus: int = 1) -> str:
        return "".join(self.GUEST.format(i=i, size=mib << 20, vcpus=vcpus) for i, mib in enumerate(sizes_mib))

    def test_windows_pack_upward_from_aligned_starts(self):
        _, guests, _ = self.load(self.guests(1, 3, 1))
        window = self.layout["NOVA_BOARD_GUEST_PA_BASE"]
        self.assertEqual([guest["load_pa"] - window for guest in guests], [0, 0x20_0000, 0x60_0000])

    def test_two_guests_may_not_share_a_name(self):
        with self.assertRaisesRegex(SystemExit, "two guests are named vm1"):
            self.load("  - {name: vm1, vcpus: 1}\n  - {vcpus: 1}\n")

    def test_cores_default_by_guest_and_are_checked_either_way(self):
        _, guests, _ = self.load(self.guests(1, 1, 1, 1, vcpus=2))
        self.assertEqual([guest["cores"] for guest in guests], [[0, 1], [0, 0], [1, 0], [1, 1]])
        with self.assertRaisesRegex(SystemExit, "cores must list one core index"):
            self.load("  - {name: vm0, memory_size: 0x00100000, vcpus: 1, cores: [2]}\n")


class PayloadBundleTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.inventory_path = self.root / "inventory.yml"
        self.config_path = self.root / "config.yml"
        self.binary_path = self.root / "guest.bin"
        self.payload_path = self.root / "payloads.yml"
        self.inventory_path.write_text(INVENTORY)
        self.config_path.write_text(TWO_GUESTS)
        self.binary_path.write_bytes(b"embedded guest image")
        self.layout = dtb.read_layout(dtb.DEFAULT_LAYOUT, BOARD_LAYOUT)
        inventory = dtb.load_inventory(self.inventory_path, self.layout)
        self.guests, _ = dtb.load_config(
            self.config_path, self.layout, inventory
        )

    def tearDown(self):
        self.temp.cleanup()

    def load_payloads(self, binaries: dict) -> list[dict | None]:
        self.payload_path.write_text(json.dumps({"payloads": binaries}))
        return dtb.load_payloads(self.payload_path, self.guests, self.layout)

    def test_embeds_the_binary_and_describes_it(self):
        payloads = self.load_payloads({"vm0": str(self.binary_path), "vm1": str(self.binary_path)})

        self.assertEqual(payloads[0]["size"], len(self.binary_path.read_bytes()))
        self.assertEqual(
            payloads[0]["checksum"],
            zlib.crc32(self.binary_path.read_bytes()) & 0xFFFFFFFF,
        )
        assembly = dtb.emit_asm(self.root, payloads, "test-digest")
        self.assertIn(f'.incbin "{self.binary_path}"', assembly)
        self.assertIn(".global guest_image_1", assembly)
        table = tables(self.guests, [], self.layout, payloads)
        self.assertIn(".load_pa = 0x50200000ULL", table)
        self.assertIn(f".payload_checksum = 0x{payloads[0]['checksum']:08X}U", table)

    def test_a_guest_without_a_binary_has_no_image(self):
        payloads = self.load_payloads({"vm1": str(self.binary_path)})
        self.assertIsNone(payloads[0])
        assembly = dtb.emit_asm(self.root, payloads, "test-digest")
        self.assertNotIn("guest_image_0", assembly)
        self.assertIn(".global guest_image_1", assembly)

    def test_rejects_a_name_no_guest_has(self):
        with self.assertRaisesRegex(SystemExit, "no configured guest: vm7"):
            self.load_payloads({"vm7": str(self.binary_path)})

    def test_rejects_a_named_guest_without_a_path(self):
        for value in (None, 5, "relative.bin"):
            with self.subTest(value=value), self.assertRaisesRegex(SystemExit, "vm0 must be an absolute"):
                self.load_payloads({"vm0": value})

    def test_rejects_binary_overlapping_dtb_reservation(self):
        self.binary_path.write_bytes(
            b"x" * (self.guests[0]["memory_size"] - self.layout["NOVA_GUEST_DTB_SIZE"] + 1)
        )
        with self.assertRaisesRegex(SystemExit, "overlaps the guest DTB"):
            self.load_payloads({"vm0": str(self.binary_path)})
