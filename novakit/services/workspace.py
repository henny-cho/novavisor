"""Use cases for the primary hypervisor workspace."""

from __future__ import annotations

from collections.abc import Callable
from pathlib import Path

from ..core import board, proc
from . import artifacts, checks, cmake, surfaces

INSPECTORS: dict[str, Callable[[Path], list[str]]] = {
    "size": lambda elf: ["aarch64-none-elf-size", str(elf)],
    "disassemble": lambda elf: [
        "aarch64-none-elf-objdump",
        "-d",
        "-S",
        "-C",
        str(elf),
    ],
}


def build(spec: cmake.BuildSpec) -> int:
    cmake.build(spec)
    return 0


def clean() -> int:
    with cmake.sole_builder():
        cmake.clean()
    return 0


def run(spec: cmake.BuildSpec, *, debug: bool = False) -> int:
    with surfaces.open_surfaces(driven=False) as opened:
        elf = cmake.build(spec, opened.image_path)
        command = board.command(kernel=elf, cpu_model=artifacts.runtime_cpu(elf), guest_config=spec.config_path)
        if debug:
            print("==> Launching QEMU with GDB stub on :1234 (CPU halted).")
            print(f"==> Hypervisor symbols: {elf}")
            print("==> Press Ctrl-A then x in QEMU to exit.")
        return proc.call(opened.attach(command, debug=debug))


def inspect(spec: cmake.BuildSpec, operation: str) -> int:
    elf = cmake.resolve_elf(spec, rebuild=False)
    return proc.call(INSPECTORS[operation](elf))


def inspect_symbols(spec: cmake.BuildSpec) -> int:
    """In-process, unlike INSPECTORS: the reader is our own manifest."""
    return checks.describe_symbols(cmake.resolve_elf(spec, rebuild=False))
