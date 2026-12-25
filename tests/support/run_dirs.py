"""Where runs keep their directories, put somewhere a test may look and count."""

from __future__ import annotations

import contextlib
from collections.abc import Iterator
from pathlib import Path
from unittest import mock

from novakit.services import surfaces


@contextlib.contextmanager
def under(root: Path) -> Iterator[None]:
    """Every run opened inside the block stands in `root`, however little room it has."""
    with mock.patch.object(surfaces, "_SHM", root), mock.patch.object(surfaces, "_RUN_BYTES", 0):
        yield
