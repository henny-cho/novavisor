"""The filesystem endpoints one run is observed through.

Owned by the run, not its watcher: the bridge and the demo runner both open them here.
Reading them is the workbench package's job; this module only says where they are.
"""

from __future__ import annotations

import contextlib
import fcntl
import os
import shutil
import sys
import tempfile
import time
from collections.abc import Callable, Iterator, Sequence
from dataclasses import dataclass
from pathlib import Path

from ..core import board

# Guest RAM is a tmpfs file where the host has one, and every run's directory is found by this name.
_SHM = Path("/dev/shm")
_PREFIX = "nova-wb-"
# What one run may put there: the RAM of the one board's machine, and an image with room to grow.
_RUN_BYTES = board.aperture_bytes(board.MACHINE_ARGS) + (16 << 20)


@dataclass(frozen=True)
class Surfaces:
    """Where one run's observation surfaces live, for as long as `open_surfaces()` holds them.

    A RAM file here stands for a machine that does: whoever ends one resets them.
    """

    directory: Path

    @property
    def shm_path(self) -> Path:
        return self.directory / "guest-ram"

    @property
    def image_path(self) -> Path:
        """The image this run boots: its own, whatever is built since."""
        return self.directory / "novavisor.elf"

    @property
    def gdb_path(self) -> Path:
        return self.directory / "gdb.sock"

    @property
    def port_path(self) -> Path:
        """Where the bridge says which port it answers on, found the way its sockets are."""
        return self.directory / "port"

    @property
    def port(self) -> int | None:
        """The port of the bridge that opened these, or None where none has said one."""
        with contextlib.suppress(FileNotFoundError, ValueError):
            return int(self.port_path.read_text())
        return None

    @property
    def driven_path(self) -> Path:
        """Present when the opener writes the machine's command ring itself: a ring has one write cursor."""
        return self.directory / "driven"

    def attach(self, command: Sequence[str], *, debug: bool = False) -> list[str]:
        """`command`, its machine's memory readable here. gdb listens here too, or for `debug` on :1234 with the CPU held.

        Refused by `SystemExit` where the memory does not fit.
        """
        attached = board.attach_workbench(
            list(command), shm_path=self.shm_path, gdb_path=None if debug else self.gdb_path
        )
        return [*attached, "-s", "-S"] if debug else attached

    def reset(self) -> None:
        # The port outlives a target change: it belongs to the bridge,
        # not to the machine the bridge happens to be running.
        self.shm_path.unlink(missing_ok=True)
        self.gdb_path.unlink(missing_ok=True)


@contextlib.contextmanager
def _opened(directory: Path) -> Iterator[int]:
    handle = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
    try:
        yield handle
    finally:
        os.close(handle)


def _held_since(directory: Path) -> float | None:
    """When a directory whose opener still lives last changed, else None: the kernel drops a dead opener's lock."""
    with contextlib.suppress(FileNotFoundError), _opened(directory) as handle:  # gone since it was listed
        try:
            fcntl.flock(handle, fcntl.LOCK_SH | fcntl.LOCK_NB)
        except BlockingIOError:
            return os.fstat(handle).st_mtime
    return None


def _latest(holds: Callable[[Surfaces], bool]) -> Surfaces | None:
    """Of the live runs that `holds`, the one whose directory changed last."""
    runs = filter(holds, map(Surfaces, _SHM.glob(f"{_PREFIX}*")))
    held = {run: since for run in runs if (since := _held_since(run.directory)) is not None}
    return max(held, key=held.get, default=None)


def to_read() -> Surfaces | None:
    """The run to read: a bridge's machine, else the newest one, else a bridge, whose history outlives its machine."""
    return (
        _latest(lambda run: run.shm_path.exists() and run.port is not None)
        or _latest(lambda run: run.shm_path.exists())
        or _latest(lambda run: run.port is not None)
    )


def to_drive() -> Surfaces | None:
    """The newest machine whose opener leaves its command ring to others."""
    return _latest(lambda run: run.shm_path.exists() and not run.driven_path.exists())


def sweep_stale_surfaces(base: Path, min_age_seconds: float = 60.0) -> None:
    """Remove the directories nobody holds, but for one younger than `min_age_seconds`: its opener may be about to."""
    now = time.time()
    for directory in base.glob(f"{_PREFIX}*"):
        with contextlib.suppress(OSError):  # one that cannot be asked about is left alone
            if now - directory.stat().st_mtime >= min_age_seconds and _held_since(directory) is None:
                shutil.rmtree(directory, ignore_errors=True)


@contextlib.contextmanager
def open_surfaces(*, driven: bool) -> Iterator[Surfaces]:
    """A run's surfaces, held while the block runs and removed with it: on tmpfs where that has the room, else disk.

    Sweeps what dead openers left first. `driven` says the opener writes the command ring.
    """
    base = _SHM
    if base.is_dir():
        sweep_stale_surfaces(base)
        free = shutil.disk_usage(base).free
        if free < _RUN_BYTES:
            print(
                f"[surfaces] {base} has {free >> 20} MiB free and this run needs "
                f"{_RUN_BYTES >> 20} MiB; backing guest RAM on disk instead",
                file=sys.stderr,
            )
            base = None
    else:
        base = None
    surfaces = Surfaces(Path(tempfile.mkdtemp(prefix=_PREFIX, dir=base)))
    with _opened(surfaces.directory) as handle:
        fcntl.flock(handle, fcntl.LOCK_EX)
        try:
            if driven:
                surfaces.driven_path.touch()
            yield surfaces
        finally:
            shutil.rmtree(surfaces.directory, ignore_errors=True)
