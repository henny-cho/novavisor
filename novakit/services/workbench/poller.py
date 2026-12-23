"""Publish S-layer snapshots and maintain observation/memory-map state."""

from __future__ import annotations

import asyncio  # noqa: TID251 — the event loop lives here
from collections.abc import Callable
from pathlib import Path
from typing import TYPE_CHECKING

from ...image import observe
from . import commands, observations, regimes, snapshot
from .protocol import Kind, LifeEvent, Phase, Src
from .regions import LayoutMismatch, NotYet

if TYPE_CHECKING:
    from .session import Session
    from .store import StateStore

POLL_INTERVAL_SECONDS = 0.05


class ObservationPoller:
    """Manages DWARF observation providers, memory maps, and S-layer polling."""

    def __init__(
        self,
        store: StateStore,
        session: Session,
        board_numbers_fn: Callable[[], dict[str, int]],
        reject_fn: Callable[[str, str | None], None],
    ) -> None:
        self.store = store
        self.session = session
        self._board_numbers = board_numbers_fn
        self._reject = reject_fn

        self.poller: snapshot.SnapshotPoller | None = None
        self.provider: snapshot.SnapshotProvider | None = None
        self.capture: regimes.Capture | None = None
        self.writer: commands.Writer | None = None
        # This run's own verdicts: its image cannot be observed, or takes no commands.
        self.unobservable = False
        self.undriveable = False

    def new_run(self) -> None:
        self._close()
        self.unobservable = self.undriveable = False

    def _close(self) -> None:
        """Let go of the machine: what reads its memory, and its command page."""
        self._drop_snapshots()
        writer, self.writer = self.writer, None
        if writer is not None:
            writer.close()

    def _drop_snapshots(self) -> None:
        """Let go of what reads the machine's memory. Its command page is no part of that, and lives as long as the run."""
        provider, self.provider = self.provider, None
        self.poller = None
        self.capture = None
        if provider is not None:
            provider.close()

    def refresh_memory_map(self) -> None:
        """Publish this run's topology whenever it has moved."""
        if self.capture is None:
            return
        topology = self.capture.refresh()
        if topology is not None:
            self.session.adopt_memory_map(topology)

    def ensure_writer(self) -> commands.Writer | None:
        """Return this run's command writer, opened at the image's command-page symbol once EL2 formats it.

        Opening publishes the command rows. A build without the page, or with one that cannot be read or
        opened, settles the run with no writer and leaves the snapshots alone.
        """
        session = self.session
        if session.state.phase is not Phase.RUNNING or session.surfaces is None or session.view is None:
            return None
        if self.writer is not None or self.undriveable:
            return self.writer
        symbols = session.view.symbols
        if not symbols.has(observations.COMMAND_PAGE):
            # This build carries no command component. Settled for the
            # run: the absent block is how a reader is told so.
            self.undriveable = True
            return None
        page, size = symbols.extent_of(observations.COMMAND_PAGE)
        try:
            self.writer = commands.Writer(
                session.surfaces.shm_path, self._board_numbers()["NOVA_BOARD_PHYS_RAM_BASE"], page, size
            )
        except NotYet:
            # EL2 has not placed the page yet. Nothing is settled, so no
            # reason is given and the next tick looks again.
            return None
        except (LayoutMismatch, OSError) as error:
            # Neither a layout this build cannot read nor a file it may not write
            # changes by asking again: settle the run, and say why once.
            self.undriveable = True
            self._reject(f"cmd: {error}", None)
            return None
        self.session.adopt_command_ring(self.writer.as_dict())
        return self.writer

    def _build_provider(self, elf_path: Path, shm_path: Path):
        """This run's S reader: RAM mapped here, the image already answered by the build."""
        view = self.session.view
        if view is None:
            raise observe.Stale(f"no observation view for {elf_path.name}")
        return snapshot.open_provider(
            elf_path, shm_path, self._board_numbers()["NOVA_BOARD_PHYS_RAM_BASE"], view
        )

    async def ensure_poller(self) -> snapshot.SnapshotPoller | None:
        """The S reader for this run, built once and shared."""
        session = self.session
        if session.state.phase is not Phase.RUNNING or session.elf_path is None:
            return None
        if session.surfaces is None:
            return None
        if self.poller is not None or self.unobservable:
            return self.poller
        built = self._build_provider(session.elf_path, session.surfaces.shm_path)
        self.provider = built
        self.poller = snapshot.SnapshotPoller(built)
        self.capture = regimes.Capture(built, built.regimes)
        return self.poller

    async def loop(self) -> None:
        """Publish S-layer snapshots while a run is live."""
        try:
            while True:
                await asyncio.sleep(POLL_INTERVAL_SECONDS)
                try:
                    poller = await self.ensure_poller()
                    if poller is None:
                        continue
                    self.refresh_memory_map()
                    self.ensure_writer()
                    if self.session.state.machine.rest is not None:
                        continue
                    for obs, value in poller.tick():
                        payload = {"values": value}
                        stamp = poller.stamp(obs.topic)
                        if stamp is not None:
                            payload["ts"] = stamp
                        self.store.publish(obs.topic, Kind.SNAPSHOT, payload, src=Src.SNAP)
                except NotYet:
                    continue
                except Exception as error:
                    self.store.announce(LifeEvent.SNAPSHOT_UNAVAILABLE, {"error": str(error)})
                    self.unobservable = True
                    self._drop_snapshots()
        finally:
            self._close()
