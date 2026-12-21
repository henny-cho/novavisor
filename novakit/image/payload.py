"""One payload record: the binary, its digest, and where it is placed.

A formatter only: the DTB generator reads every record back and checks it against its guest table.
"""

from __future__ import annotations

import hashlib
from pathlib import Path


def make_record(
    binary: Path,
    *,
    guest: int,
    name: str,
    load_pa: int,
    entry: int,
    memory_size: int,
) -> dict:
    binary = binary.resolve()
    return {
        "guest": guest,
        "name": name,
        "binary": str(binary),
        "sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "load_pa": load_pa,
        "entry": entry,
        "memory_size": memory_size,
    }
