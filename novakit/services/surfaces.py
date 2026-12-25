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
from collections.abc import Callable, Iterator
from dataclasses import dataclass
from pathlib import Path

# Guest RAM is a tmpfs file where the host has one, and every run's directory is found by this name.
_SHM = Path("/dev/shm")
_PREFIX = "nova-wb-"


@dataclass(frozen=True)
class Surfaces:
    """Where one run's observation surfaces live, for as long as `open_surfaces()` holds them.

    A session resets them between runs so a restart never reads the previous run's RAM.
    """

    directory: Path

    @property
    def shm_path(self) -> Path:
        return self.directory / "guest-ram"

    @property
    def gdb_path(self) -> Path:
        return self.directory / "gdb.sock"

    @property
    def port_path(self) -> Path:
        """Where the bridge says which port it answers on, found the way its sockets are."""
        return self.directory / "port"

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


def bridged() -> Surfaces | None:
    """The newest run a bridge answers for."""
    return _latest(lambda run: run.port_path.exists())


def machine() -> Surfaces | None:
    """The newest run with a machine's memory to read."""
    return _latest(lambda run: run.shm_path.exists())


def sweep_stale_surfaces(base: Path, min_age_seconds: float = 60.0) -> None:
    """Remove the directories nobody holds, but for one younger than `min_age_seconds`: its opener may be about to."""
    now = time.time()
    for directory in base.glob(f"{_PREFIX}*"):
        with contextlib.suppress(OSError):  # one that cannot be asked about is left alone
            if now - directory.stat().st_mtime >= min_age_seconds and _held_since(directory) is None:
                shutil.rmtree(directory, ignore_errors=True)


@contextlib.contextmanager
def open_surfaces(need_bytes: int = 0) -> Iterator[Surfaces]:
    """A run's surfaces, held while the block runs and removed with it: on tmpfs when it can hold `need_bytes`, else disk.

    Sweeps what dead openers left first. `need_bytes` is zero for a caller that does not yet know its
    machine; the attach then refuses what does not fit.
    """
    base = _SHM
    if base.is_dir():
        sweep_stale_surfaces(base)
        free = shutil.disk_usage(base).free
        if need_bytes and free < need_bytes:
            print(
                f"[surfaces] {base} has {free >> 20} MiB free and this run needs "
                f"{need_bytes >> 20} MiB; backing guest RAM on disk instead",
                file=sys.stderr,
            )
            base = None
    else:
        base = None
    surfaces = Surfaces(Path(tempfile.mkdtemp(prefix=_PREFIX, dir=base)))
    with _opened(surfaces.directory) as handle:
        fcntl.flock(handle, fcntl.LOCK_EX)
        try:
            yield surfaces
        finally:
            surfaces.reset()
            surfaces.port_path.unlink(missing_ok=True)
            with contextlib.suppress(OSError):
                surfaces.directory.rmdir()
