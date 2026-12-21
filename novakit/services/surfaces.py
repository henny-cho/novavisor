"""The filesystem endpoints one run is observed through.

Owned by the run, not its watcher: the bridge and the demo runner both open them here.
Reading them is the workbench package's job; this module only says where they are.
"""

from __future__ import annotations

import shutil
import socket
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class Surfaces:
    """Where one run's observation surfaces live.

    Whoever opened them releases them; a session resets them between
    runs so a restart never reads the previous run's RAM.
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

    def release(self) -> None:
        self.reset()
        self.port_path.unlink(missing_ok=True)
        try:
            self.directory.rmdir()
        except OSError:
            pass


def sweep_stale_surfaces(base: Path, min_age_seconds: float = 60.0) -> None:
    """Remove observation directories whose bridge died without cleanup.

    Dead means a RAM file with nothing answering on its QMP socket; a directory younger than
    `min_age_seconds` is skipped so a bridge still starting is never swept.
    """
    now = time.time()
    for directory in base.glob("nova-wb-*"):
        try:
            if not (directory / "guest-ram").exists():
                continue
            if now - directory.stat().st_mtime < min_age_seconds:
                continue
            probe = directory / "qmp.sock"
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


def make_surfaces(need_bytes: int = 0) -> Surfaces:
    """Where one run's surfaces live: tmpfs when it can hold `need_bytes`, else disk.

    Sweeps dead bridges first. `need_bytes` is zero for a caller that does not yet know its
    machine; the attach then refuses what does not fit.
    """
    base = Path("/dev/shm")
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
    root = tempfile.mkdtemp(prefix="nova-wb-", dir=base)
    return Surfaces(Path(root))
