"""The guest RAM file, and the answers a look or a request can get besides what it was for."""

from __future__ import annotations

import os
from collections.abc import Iterator
from contextlib import contextmanager
from pathlib import Path
from typing import BinaryIO

from ...image import elfsym


class NotYet(Exception):
    """Not placed, or not whole, at this instant: a boot in progress, so the same look may succeed later."""


class LayoutMismatch(Exception):
    """The firmware laid this region out in a way this build does not read; asking again changes nothing."""


class Refused(ValueError):
    """What was asked is not a thing to ask, or not now. Its words are for whoever asked."""


# What a look can meet without anything being wrong. A half-written value
# is the decoder's own finding, so it keeps the decoder's type.
NOT_YET = (NotYet, elfsym.TornRead)


@contextmanager
def ram_file(path: Path, needs: int, mode: str = "rb") -> Iterator[BinaryIO]:
    """Open the RAM file once it holds `needs` bytes.

    QEMU creates the file and sizes it after, so an absent, empty or short one is a launch in progress.
    """
    try:
        backing = Path(path).open(mode)
    except FileNotFoundError as error:
        raise NotYet(f"no RAM file at {path}") from error
    with backing:
        size = os.fstat(backing.fileno()).st_size
        if size < needs:
            raise NotYet(f"the RAM file holds {size:#x} bytes of the {needs:#x} this reads")
        yield backing
