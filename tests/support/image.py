"""The image's answers, read once for the whole suite.

Cached because discovery runs every module in one process and the walk takes seconds.
"""

from __future__ import annotations

import functools

from novakit.image import observe
from novakit.machine import observations
from tests import REPO

ELF = REPO / "build" / "aarch64-debug" / "novavisor.elf"


@functools.cache
def view() -> observe.View:
    """Every observation, table symbol and vocabulary this image gives."""
    return observations.resolve(ELF)
