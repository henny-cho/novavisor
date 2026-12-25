"""The board map the UI draws, read from the board's layout header and device inventory.

Structure only: addresses, sizes and interrupt numbers that hold whatever runs. Per-run facts are
measured elsewhere and joined by the UI.
"""

from __future__ import annotations

import sys
from collections.abc import Iterable

from ...core.board import BOARD, inventory_path, layout_header
from ...image import abi, dtb
from . import paths
from .taxonomy import Layer

DEFAULT_BOARD = BOARD  # the board a run boots is the one drawn first

# Region kinds, by which the UI styles a region and finds its place. What a region is called is its name.
KIND_EL2 = "el2"
KIND_GUEST = "guest"
KIND_SHARED = "shared"
# Its own kind, not `shared`: `shared` means guest-visible, and the
# trace region is never in a guest's Stage 2. On the one view whose job
# is "what is at this address, and who can see it", drawing them alike
# would state the opposite of the isolation.
KIND_TRACE = "trace"
KIND_PRISTINE = "pristine"
KIND_HOLE = "hole"
KIND_TRAP = "trap"
KIND_ASSIGNED = "assigned"

_TRAPS = "미매핑 → 트랩"  # how a guest reaches a frame that is emulated for it


def platform(board: str = DEFAULT_BOARD) -> dict[str, int]:
    """Return the board numbers the observation layer needs: RAM aperture, PE count, IVC page, trace rings.

    A PA is an offset from `NOVA_BOARD_PHYS_RAM_BASE` into the mmapped RAM file. Exits on a missing define.
    """
    try:
        return abi.read_defines(
            layout_header(board),
            [
                "NOVA_BOARD_PHYS_RAM_BASE",
                "NOVA_BOARD_PHYS_RAM_SIZE",
                "NOVA_BOARD_SMP_CPUS",
                "NOVA_BOARD_IVC_SHM_PA",
                "NOVA_BOARD_TRACE_PA",
                "NOVA_BOARD_TRACE_SIZE",
            ],
        )
    except ValueError as error:
        sys.exit(f"nova workbench: {error}")


def _region(base: int, size: int, kind: str, name: str) -> dict:
    return {"base": base, "size": size, "kind": kind, "name": name}


def _with_holes(base: int, size: int, placed: list[dict]) -> list[dict]:
    """Sort the placed regions and fill every gap, and the tail, with a hole region."""
    regions: list[dict] = []
    cursor = base
    for region in sorted(placed, key=lambda item: item["base"]):
        if region["base"] > cursor:
            regions.append(_region(cursor, region["base"] - cursor, KIND_HOLE, "미사용"))
        regions.append(region)
        cursor = max(cursor, region["base"] + region["size"])
    if cursor < base + size:
        regions.append(_region(cursor, base + size - cursor, KIND_HOLE, "미사용"))
    return regions


def _physical_regions(values: dict) -> list[dict]:
    """The PA map: what the hypervisor placed in the board's RAM."""
    placed = [
        _region(values["NOVA_BOARD_RAM_BASE"], values["NOVA_BOARD_RAM_SIZE"],
                KIND_EL2, "EL2 이미지"),
        _region(values["NOVA_BOARD_GUEST_PA_BASE"], values["NOVA_BOARD_GUEST_PA_SIZE"],
                KIND_GUEST, "게스트 창"),
        _region(values["NOVA_BOARD_IVC_SHM_PA"], values["NOVA_IVC_SHM_SIZE"],
                KIND_SHARED, "IVC 공유 페이지"),
        # Every reservation is drawn: a map showing the trace ring as unused would
        # misstate what is at those addresses.
        _region(values["NOVA_BOARD_TRACE_PA"], values["NOVA_BOARD_TRACE_SIZE"],
                KIND_TRACE, "트레이스 링"),
        _region(values["NOVA_BOARD_PRISTINE_PA"], values["NOVA_BOARD_PRISTINE_SIZE"],
                KIND_PRISTINE, "초기 사본"),
    ]
    return _with_holes(
        values["NOVA_BOARD_PHYS_RAM_BASE"], values["NOVA_BOARD_PHYS_RAM_SIZE"], placed
    )


def _intermediate_regions(values: dict) -> list[dict]:
    """The IPA map every guest sees.

    Not a window with gaps but a set of frames, so no holes are named:
    the space between them is unmapped by construction and any access to
    it aborts rather than trapping into an emulator.
    """
    return sorted(
        [
            _region(values["NOVA_GICD_IPA_BASE"], values["NOVA_GICD_FRAME_SIZE"],
                    KIND_TRAP, f"GICD · {_TRAPS}"),
            _region(values["NOVA_GICR_IPA_BASE"],
                    values["NOVA_GICR_FRAME_SIZE"] * values["NOVA_BOARD_SMP_CPUS"],
                    KIND_TRAP, f"GICR · {_TRAPS}"),
            _region(values["NOVA_VUART_IPA_BASE"], values["NOVA_VUART_IPA_SIZE"],
                    KIND_TRAP, f"vUART · {_TRAPS}"),
            _region(values["NOVA_EDU_BAR0_IPA"], values["NOVA_EDU_BAR0_SIZE"],
                    KIND_ASSIGNED, "EDU BAR0 · 직접 할당"),
            _region(values["NOVA_GUEST_IPA_BASE"], values["NOVA_GUEST_IPA_SIZE"],
                    KIND_GUEST, "게스트 창"),
            _region(values["NOVA_IVC_SHM_IPA"], values["NOVA_IVC_SHM_SIZE"],
                    KIND_SHARED, "IVC 공유 페이지"),
        ],
        key=lambda region: region["base"],
    )


def _blocks(values: dict, inventory: dict) -> list[dict]:
    cpus = values["NOVA_BOARD_SMP_CPUS"]
    gicr_frame = values["NOVA_GICR_FRAME_SIZE"]
    blocks = [
        {
            "id": "gicd", "label": "GICD", "layer": Layer.IC,
            "base": values["NOVA_BOARD_GICD_BASE"],
            "size": values["NOVA_GICD_FRAME_SIZE"],
            "note": "distributor · SPI",
        },
    ]
    # One redistributor frame per PE, in PE order: the 12-column grid
    # then lands GICR·n directly under pCPUn without any placement rule.
    blocks += [
        {
            "id": f"gicr{cpu}", "label": f"GICR·{cpu}", "layer": Layer.IC,
            "base": values["NOVA_BOARD_GICR_BASE"] + cpu * gicr_frame,
            "size": gicr_frame, "cpu": cpu, "note": "SGI · PPI",
        }
        for cpu in range(cpus)
    ]
    blocks.append({
        "id": "smmu", "label": "SMMUv3", "layer": Layer.IC,
        "base": values["NOVA_BOARD_SMMU_BASE"],
        "size": values["NOVA_BOARD_SMMU_SIZE"],
        "intids": [
            values["NOVA_BOARD_SMMU_EVENT_INTID"],
            values["NOVA_BOARD_SMMU_CMD_INTID"],
            values["NOVA_BOARD_SMMU_ERROR_INTID"],
        ],
        "sid_bits": dtb.STREAM_ID_BITS,
    })
    blocks.append({
        "id": "uart0", "label": "PL011 UART0", "layer": Layer.DEV,
        "base": values["NOVA_BOARD_UART0_BASE"], "size": abi.PAGE_SIZE,
        "intid": values["NOVA_BOARD_UART0_INTID"], "owner": "el2",
    })
    for device in inventory["devices"]:
        blocks.append({
            "id": device["id"],
            "label": (device["compatible"].split(",")[-1] or device["id"]).upper(),
            "layer": Layer.DEV,
            "base": device["mmio_base"], "size": device["mmio_size"],
            "intid": device["physical_intid"],
            "streams": list(device["streams"]),
            "driven": device["device_id"] == values.get("NOVA_BOARD_DMA_DEVICE_ID"),
        })
    if "NOVA_BOARD_PCIE_ECAM_BASE" in values:
        blocks.append({
            "id": "ecam", "label": "PCIe ECAM", "layer": Layer.DEV,
            "base": values["NOVA_BOARD_PCIE_ECAM_BASE"],
            "note": "low window",
        })
    return blocks


def board_map(
    board: str = DEFAULT_BOARD,
    direct: Iterable[str] = (),
    *,
    cpu_compatible: str = "",
) -> dict:
    """Return one board's drawable description from its layout header and device inventory.

    `direct` names the paths this run can witness (see `events.observable`); an empty `cpu_compatible`
    means no image is built yet and is shown as unknown.
    """
    # Every integer constant of both headers; a board without a PCIe aperture has no ECAM define and
    # draws one block fewer, which is the fact about it.
    header = layout_header(board)
    values = dict(dtb.read_layout(abi.GUEST_LAYOUT, header))
    try:
        name = abi.read_string_define(header, "NOVA_BOARD_NAME")
    except ValueError as error:
        sys.exit(f"nova workbench: {error}")
    blocks = _blocks(values, dtb.load_inventory(inventory_path(board), values))
    return {
        "name": name,
        "cpus": values["NOVA_BOARD_SMP_CPUS"],
        "cpu": cpu_compatible,
        # Flat vCPU slots are a fixed stride, so the UI maps a scheduler
        # slot back to (vm, index) without a table of its own.
        "max_guests": abi.MAX_GUESTS,
        "vcpu_stride": abi.MAX_VCPUS_PER_VM,
        "blocks": blocks,
        # `direct` comes from the caller because it is not a fact about
        # the board: it is what *this run* can witness, and the board
        # map is the same on a stripped image as on a debug one.
        "edges": paths.edges(
            values["NOVA_BOARD_SMP_CPUS"], [block["id"] for block in blocks], direct
        ),
        "regions": {
            "pa": _physical_regions(values),
            "ipa": _intermediate_regions(values),
        },
    }
