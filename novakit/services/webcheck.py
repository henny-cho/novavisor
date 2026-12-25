"""The shipped page against a bridge that is really there.

The unit tests feed the page frames written by hand, so a field renamed on the bridge alone passes
them all. Here the page drives a run and then reads its recording; its steps live beside it.
"""

from __future__ import annotations

import tempfile
from pathlib import Path

from ..core import config, proc
from .workbench import server

# Two guests, a console that answers and a guest to stop: everything the page can ask for, and no image to fetch.
DEMO = "10_console_mux"


def _page(script: str, *arguments: str) -> server.Visitor:
    return lambda address: proc.call(["node", f"live/{script}", address, *arguments], cwd=config.WEB_DIR)


def check(demo: str) -> int:
    with tempfile.TemporaryDirectory(prefix="nova-check-") as record:
        return server.visit(record=Path(record), live=_page("run.mjs", demo), replay=_page("replay.mjs"))
