"""The N1SDP board header against the device tree the pinned TF-A builds for the board.

No public model runs N1SDP, so the vendor's own tree is the one witness of its memory map that the
build can reach. The firmware step runs this with the TF-A checkout in place; without one it skips.
"""

from __future__ import annotations

import re
import unittest

from novakit.core import board, proc
from novakit.image import abi
from novakit.services import tfa

LAYOUT = board.layout_header("n1sdp")
DTS = tfa.source_dir() / "fdts" / "n1sdp-single-chip.dts"
GIC_SPI = 0  # the first cell of a GIC interrupt specifier: 0 is an SPI


def _expand() -> str:
    """The tree as dtc normalizes it, after the C preprocessor resolves its includes and macros."""
    flat = proc.run(
        ["aarch64-none-elf-gcc", "-E", "-nostdinc", "-undef", "-P", "-x", "assembler-with-cpp",
         "-I", str(tfa.source_dir() / "include"), "-I", str(DTS.parent), str(DTS)],
        capture=True,
    ).stdout
    return proc.run(["dtc", "-q", "-I", "dts", "-O", "dts", "-"], capture=True, stdin=flat).stdout


def _nodes(text: str) -> dict[str, dict[str, str]]:
    """Each node's own properties, by label when it has one and by path otherwise."""
    nodes: dict[str, dict[str, str]] = {}
    path: list[str] = []
    stack: list[dict[str, str]] = []
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.endswith("{"):
            label, _, name = stripped[:-1].strip().rpartition(": ")
            path.append("" if name == "/" else name)
            stack.append({})
            nodes[label or "/".join(path)] = stack[-1]
        elif stripped == "};":
            path.pop()
            stack.pop()
        elif " = " in stripped and stack:
            key, _, value = stripped.rstrip(";").partition(" = ")
            stack[-1][key] = value
    return nodes


def _cells(value: str) -> list[int]:
    return [int(cell, 0) for cell in re.findall(r"0x[0-9a-fA-F]+|\b\d+\b", value)]


def _wide(value: str) -> list[int]:
    """Two-cell values, as the tree's #address-cells and #size-cells of 2 lay them out."""
    cells = _cells(value)
    return [(high << 32) | low for high, low in zip(cells[0::2], cells[1::2], strict=True)]


def _spis(value: str) -> list[int]:
    """The INTIDs of SPI specifiers; anything but an SPI is refused."""
    cells = _cells(value)
    assert cells[0::3] == [GIC_SPI] * (len(cells) // 3), f"not all SPIs: {value}"
    return [abi.SPI_INTID_BASE + number for number in cells[1::3]]


@unittest.skipUnless(tfa.source_dir().is_dir(), "needs the pinned TF-A checkout")
class N1sdpVendorTreeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tree = _nodes(_expand())
        cls.board = abi.read_define_family(LAYOUT, "NOVA_BOARD_")

    def test_the_cpus_are_the_affinities_the_header_lists(self):
        listed = re.search(r"#define NOVA_BOARD_CPU_AFFINITY\s+([^/\n]+)", LAYOUT.read_text())
        self.assertIsNotNone(listed)
        header = [int(value, 0) for value in listed.group(1).split(",")]
        tree = [_wide(node["reg"])[0] for node in self.tree.values() if node.get("device_type") == '"cpu"']
        self.assertEqual(tree, header)
        self.assertEqual(len(tree), self.board["NOVA_BOARD_SMP_CPUS"])

    def test_the_gic_frames_sit_where_the_header_puts_them(self):
        gicd, _, gicr, _ = _wide(self.tree["gic"]["reg"])
        self.assertEqual((gicd, gicr), (self.board["NOVA_BOARD_GICD_BASE"], self.board["NOVA_BOARD_GICR_BASE"]))

    def test_the_pcie_smmu_and_its_interrupts_match(self):
        smmu = self.tree["smmu_pcie"]
        self.assertEqual(
            _wide(smmu["reg"]), [self.board["NOVA_BOARD_SMMU_BASE"], self.board["NOVA_BOARD_SMMU_SIZE"]]
        )
        names = re.findall(r'"([^"]+)"', smmu["interrupt-names"])
        intids = dict(zip(names, _spis(smmu["interrupts"]), strict=True))
        self.assertEqual(
            (intids["eventq"], intids["cmdq-sync"], intids["gerror"]),
            (
                self.board["NOVA_BOARD_SMMU_EVENT_INTID"],
                self.board["NOVA_BOARD_SMMU_CMD_INTID"],
                self.board["NOVA_BOARD_SMMU_ERROR_INTID"],
            ),
        )

    def test_the_console_uart_matches(self):
        uart = self.tree["soc_uart0"]
        self.assertEqual(_wide(uart["reg"])[0], self.board["NOVA_BOARD_UART0_BASE"])
        self.assertEqual(_spis(uart["interrupts"]), [self.board["NOVA_BOARD_UART0_INTID"]])

    def test_the_first_dram_bank_is_the_physical_ram(self):
        base, size = _wide(self.tree["/memory@80000000"]["reg"])[:2]
        self.assertEqual(
            (base, size), (self.board["NOVA_BOARD_PHYS_RAM_BASE"], self.board["NOVA_BOARD_PHYS_RAM_SIZE"])
        )


if __name__ == "__main__":
    unittest.main()
