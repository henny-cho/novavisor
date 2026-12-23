"""The filesystem endpoints one run is observed through.

Owned by the run, not its watcher: the bridge and the demo runner both open them here.
Reading them is the workbench package's job; this module only says where they are.
"""

from __future__ import annotations

import contextlib
import shutil
import socket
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
    def qmp_path(self) -> Path:
        return self.directory / "qmp.sock"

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
        self.qmp_path.unlink(missing_ok=True)
        self.gdb_path.unlink(missing_ok=True)


def _latest(holds: Callable[[Surfaces], bool]) -> Surfaces | None:
    """The run most recently opened on this host that `holds`, or None."""
    found = filter(holds, map(Surfaces, _SHM.glob(f"{_PREFIX}*")))
    return max(found, key=lambda run: run.directory.stat().st_mtime, default=None)


def bridged() -> Surfaces | None:
    """The newest run a bridge answers for."""
    return _latest(lambda run: run.port_path.exists())


def machine() -> Surfaces | None:
    """The newest run with a machine's memory to read."""
    return _latest(lambda run: run.shm_path.exists())


def sweep_stale_surfaces(base: Path, min_age_seconds: float = 60.0) -> None:
    """Remove observation directories whose bridge died without cleanup.

    Dead means a RAM file with nothing answering on its QMP socket; a directory younger than
    `min_age_seconds` is skipped so a bridge still starting is never swept.
    """
    now = time.time()
    for directory in base.glob(f"{_PREFIX}*"):
        try:
            if not Surfaces(directory).shm_path.exists():
                continue
            if now - directory.stat().st_mtime < min_age_seconds:
                continue
            probe = Surfaces(directory).qmp_path
            if probe.exists():
                with socket.socket(socket.AF_UNIX) as sock:
                    sock.settimeout(0.2)
                    try:
                        sock.connect(str(probe))
                        continue  # a live QEMU still answers here
                    except OSError:
                        pass
            shutil.rmtree(directory, ignore_errors=True)
        except OSError:
            continue


@contextlib.contextmanager
def open_surfaces(need_bytes: int = 0) -> Iterator[Surfaces]:
    """A run's surfaces, removed when the block ends however it ends: on tmpfs when it can hold `need_bytes`, else disk.

    Sweeps dead bridges first. `need_bytes` is zero for a caller that does not yet know its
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
    try:
        yield surfaces
    finally:
        surfaces.reset()
        surfaces.port_path.unlink(missing_ok=True)
        with contextlib.suppress(OSError):
            surfaces.directory.rmdir()
