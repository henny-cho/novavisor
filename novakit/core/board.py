"""The QEMU board every run targets.

One owner for the machine model: a demo, a firmware chain and a soak must
disagree about nothing except the image they boot.
"""

from __future__ import annotations

import functools
import os
import shutil
from collections.abc import Sequence
from pathlib import Path

from ..image import abi
from . import config

QEMU = os.environ.get("NOVA_QEMU", "qemu-system-aarch64")
BOARD = "qemu_virt"
# The machine every run boots, read from its header: the image was built for these cores and this RAM.
_MACHINE = abi.read_defines(
    config.board_machine_dir(BOARD) / "machine.h",
    ["NOVA_BOARD_SMP_CPUS", "NOVA_BOARD_PHYS_RAM_SIZE"],
)
# The CPU is not here: which core a run presents belongs to the image
# that will run on it, and a default would be the one thing able to
# disagree with what the compiler emitted.
MACHINE_ARGS = (
    "-machine",
    "virt,virtualization=on,gic-version=3,iommu=smmuv3,highmem-ecam=off",
    "-smp",
    str(_MACHINE["NOVA_BOARD_SMP_CPUS"]),
    "-nographic",
    "-nic",
    "none",
    "-m",
    str(_MACHINE["NOVA_BOARD_PHYS_RAM_SIZE"] >> 20),
)
# The QEMU model emulating each compatible this board's inventory names; a 40-bit DMA mask lets the EDU reach
# every guest window.
_QEMU_MODELS = {"qemu,edu": "edu,dma_mask=0xffffffffff"}


def layout_header(board: str) -> Path:
    return config.BOARD_DIR / board / "include" / "hal" / "board" / "active" / "board_layout.h"


def inventory_path(board: str) -> Path:
    return config.board_machine_dir(board) / "device_inventory.yml"


@functools.cache
def _board_inputs() -> tuple[dict[str, int], dict]:
    """The layout and device inventory of the board every run boots, as the image generator resolves them."""
    from ..image import dtb  # noqa: PLC0415 — PyYAML only where a run reads its config

    layout = dict(dtb.read_layout(abi.GUEST_LAYOUT, layout_header(BOARD)))
    return layout, dtb.load_inventory(inventory_path(BOARD), layout)


def devices(guest_config: Path) -> list[str]:
    """A -device argument per board device the guest config assigns, read by the image generator's own parser:
    the image was built from this config, so the run attaches exactly what it assigns."""
    from ..image import dtb  # noqa: PLC0415 — PyYAML only where a run reads its config

    layout, inventory = _board_inputs()
    _, assigned = dtb.load_config(guest_config, layout, inventory)
    argv: list[str] = []
    for device in assigned:
        model = _QEMU_MODELS.get(device["compatible"])
        if model is None or "pci" not in device:
            raise SystemExit(f"[board] no QEMU PCI model for inventory device '{device['id']}'")
        argv += ["-device", f"{model},bus=pcie.0,addr={device['pci']['slot']}.{device['pci']['function']}"]
    return argv


def command(
    *,
    cpu_model: str,
    guest_config: Path,
    kernel: Path | None = None,
    bios: Path | None = None,
    secure: bool = False,
) -> list[str]:
    """One QEMU command line. `cpu_model` comes from the image's own view, the devices from its guest config.

    Required rather than defaulted: a default is what let a build tuned
    for one core be executed on another with nothing to notice.
    """
    args = list(MACHINE_ARGS)
    if secure:
        args[1] = f"{args[1]},secure=on"
    argv = [QEMU, *args, "-cpu", cpu_model]
    if kernel is not None:
        argv += ["-kernel", str(kernel)]
    if bios is not None:
        argv += ["-bios", str(bios)]
    return argv + devices(guest_config)


def aperture_bytes(command: Sequence[str]) -> int:
    """How much guest RAM a composed command asks for, from its own -m.

    Read back rather than passed alongside: an observation backend is a
    file of exactly this size, and whoever places that file needs the
    number the machine will actually be given.
    """
    return int(command[list(command).index("-m") + 1]) << 20


def attach_workbench(
    command: list[str],
    *,
    shm_path: Path | str,
    qmp_path: Path | str,
    gdb_path: Path | str | None = None,
) -> list[str]:
    """Extend a composed command with the workbench's observation surfaces.

    Guest RAM becomes a shareable file the bridge can mmap read-only, and
    a QMP socket exposes machine-level control. The frozen MACHINE_ARGS
    stay untouched: the memory size is read back from the command's own
    -m value, and the backend is merged into its -machine string.

    Refused when the filesystem holding that file cannot fit it. QEMU
    allocates the backend lazily, so a short one does not fail at launch:
    it fails when the guest touches the page that does not fit, and the
    machine dies with no output and nothing saying why. A container's
    default /dev/shm is 64 MiB, which holds a small guest and not a
    Linux one.
    """
    argv = list(command)
    memory_mib = argv[argv.index("-m") + 1]
    need = aperture_bytes(argv)
    free = shutil.disk_usage(Path(shm_path).parent).free
    if free < need:
        raise SystemExit(
            f"[board] guest RAM backend needs {need >> 20} MiB under "
            f"{Path(shm_path).parent}, which has {free >> 20} MiB free"
        )
    argv[argv.index("-machine") + 1] += ",memory-backend=wbram"
    argv += [
        "-object",
        f"memory-backend-file,id=wbram,size={memory_mib}M,mem-path={shm_path},share=on",
        "-qmp",
        f"unix:{qmp_path},server=on,wait=off",
    ]
    if gdb_path is not None:
        argv += ["-gdb", f"unix:{gdb_path},server=on,wait=off"]
    return argv
