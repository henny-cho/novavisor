#!/usr/bin/env python3
"""YAML guest/device config -> payload bundle, runtime policy, and assembly.

Reads a guest configuration YAML (configs/*.yml), validates it against
the platform layout and selected board inventory, and emits:

  <outdir>/guest<N>.dtb   one FDT (v17) per guest, the blob the guest
                          receives in x0 and the hypervisor parses to
                          build its runtime guest table
  <outdir>/guest_dtbs.S   .incbin wrapper exposing guest binary, DTB,
                          placement, size, and checksum metadata
  <outdir>/device_policy.hpp
                          static DMA ownership, device tables and per-guest
                          cross-VM authority

Pure stdlib + PyYAML to write the blobs; dtc reads each one back before
it is kept, so a structural mistake the writer cannot see itself fails
the build. Inspect a blob the same way: dtc -I dtb -O dts guest0.dtb
"""

import argparse  # noqa: TID251 — the build graph runs this as a program
import hashlib
import re
import shutil
import struct
import subprocess  # noqa: TID251 — the build graph runs this as a program
import sys
import zlib
from collections.abc import Mapping
from pathlib import Path

import yaml

from . import abi, inputs

REPO = abi.REPO
DEFAULT_LAYOUT = abi.GUEST_LAYOUT
GIC_REGS = REPO / "src" / "nova" / "arch" / "gicv3" / "regs.h"

MIB = 0x10_0000
# The registry capacity and stream-table width are the runtime's, not this generator's: an inventory it
# accepts must be one EL2 can hold.
_DMA_LIMITS = abi.read_constexprs(abi.DMA, wanted={"kMaxDevices", "kStreamIdBits"})
MAX_DEVICES = _DMA_LIMITS["kMaxDevices"]
STREAM_ID_BITS = _DMA_LIMITS["kStreamIdBits"]
# How many slots and functions a requester ID's fields hold, from the header EL2 builds the same IDs from.
_RID = abi.read_defines(abi.PCI_REGS, ["NOVA_PCI_RID_BUS_SHIFT", "NOVA_PCI_RID_DEVICE_SHIFT"])
_PCI_FIELDS = {
    "slot": 1 << (_RID["NOVA_PCI_RID_BUS_SHIFT"] - _RID["NOVA_PCI_RID_DEVICE_SHIFT"]),
    "function": 1 << _RID["NOVA_PCI_RID_DEVICE_SHIFT"],
}

# ---------------------------------------------------------------------------
# Layout header
# ---------------------------------------------------------------------------

def read_layout(path: Path, board_layout: Path) -> dict[str, int | str]:
    try:
        values = abi.read_defines(path, [
            "NOVA_GUEST_IPA_BASE", "NOVA_GUEST_IPA_SIZE", "NOVA_GUEST_PA_ALIGN",
            "NOVA_IVC_SHM_IPA", "NOVA_IVC_SHM_SIZE", "NOVA_GUEST_DTB_SIZE",
            "NOVA_VUART_IPA_BASE", "NOVA_VUART_IPA_SIZE", "NOVA_VUART_SPI",
            "NOVA_GICD_IPA_BASE", "NOVA_GICR_IPA_BASE",
        ])
        values |= abi.read_defines(GIC_REGS, ["NOVA_GICD_FRAME_SIZE", "NOVA_GICR_FRAME_SIZE"])
        values |= abi.read_defines(board_layout, [
            "NOVA_BOARD_SMP_CPUS", "NOVA_BOARD_RAM_BASE", "NOVA_BOARD_RAM_SIZE",
            "NOVA_BOARD_PHYS_RAM_BASE", "NOVA_BOARD_PHYS_RAM_SIZE",
            "NOVA_BOARD_GUEST_PA_BASE", "NOVA_BOARD_GUEST_PA_SIZE",
            "NOVA_BOARD_IVC_SHM_PA",
            "NOVA_BOARD_TRACE_PA",
            "NOVA_BOARD_TRACE_SIZE",
            "NOVA_BOARD_PRISTINE_PA",
            "NOVA_BOARD_UART0_BASE", "NOVA_BOARD_UART0_INTID",
            "NOVA_BOARD_GICD_BASE", "NOVA_BOARD_GICR_BASE",
            "NOVA_BOARD_SMMU_BASE", "NOVA_BOARD_SMMU_SIZE",
            "NOVA_BOARD_SMMU_EVENT_INTID", "NOVA_BOARD_SMMU_CMD_INTID",
            "NOVA_BOARD_SMMU_ERROR_INTID",
        ])
        # Every integer constant either header defines, for the YAML that names one instead of restating it.
        values |= abi.read_define_family(path, "NOVA_") | abi.read_define_family(board_layout, "NOVA_BOARD_")
    except ValueError as error:
        sys.exit(f"nova dtb: {error}")
    return values


# ---------------------------------------------------------------------------
# FDT (v17) writer
# ---------------------------------------------------------------------------

FDT_MAGIC      = 0xD00D_FEED
FDT_BEGIN_NODE = 0x1
FDT_END_NODE   = 0x2
FDT_PROP       = 0x3
FDT_END        = 0x9


class FdtWriter:
    """Minimal flattened-device-tree serializer (spec v0.4, dt version 17)."""

    def __init__(self) -> None:
        self.struct = bytearray()
        self.strings = bytearray()
        self.str_off: dict[str, int] = {}
        self.depth = 0

    def _pad4(self) -> None:
        while len(self.struct) % 4:
            self.struct.append(0)

    def _string_offset(self, name: str) -> int:
        if name not in self.str_off:
            self.str_off[name] = len(self.strings)
            self.strings += name.encode() + b"\0"
        return self.str_off[name]

    def begin_node(self, name: str) -> None:
        self.struct += struct.pack(">I", FDT_BEGIN_NODE)
        self.struct += name.encode() + b"\0"
        self._pad4()
        self.depth += 1

    def end_node(self) -> None:
        self.struct += struct.pack(">I", FDT_END_NODE)
        self.depth -= 1

    def prop(self, name: str, data: bytes = b"") -> None:
        self.struct += struct.pack(">III", FDT_PROP, len(data), self._string_offset(name))
        self.struct += data
        self._pad4()

    def prop_u32(self, name: str, *values: int) -> None:
        self.prop(name, b"".join(struct.pack(">I", v) for v in values))

    def prop_u64(self, name: str, *values: int) -> None:
        self.prop(name, b"".join(struct.pack(">Q", v) for v in values))

    def prop_str(self, name: str, *values: str) -> None:
        self.prop(name, b"".join(v.encode() + b"\0" for v in values))

    def finish(self) -> bytes:
        assert self.depth == 0, "unbalanced begin/end_node"
        self.struct += struct.pack(">I", FDT_END)
        header_size = 40
        rsvmap = struct.pack(">QQ", 0, 0)  # single terminating entry
        off_rsvmap = header_size
        off_struct = off_rsvmap + len(rsvmap)
        off_strings = off_struct + len(self.struct)
        total = off_strings + len(self.strings)
        header = struct.pack(
            ">10I", FDT_MAGIC, total, off_struct, off_strings, off_rsvmap,
            17, 16, 0, len(self.strings), len(self.struct))
        return header + rsvmap + bytes(self.struct) + bytes(self.strings)


# Fixed phandles for the two referenced nodes (a full allocator is
# overkill for a tree this small).
PHANDLE_GIC = 1
PHANDLE_CLK = 2

# GIC interrupt specifier: <type intid-offset flags>.
GIC_SPI, GIC_PPI, EDGE_RISING, LEVEL_HIGH = 0, 1, 1, 4


def build_guest_dtb(
    guest: dict,
    layout: dict[str, int],
    cpu_compatible: str,
    serves_psci: bool = True,
) -> bytes:
    ipa_base = layout["NOVA_GUEST_IPA_BASE"]
    w = FdtWriter()
    w.begin_node("")
    w.prop_str("compatible", "novavisor,guest")
    w.prop_str("model", guest["name"])
    w.prop_u32("#address-cells", 2)
    w.prop_u32("#size-cells", 2)
    w.prop_u32("interrupt-parent", PHANDLE_GIC)
    # Hypervisor-only placement hints (vendor-prefixed; guests ignore
    # them): boot without a guest-issued VM_START, per-vCPU core pin.
    if guest["autostart"]:
        w.prop("nova,autostart")
    if guest["cores"] is not None:
        w.prop_u32("nova,affinity", *guest["cores"])

    w.begin_node(f"memory@{ipa_base:x}")
    w.prop_str("device_type", "memory")
    w.prop_u64("reg", ipa_base, guest["memory_size"])
    w.end_node()

    w.begin_node("cpus")
    w.prop_u32("#address-cells", 1)
    w.prop_u32("#size-cells", 0)
    for n in range(guest["vcpus"]):
        w.begin_node(f"cpu@{n}")
        w.prop_str("device_type", "cpu")
        w.prop_str("compatible", cpu_compatible)
        w.prop_u32("reg", n)
        if serves_psci:
            w.prop_str("enable-method", "psci")
        w.end_node()
    w.end_node()

    # Only advertise PSCI when the active composition serves it: a node
    # here is a promise, and a guest that finds one probes it before
    # anything else (Linux prints a garbage version and then fails every
    # CPU_ON, reboot and poweroff if nobody answers).
    if serves_psci:
        w.begin_node("psci")
        w.prop_str("compatible", "arm,psci-1.0", "arm,psci-0.2")
        w.prop_str("method", "hvc")
        w.end_node()

    # The emulated GICv3: one distributor frame plus one redistributor
    # frame per vCPU (sizes single-sourced from gicv3/regs.h).
    gicd = layout["NOVA_GICD_IPA_BASE"]
    w.begin_node(f"intc@{gicd:x}")
    w.prop_str("compatible", "arm,gic-v3")
    w.prop("interrupt-controller")
    w.prop_u32("#interrupt-cells", 3)
    w.prop_u64("reg", gicd, layout["NOVA_GICD_FRAME_SIZE"],
               layout["NOVA_GICR_IPA_BASE"],
               layout["NOVA_GICR_FRAME_SIZE"] * guest["vcpus"])
    w.prop_u32("phandle", PHANDLE_GIC)
    w.end_node()

    # Architected timer PPIs: sec-phys 13, phys 14, virt 11, hyp 10.
    # Guests use the virtual timer; the others trap (CNTP is RAZ/WI).
    w.begin_node("timer")
    w.prop_str("compatible", "arm,armv8-timer")
    w.prop_u32("interrupts",
               GIC_PPI, 13, LEVEL_HIGH, GIC_PPI, 14, LEVEL_HIGH,
               GIC_PPI, 11, LEVEL_HIGH, GIC_PPI, 10, LEVEL_HIGH)
    w.end_node()

    if guest["uart"] == "vuart":
        # PL011 drivers (Linux amba-pl011) require a baud clock; the
        # vuart ignores baud programming, so any fixed rate works.
        w.begin_node("apb-pclk")
        w.prop_str("compatible", "fixed-clock")
        w.prop_u32("#clock-cells", 0)
        w.prop_u32("clock-frequency", 24_000_000)
        w.prop_str("clock-output-names", "clk24mhz")
        w.prop_u32("phandle", PHANDLE_CLK)
        w.end_node()

        uart_base = layout["NOVA_VUART_IPA_BASE"]
        w.begin_node(f"uart@{uart_base:x}")
        w.prop_str("compatible", "arm,pl011", "arm,primecell")
        w.prop_u64("reg", uart_base, layout["NOVA_VUART_IPA_SIZE"])
        w.prop_u32("interrupts", GIC_SPI, layout["NOVA_VUART_SPI"] - abi.SPI_INTID_BASE, LEVEL_HIGH)
        w.prop_u32("clocks", PHANDLE_CLK, PHANDLE_CLK)
        w.prop_str("clock-names", "uartclk", "apb_pclk")
        w.end_node()

    for device in guest["devices"]:
        guest_ipa = device["guest_ipa"]
        w.begin_node(f"{device['id']}@{guest_ipa:x}")
        w.prop_str("compatible", device["compatible"])
        w.prop_u64("reg", guest_ipa, device["mmio_size"])
        irq_flags = LEVEL_HIGH if device["trigger"] == "level" else EDGE_RISING
        w.prop_u32("interrupts", GIC_SPI, device["virtual_intid"] - abi.SPI_INTID_BASE, irq_flags)
        w.prop_u64("nova,dma-window", ipa_base, guest["memory_size"])
        if device["coherent"]:
            w.prop("dma-coherent")
        w.end_node()

    w.begin_node("chosen")
    if guest["uart"] == "vuart":
        w.prop_str("stdout-path", f"/uart@{layout['NOVA_VUART_IPA_BASE']:x}")
    if guest["bootargs"]:
        w.prop_str("bootargs", guest["bootargs"])
    w.end_node()

    w.end_node()
    return w.finish()


# ---------------------------------------------------------------------------
# Config validation
# ---------------------------------------------------------------------------


def config_error(path: Path, message: str) -> None:
    sys.exit(f"nova dtb: {path}: {message}")


def integer(value: object, path: Path, field: str, symbols: Mapping[str, int] | None = None) -> int:
    """A literal, or the name of the header constant that defines it."""
    if isinstance(value, str) and symbols is not None and value in symbols:
        return symbols[value]
    if isinstance(value, bool) or not isinstance(value, int):
        config_error(path, f"{field} must be an integer or a header constant name")
    return value


def range_valid(base: int, size: int) -> bool:
    return base >= 0 and size > 0 and base <= (1 << 64) - size


def ranges_overlap(lhs_base: int, lhs_size: int, rhs_base: int, rhs_size: int) -> bool:
    return lhs_base < rhs_base + rhs_size and rhs_base < lhs_base + lhs_size


def _yaml(path: Path):
    """Load a document, and remember that it was read.

    The build reruns this generator when one of these moves, and this
    program is the one that opens them.
    """
    inputs.record(path)
    return yaml.safe_load(path.read_text())


def load_inventory(path: Path, layout: dict[str, int]) -> dict:
    doc = _yaml(path)
    if not isinstance(doc, dict):
        config_error(path, "inventory must be a mapping")
    records = doc.get("devices")
    if not isinstance(records, list):
        config_error(path, "'devices' must be a list")
    if len(records) > MAX_DEVICES:
        config_error(path, f"device count exceeds registry capacity {MAX_DEVICES}")

    protected = [
        ("EL2 RAM", layout["NOVA_BOARD_RAM_BASE"], layout["NOVA_BOARD_RAM_SIZE"]),
        ("UART", layout["NOVA_BOARD_UART0_BASE"], abi.PAGE_SIZE),
        ("GICD", layout["NOVA_BOARD_GICD_BASE"], layout["NOVA_GICD_FRAME_SIZE"]),
        ("GICR", layout["NOVA_BOARD_GICR_BASE"],
         layout["NOVA_GICR_FRAME_SIZE"] * layout["NOVA_BOARD_SMP_CPUS"]),
        ("SMMU", layout["NOVA_BOARD_SMMU_BASE"], layout["NOVA_BOARD_SMMU_SIZE"]),
    ]
    parsed: list[dict] = []
    names: set[str] = set()
    numeric_ids: set[int] = set()
    streams: set[int] = set()
    interrupts: set[int] = {
        layout["NOVA_BOARD_UART0_INTID"],
        layout["NOVA_BOARD_SMMU_EVENT_INTID"],
        layout["NOVA_BOARD_SMMU_CMD_INTID"],
        layout["NOVA_BOARD_SMMU_ERROR_INTID"],
    }
    for index, record in enumerate(records):
        if not isinstance(record, dict):
            config_error(path, f"devices[{index}] must be a mapping")
        name = record.get("id")
        if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_-]*", name):
            config_error(path, f"devices[{index}].id must be a logical identifier")
        if name in names:
            config_error(path, f"duplicate device id '{name}'")
        names.add(name)

        device_id = integer(record.get("device_id"), path, f"{name}.device_id", layout)
        if not 0 <= device_id < 0xFFFF or device_id in numeric_ids:
            config_error(path, f"{name}.device_id is invalid or duplicated")
        numeric_ids.add(device_id)
        compatible = record.get("compatible")
        if not isinstance(compatible, str) or not compatible:
            config_error(path, f"{name}.compatible must be a non-empty string")

        device_streams = record.get("streams")
        if not isinstance(device_streams, list) or not device_streams:
            config_error(path, f"{name}.streams must contain at least one SID")
        parsed_streams = []
        for stream in device_streams:
            sid = integer(stream, path, f"{name}.streams", layout)
            if not 0 <= sid < (1 << STREAM_ID_BITS) or sid in streams:
                config_error(
                    path, f"{name} has a SID {sid} outside the {STREAM_ID_BITS}-bit stream table or a duplicate"
                )
            streams.add(sid)
            parsed_streams.append(sid)

        mmio = record.get("mmio")
        if not isinstance(mmio, dict):
            config_error(path, f"{name}.mmio must be a mapping")
        mmio_base = integer(mmio.get("base"), path, f"{name}.mmio.base", layout)
        mmio_size = integer(mmio.get("size"), path, f"{name}.mmio.size", layout)
        if not range_valid(mmio_base, mmio_size) or mmio_base % abi.PAGE_SIZE or mmio_size % abi.PAGE_SIZE:
            config_error(path, f"{name}.mmio must be a page-aligned non-empty range")
        for protected_name, base, size in protected:
            if ranges_overlap(mmio_base, mmio_size, base, size):
                config_error(path, f"{name}.mmio overlaps protected {protected_name}")
        for device in parsed:
            if ranges_overlap(mmio_base, mmio_size, device["mmio_base"], device["mmio_size"]):
                config_error(path, f"{name}.mmio overlaps {device['id']}.mmio")

        irq = record.get("interrupt")
        if not isinstance(irq, dict):
            config_error(path, f"{name}.interrupt must be a mapping")
        intid = integer(irq.get("intid"), path, f"{name}.interrupt.intid", layout)
        trigger = irq.get("trigger")
        if not abi.SPI_INTID_BASE <= intid < abi.SPECIAL_INTID_BASE or intid in interrupts:
            config_error(path, f"{name}.interrupt.intid is invalid or duplicated")
        if trigger not in ("level", "edge"):
            config_error(path, f"{name}.interrupt.trigger must be level or edge")
        interrupts.add(intid)

        coherent = record.get("coherent", False)
        if not isinstance(coherent, bool):
            config_error(path, f"{name}.coherent must be boolean")
        entry = {
            "id": name, "device_id": device_id, "compatible": compatible,
            "streams": parsed_streams, "mmio_base": mmio_base,
            "mmio_size": mmio_size, "physical_intid": intid,
            "trigger": trigger, "coherent": coherent,
        }
        # Where a PCI device sits, for the run that attaches it; the image takes only its streams.
        pci = record.get("pci")
        if pci is not None:
            if not isinstance(pci, dict):
                config_error(path, f"{name}.pci must be a mapping")
            entry["pci"] = {}
            for field, count in _PCI_FIELDS.items():
                value = integer(pci.get(field), path, f"{name}.pci.{field}", layout)
                if not 0 <= value < count:
                    config_error(path, f"{name}.pci.{field} {value} is outside its {count} requester-ID values")
                entry["pci"][field] = value
        parsed.append(entry)

    return {"devices": parsed,
            "by_id": {device["id"]: device for device in parsed}}


def _vm_set(name: str, key: str, value: object, index: int, count: int, *, itself: bool) -> list[int]:
    """The guests one guest holds authority over, by guest_table index; omitted grants none."""
    if value is None:
        return []
    if (not isinstance(value, list) or
            not all(type(vm) is int and 0 <= vm < count and (itself or vm != index) for vm in value) or
            len(set(value)) != len(value)):
        whom = "guests" if itself else "other guests"
        sys.exit(f"nova dtb: {name}: {key} must list distinct indices of {whom} in [0, {count})")
    return sorted(value)


def _mask(vms: list[int]) -> str:
    return f"0x{sum(1 << vm for vm in vms):X}U"


def load_config(path: Path, layout: dict[str, int], inventory: dict) -> tuple[list[dict], list[dict]]:
    doc = _yaml(path)
    guests = doc.get("guests") if isinstance(doc, dict) else None
    if not isinstance(guests, list) or not 1 <= len(guests) <= abi.MAX_GUESTS:
        sys.exit(f"nova dtb: {path}: 'guests' must list 1..{abi.MAX_GUESTS} entries")

    # PA windows pack from the IPA base with Block-aligned starts —
    # the same cursor rule guest_config.cpp applies at boot. The whole
    # packed region must stay inside the board's guest PA region; where
    # that region sits relative to the IVC page is a per-board choice,
    # and collisions are caught by the physical-range check below.
    align = layout["NOVA_GUEST_PA_ALIGN"]
    load_pa = layout["NOVA_BOARD_GUEST_PA_BASE"]
    parsed = []
    for i, g in enumerate(guests):
        name = g.get("name", f"vm{i}")
        size = int(g.get("memory_size", layout["NOVA_GUEST_IPA_SIZE"]))
        vcpus = abi.validate_guest(f"nova dtb: {name}", g)
        uart = g.get("uart", "none")
        bootargs = g.get("bootargs", "")
        cores = g.get("cores")
        autostart = bool(g.get("autostart", False))
        manages = _vm_set(name, "manages", g.get("manages"), i, len(guests), itself=False)
        ivc_peers = _vm_set(name, "ivc_peers", g.get("ivc_peers"), i, len(guests), itself=True)
        if not isinstance(bootargs, str):
            sys.exit(f"nova dtb: {name}: bootargs must be a string")
        if cores is not None:
            smp = layout["NOVA_BOARD_SMP_CPUS"]
            if (not isinstance(cores, list) or len(cores) != vcpus or
                    not all(isinstance(c, int) and 0 <= c < smp for c in cores)):
                sys.exit(f"nova dtb: {name}: cores must list one core index "
                         f"in [0, {smp}) per vcpu ({vcpus})")
        if size < layout["NOVA_GUEST_IPA_SIZE"] or size % MIB:
            sys.exit(f"nova dtb: {name}: memory_size {size:#x} must be a MiB "
                     f"multiple >= {layout['NOVA_GUEST_IPA_SIZE']:#x} (linker window)")
        window_end = (layout["NOVA_BOARD_GUEST_PA_BASE"] +
                      layout["NOVA_BOARD_GUEST_PA_SIZE"])
        if load_pa + size > window_end:
            sys.exit(f"nova dtb: {name}: window {load_pa:#x}+{size:#x} exceeds "
                     f"the guest PA region ending at {window_end:#x}")
        parsed.append({"name": name, "memory_size": size, "vcpus": vcpus,
                       "uart": uart, "bootargs": bootargs, "cores": cores,
                       "autostart": autostart, "load_pa": load_pa,
                       "entry": layout["NOVA_GUEST_IPA_BASE"], "devices": [],
                       "manages": manages, "ivc_peers": ivc_peers})
        load_pa = (load_pa + size + align - 1) & ~(align - 1)

    # One shared page, so a peer relation holds both ways. A guest may list only itself to keep the page
    # alone, which holds only while no other guest maps it.
    for i, guest in enumerate(parsed):
        for peer in guest["ivc_peers"]:
            if i not in parsed[peer]["ivc_peers"]:
                sys.exit(f"nova dtb: {guest['name']}: ivc peer {peer} does not list it back")
        alone = i in guest["ivc_peers"]
        if alone and (guest["ivc_peers"] != [i] or any(other["ivc_peers"] for other in parsed if other is not guest)):
            sys.exit(f"nova dtb: {guest['name']}: ivc_peers may name itself only as its sole peer on a page "
                     "no other guest maps")

    pristine_size = sum(guest["memory_size"] for guest in parsed)
    physical_ranges = [
        ("EL2 RAM", layout["NOVA_BOARD_RAM_BASE"], layout["NOVA_BOARD_RAM_SIZE"]),
    ] + [
        (guest["name"], guest["load_pa"], guest["memory_size"]) for guest in parsed
    ] + [
        ("IVC", layout["NOVA_BOARD_IVC_SHM_PA"], layout["NOVA_IVC_SHM_SIZE"]),
        # Reserved, not merely unused: the overlap check below is what
        # keeps a future guest window or a resized IVC page off it.
        ("trace", layout["NOVA_BOARD_TRACE_PA"], layout["NOVA_BOARD_TRACE_SIZE"]),
        ("pristine", layout["NOVA_BOARD_PRISTINE_PA"], pristine_size),
    ]
    ram_base = layout["NOVA_BOARD_PHYS_RAM_BASE"]
    ram_end = ram_base + layout["NOVA_BOARD_PHYS_RAM_SIZE"]
    for name, base, size in physical_ranges:
        if not range_valid(base, size) or base < ram_base or base + size > ram_end:
            config_error(path, f"{name} physical range lies outside board RAM")
    for index, (name, base, size) in enumerate(physical_ranges):
        for other_name, other_base, other_size in physical_ranges[:index]:
            if ranges_overlap(base, size, other_base, other_size):
                config_error(path, f"{name} physical range overlaps {other_name}")
    for device in inventory["devices"]:
        for name, base, size in physical_ranges:
            if ranges_overlap(device["mmio_base"], device["mmio_size"], base, size):
                config_error(path, f"{device['id']}.mmio overlaps {name} physical memory")

    project_devices = doc.get("devices", [])
    if not isinstance(project_devices, list):
        config_error(path, "'devices' must be a list")
    assigned: list[dict] = []
    assigned_ids: set[str] = set()
    guest_regions: list[tuple[int, int, int, str]] = []
    guest_interrupts: set[tuple[int, int]] = set()
    for index, assignment in enumerate(project_devices):
        if not isinstance(assignment, dict):
            config_error(path, f"devices[{index}] must be a mapping")
        name = assignment.get("id")
        if not isinstance(name, str) or name not in inventory["by_id"]:
            config_error(path, f"devices[{index}].id is not in the board inventory")
        if name in assigned_ids:
            config_error(path, f"duplicate device assignment '{name}'")
        assigned_ids.add(name)
        owner = integer(assignment.get("owner"), path, f"{name}.owner")
        if not 0 <= owner < len(parsed):
            config_error(path, f"{name}.owner {owner} is outside the guest table")
        guest_ipa = integer(assignment.get("guest_ipa"), path, f"{name}.guest_ipa", layout)
        virtual_intid = integer(assignment.get("virtual_intid"), path, f"{name}.virtual_intid", layout)
        device = inventory["by_id"][name]
        if not range_valid(guest_ipa, device["mmio_size"]) or guest_ipa % abi.PAGE_SIZE:
            config_error(path, f"{name}.guest_ipa must be a page-aligned valid range")
        if not abi.SPI_INTID_BASE <= virtual_intid < abi.SPECIAL_INTID_BASE:
            config_error(path, f"{name}.virtual_intid must be an SPI")

        reserved_ipa = [
            ("guest RAM", layout["NOVA_GUEST_IPA_BASE"], parsed[owner]["memory_size"]),
            ("IVC", layout["NOVA_IVC_SHM_IPA"], layout["NOVA_IVC_SHM_SIZE"]),
            ("GICD", layout["NOVA_GICD_IPA_BASE"], layout["NOVA_GICD_FRAME_SIZE"]),
            ("GICR", layout["NOVA_GICR_IPA_BASE"],
             layout["NOVA_GICR_FRAME_SIZE"] * parsed[owner]["vcpus"]),
            ("vuart", layout["NOVA_VUART_IPA_BASE"], layout["NOVA_VUART_IPA_SIZE"]),
        ]
        for reserved_name, base, size in reserved_ipa:
            if ranges_overlap(guest_ipa, device["mmio_size"], base, size):
                config_error(path, f"{name}.guest_ipa overlaps {reserved_name}")
        for other_owner, base, size, other_name in guest_regions:
            if owner == other_owner and ranges_overlap(guest_ipa, device["mmio_size"], base, size):
                config_error(path, f"{name}.guest_ipa overlaps {other_name}.guest_ipa")
        if (owner, virtual_intid) in guest_interrupts:
            config_error(path, f"{name}.virtual_intid duplicates another owner IRQ")
        guest_regions.append((owner, guest_ipa, device["mmio_size"], name))
        guest_interrupts.add((owner, virtual_intid))

        merged = device | {
            "owner": owner, "guest_ipa": guest_ipa,
            "virtual_intid": virtual_intid,
        }
        assigned.append(merged)
        parsed[owner]["devices"].append(merged)
    return parsed, assigned


def load_payloads(path: Path, guests: list[dict], layout: dict[str, int]) -> list[dict | None]:
    doc = _yaml(path)
    records = doc.get("payloads") if isinstance(doc, dict) else None
    if not isinstance(records, list):
        config_error(path, "'payloads' must be a list")
    if not records:
        return [None] * len(guests)
    if len(records) > len(guests):
        config_error(path, "payload count exceeds the guest table")

    parsed: list[dict | None] = [None] * len(guests)
    for record_index, record in enumerate(records):
        if not isinstance(record, dict):
            config_error(path, f"payloads[{record_index}] must be a mapping")
        guest_index = integer(
            record.get("guest"), path, f"payloads[{record_index}].guest"
        )
        if not 0 <= guest_index < len(guests):
            config_error(path, f"payloads[{record_index}].guest is outside the guest table")
        if parsed[guest_index] is not None:
            config_error(path, f"duplicate payload for guest {guest_index}")
        guest = guests[guest_index]

        binary_value = record.get("binary")
        if not isinstance(binary_value, str) or not binary_value or '"' in binary_value or "\n" in binary_value:
            config_error(path, f"payloads[{record_index}].binary must be an assembly-safe path")
        binary = Path(binary_value)
        if not binary.is_absolute() or not binary.is_file():
            config_error(path, f"payloads[{record_index}].binary must be an existing absolute file")
        inputs.record(binary)
        data = binary.read_bytes()
        if not data:
            config_error(path, f"payloads[{record_index}].binary must not be empty")

        expected_sha256 = record.get("sha256")
        actual_sha256 = hashlib.sha256(data).hexdigest()
        if not isinstance(expected_sha256, str) or expected_sha256 != actual_sha256:
            config_error(path, f"payloads[{record_index}].sha256 does not match the binary")

        load_pa = integer(
            record.get("load_pa"), path, f"payloads[{record_index}].load_pa"
        )
        entry = integer(record.get("entry"), path, f"payloads[{record_index}].entry")
        memory_size = integer(
            record.get("memory_size"), path, f"payloads[{record_index}].memory_size"
        )
        if load_pa != guest["load_pa"] or memory_size != guest["memory_size"]:
            config_error(path, f"payloads[{record_index}] placement does not match guest config")
        ipa_base = layout["NOVA_GUEST_IPA_BASE"]
        if not ipa_base <= entry < ipa_base + memory_size:
            config_error(path, f"payloads[{record_index}].entry lies outside guest memory")
        usable_size = memory_size - layout["NOVA_GUEST_DTB_SIZE"]
        if len(data) > usable_size:
            config_error(path, f"payloads[{record_index}].binary overlaps the guest DTB reservation")

        parsed[guest_index] = {
            "binary": binary.resolve(),
            "size": len(data),
            "entry": entry,
            "checksum": zlib.crc32(data) & 0xFFFFFFFF,
            "sha256": actual_sha256,
        }
    return parsed


# ---------------------------------------------------------------------------
# Outputs
# ---------------------------------------------------------------------------

def emit_asm(outdir: Path, guests: list[dict], payloads: list[dict | None], digest: str) -> str:
    lines = [
        "// Generated by novakit.image.dtb — do not edit.",
        "// Embeds per-guest binaries, FDT blobs, and boot metadata.",
        # The digest makes this file's text change whenever any blob
        # changes, so ninja's restat never prunes the recompile that
        # re-reads the .incbin payloads.
        f"// blobs sha256: {digest}",
        "",
        '    .section .rodata.guest_payload, "a"',
    ]
    for i in range(len(guests)):
        lines += [
            "    .balign 8",
            f"guest_dtb_{i}_start:",
            f'    .incbin "{outdir}/guest{i}.dtb"',
            f"guest_dtb_{i}_end:",
        ]
    for i, payload in enumerate(payloads):
        if payload is not None:
            lines += [
                "    .balign 16",
                f"guest_image_{i}_start:",
                f'    .incbin "{payload["binary"]}"',
                f"guest_image_{i}_end:",
            ]
    lines += [
        "",
        "    .balign 8",
        "    .global g_guest_payloads",
        "g_guest_payloads:",
    ]
    for i, (guest, payload) in enumerate(zip(guests, payloads, strict=True)):
        image = f"guest_image_{i}_start" if payload is not None else "0"
        image_size = payload["size"] if payload is not None else 0
        entry = payload["entry"] if payload is not None else guest["entry"]
        checksum = payload["checksum"] if payload is not None else 0
        lines += [
            f"    .quad {image}",
            f"    .quad guest_dtb_{i}_start",
            f"    .quad guest_dtb_{i}_end",
            f"    .quad 0x{guest['load_pa']:X}",
            f"    .quad 0x{entry:X}",
            f"    .quad 0x{guest['memory_size']:X}",
            f"    .quad 0x{image_size:X}",
            f"    .word 0x{checksum:08X}",
            "    .word 0",
        ]
    lines += [
        "",
        "    .global g_guest_payload_count",
        "g_guest_payload_count:",
        f"    .word {len(guests)}",
        "",
    ]
    return "\n".join(lines)


def emit_array(type_name: str, name: str, values: list[str]) -> list[str]:
    if not values:
        return [f"inline constexpr std::array<{type_name}, 0> {name}{{}};", ""]
    return [
        f"inline constexpr std::array<{type_name}, {len(values)}> {name}{{{{",
        *(f"    {value}," for value in values),
        "}};",
        "",
    ]


def emit_device_policy(inventory: dict, assigned: list[dict], guests: list[dict]) -> str:
    assignments = [
        ("nova::dma::Assignment{.device_id = %d, .stream_id = 0x%XU, .vm = %d}"
         % (device["device_id"], stream, device["owner"]))
        for device in assigned for stream in device["streams"]
    ]
    streams = [
        ("nova::dma::DeviceStream{.device_id = %d, .stream_id = 0x%XU}"
         % (device["device_id"], stream))
        for device in inventory["devices"] for stream in device["streams"]
    ]
    regions = [
        ("nova::dma::DeviceRegion{.device_id = %d, .ipa_base = 0x%XULL, "
         ".pa_base = 0x%XULL, .size = 0x%XULL}"
         % (device["device_id"], device["guest_ipa"], device["mmio_base"],
            device["mmio_size"]))
        for device in assigned
    ]
    interrupts = [
        ("nova::dma::DeviceInterrupt{.device_id = %d, .physical_intid = %d, "
         ".virtual_intid = %d, .trigger = nova::dma::InterruptTrigger::k%s}"
         % (device["device_id"], device["physical_intid"],
            device["virtual_intid"], device["trigger"].capitalize()))
        for device in assigned
    ]
    authority = [
        f"nova::GuestAuthority{{.manages = {_mask(guest['manages'])}, "
        f".ivc_peers = {_mask(guest['ivc_peers'])}}}"
        for guest in guests
    ]
    lines = [
        "#pragma once",
        "",
        "// Generated device ownership and cross-VM authority for the selected board and project.",
        "#include \"nova/abi/dma.hpp\"",
        "#include \"nova/abi/guest.hpp\"",
        "",
        "#include <array>",
        "",
        "namespace nova::generated {",
        "",
    ]
    lines += emit_array("nova::dma::Assignment", "kDmaAssignments", assignments)
    lines += emit_array("nova::dma::DeviceStream", "kDeviceStreams", streams)
    lines += emit_array("nova::dma::DeviceRegion", "kDeviceRegions", regions)
    lines += emit_array("nova::dma::DeviceInterrupt", "kDeviceInterrupts", interrupts)
    # One row per configured guest, in guest_table order; EL2 alone reads it, so no guest DTB carries it.
    lines += emit_array("nova::GuestAuthority", "kGuestAuthority", authority)
    lines += ["} // namespace nova::generated", ""]
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("config", type=Path, help="guest configuration YAML")
    ap.add_argument("-o", "--outdir", type=Path, required=True)
    ap.add_argument("--layout", type=Path, default=DEFAULT_LAYOUT,
                    help="guest_layout.h to validate against")
    ap.add_argument("--board-layout", type=Path, required=True,
                    help="selected board_layout.h")
    ap.add_argument("--inventory", type=Path, required=True,
                    help="selected board device inventory")
    ap.add_argument("--no-psci", action="store_true",
                    help="composition does not serve PSCI: omit the psci node and "
                         "the cpu enable-method that depends on it")
    ap.add_argument("--payloads", type=Path, required=True,
                    help="resolved guest binary payload manifest")
    # The core a guest is told it runs on. Passed in because it belongs
    # to the runtime CPU profile this build selected, not to the board's
    # numeric layout — the two change on different axes.
    ap.add_argument("--cpu-compatible", required=True,
                    help="device-tree compatible string for the guest CPUs")
    ap.add_argument("--depfile", type=Path, help="where to write what this read")
    args = ap.parse_args()

    layout = read_layout(args.layout, args.board_layout)
    inventory = load_inventory(args.inventory, layout)
    guests, assigned = load_config(args.config, layout, inventory)
    payloads = load_payloads(args.payloads, guests, layout)

    args.outdir.mkdir(parents=True, exist_ok=True)
    digest = hashlib.sha256()
    # dtc reads every blob back below. Checked once, before any is
    # written, so a broken environment says so instead of surfacing as a
    # traceback from the first round-trip.
    if shutil.which("dtc") is None:
        sys.exit("nova dtb: dtc is missing; run ./bootstrap")
    for i, guest in enumerate(guests):
        blob = build_guest_dtb(
            guest, layout, args.cpu_compatible, serves_psci=not args.no_psci)
        if len(blob) > layout["NOVA_GUEST_DTB_SIZE"]:
            sys.exit(f"nova dtb: {guest['name']}: DTB {len(blob)} bytes exceeds the "
                     f"{layout['NOVA_GUEST_DTB_SIZE']:#x} guest window reservation")
        (args.outdir / f"guest{i}.dtb").write_bytes(blob)
        digest.update(blob)
        # Round-trip through dtc: the byte-level writer cannot see
        # malformed structure in what it just emitted. Unconditional —
        # ./bootstrap installs dtc, so a missing one is a broken
        # environment, and skipping the check quietly is how an image
        # nobody validated reaches a board.
        r = subprocess.run(
            ["dtc", "-I", "dtb", "-O", "dts", "-o", "/dev/null",
             str(args.outdir / f"guest{i}.dtb")],
            capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f"nova dtb: {guest['name']}: dtc rejected the blob:\n{r.stderr}")
    for payload in payloads:
        if payload is not None:
            digest.update(payload["sha256"].encode())
    (args.outdir / "guest_dtbs.S").write_text(
        emit_asm(args.outdir.resolve(), guests, payloads, digest.hexdigest()))
    (args.outdir / "device_policy.hpp").write_text(
        emit_device_policy(inventory, assigned, guests))
    if args.depfile is not None:
        args.depfile.write_text(inputs.depfile(args.outdir / "guest_dtbs.S"))
    print(f"nova dtb: {args.config} -> {len(guests)} guest DTB(s), "
          f"{len(assigned)} device assignment(s) in {args.outdir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
