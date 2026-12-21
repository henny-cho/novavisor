"""What a generator read, reported by the generator as a depfile.

Inputs are the package modules the import reached plus every file passed to `record` (headers through
`abi`, configs and binaries through `dtb`), so a generator that grows a dependency lists nothing by hand.
"""

from __future__ import annotations

import sys
from pathlib import Path

from ..core.config import PACKAGE

# Files read this process, in the order nobody cares about.
_READ: set[Path] = set()


def record(path: Path) -> None:
    """Note a file that was read, for the dependency it becomes."""
    _READ.add(Path(path).resolve())


def _loaded() -> set[Path]:
    """Modules of this tooling that the import actually reached.

    From `sys.modules` rather than parsed out of the source: conditional,
    lazy and plain imports are one question, and only the loader knows.
    """
    found = set()
    for module in list(sys.modules.values()):
        name = getattr(module, "__file__", None)
        if name is None:
            continue
        path = Path(name).resolve()
        if path.is_relative_to(PACKAGE):
            found.add(path)
    return found


def depfile(output: Path) -> str:
    """A make rule naming what `output` was built from.

    Absolute paths: the reader's "here" is the build directory and this
    program's is wherever it was run from.
    """
    inputs = sorted(_loaded() | _READ)
    listed = " \\\n  ".join(_escape(path) for path in inputs)
    return f"{_escape(Path(output).resolve())}: {listed}\n"


def _escape(path: Path) -> str:
    # A space in a path would otherwise end one input and start another.
    return str(path).replace(" ", "\\ ")
