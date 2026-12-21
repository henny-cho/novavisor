"""The image's answers, read once for the whole suite.

This reads the document the build wrote beside the ELF (the bridge's answers, in milliseconds),
cached because discovery runs every module in one process. Nothing here opens the image: asking
what the view cannot answer would add a second, slower reader beside the build's.
"""

from __future__ import annotations

import functools

from novakit.image import observe
from tests import REPO

ELF = REPO / "build" / "aarch64-debug" / "novavisor.elf"
VIEW = observe.artifact_of(ELF)


@functools.cache
def view() -> observe.View:
    """Every observation, table symbol and vocabulary this image gives."""
    return observe.load(VIEW, ELF)
