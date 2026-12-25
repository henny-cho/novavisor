"""A bridge as a run would have handed it over.

`bridge()` has no machine behind it, for tests of an answer, a refusal or a replay; `running()`
is the mid-run state a launch leaves. Knobs, not a base class, so a test inherits nothing to read
past. Stand-ins stay with their tests: one faked here would round-trip through one encoder.
"""

from __future__ import annotations

import json
from pathlib import Path

from novakit.services.surfaces import Surfaces
from novakit.services.workbench.protocol import Phase
from novakit.services.workbench.server import Bridge, Page
from novakit.services.workbench.state import Machine, SessionState

# A UI root for the socket-side tests: they never serve a file, and a
# real directory would suggest they might.
NOWHERE = Path("/nonexistent")


def bridge(*, ui_root: Path = NOWHERE, surfaces: Surfaces | None = None,
           trace_history: int | None = None) -> Bridge:
    """A bridge with nothing behind it, drained of its opening frames."""
    made = Bridge(
        ui_root=ui_root,
        **({} if surfaces is None else {"surfaces": surfaces}),
        **({} if trace_history is None else {"trace_history": trace_history}),
    )
    made.store.drain()
    return made


def running(directory: Path, *, run_id: int = 1, board: dict[str, int] | None = None,
            shm: bytes | None = None, view: object | None = None,
            ui_root: Path | None = None) -> Bridge:
    """A bridge whose session is mid-run, backed by `directory`.

    `shm` is the RAM file the observation layers mmap; `view` is the resolved image the S layer
    refuses to poll without; `board` replaces the header numbers to put a region somewhere writable.
    """
    surfaces = Surfaces(directory)
    if shm is not None:
        surfaces.shm_path.write_bytes(shm)
    made = bridge(ui_root=directory if ui_root is None else ui_root, surfaces=surfaces)
    stand_running(made, run_id)
    made.session.elf_path = directory / "novavisor.elf"
    made.session.view = view
    if board is not None:
        made._board = board
    made.store.drain()
    return made


def stand_running(made: Bridge, run_id: int = 1) -> None:
    """Put the session where a launch leaves it, with nothing launched."""
    made.session.state = SessionState(Phase.RUNNING, machine=Machine(run_id=run_id))


# The one page behind every question a test asks without naming a connection.
READER = object()


def join(made: Bridge, connection: object) -> Page:
    """A page that is there, with nobody writing out what it is sent."""
    return made._pages.setdefault(connection, Page())


def ask(made: Bridge, message: str | bytes) -> None:
    """One uplink from a page that is still there."""
    join(made, READER)
    made._dispatcher.handle(message, READER)


def heard(made: Bridge, connection: object = READER) -> list[dict]:
    """What one page has been sent and not yet read: the broadcast, and the answers to what it asked."""
    page = join(made, connection)
    made._deliver()
    messages = [page.outbox.get_nowait() for _ in range(page.outbox.qsize())]
    return [frame for message in messages for frame in json.loads(message)]


def relaunch(made: Bridge) -> None:
    """Another machine in the last one's place, announced in the phase the session announces it in."""
    made.session.state = made.session.state.entered(Phase.BUILDING)
    made.session.on_run_start()
    made.session.state = made.session.state.launched(Phase.RUNNING)
