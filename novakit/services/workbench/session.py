"""QEMU session lifecycle: one live child, one owner, one text path.

Firmware output enters through `_on_readable` and leaves as store frames. `Session.state` is what the
session is, and `_become` the one place it changes. Blocking work (builds, child teardown) runs in the default executor.
"""

from __future__ import annotations

import asyncio  # noqa: TID251 — the event loop lives here
import sys
from collections.abc import Awaitable, Callable
from dataclasses import dataclass
from pathlib import Path

from ...core import board, cpu_profiles
from ...image import observe
from ...machine import derive, events, hardware, paths
from ...machine.observations import observation_rates
from ...machine.regions import Refused
from ...machine.taxonomy import vocabulary
from .. import artifacts, cmake, expect, manifest, spawn, steps, verify
from ..surfaces import Surfaces
from . import anchors
from .protocol import (
    MAX_BUCKETS,
    MAX_PERIOD,
    MAX_REPEATS,
    MAX_STEPS,
    Kind,
    LifeEvent,
    Phase,
    Src,
    Topic,
)
from .state import Act, Hold, SessionState, refusal
from .store import StateStore


@dataclass(frozen=True)
class Target:
    demo: str
    variant: str | None = None
    verify: bool = False


@dataclass(frozen=True)
class Prepared:
    scenario: expect.Scenario
    topology: dict
    # What the build resolved about the image, or None for a run without one.
    view: observe.View | None = None


def _catalog() -> list[dict]:
    # Named variants only: a manifest without a `variants:` block gets one
    # synthetic unnamed variant, which is nothing for a picker to offer.
    return [
        {
            "id": manifest.demo_id(name),
            "name": name,
            "variants": [
                variant["name"]
                for variant in manifest.manifest_variants(demo_manifest)
                if variant.get("name")
            ],
        }
        for name, demo_manifest in manifest.iter_demos()
        if demo_manifest.get("enabled", False)
    ]


def image_answers(elf: Path | None = None) -> observe.View | None:
    """Return the build's view of an image, read fresh each time, or None.

    No image yet is silent; a built image whose view is missing or stale is reported once.
    """
    path = cmake.default_image() if elf is None else Path(elf)
    if not path.is_file():
        return None
    try:
        return observe.view_of(path)
    except (observe.Stale, OSError) as error:
        _say_once(str(error))
        return None


_SAID: set[str] = set()


def _say_once(message: str) -> None:
    if message not in _SAID:
        _SAID.add(message)
        print(f"[workbench] {message}", file=sys.stderr)


def image_capability(view: observe.View | None, tracing: bool = False) -> set[str]:
    """Return the paths this run can show direct evidence for; `tracing` stays False until the rings exist."""
    return events.observable(None if view is None else view.symbols, tracing)


def _world(view: observe.View | None, elf: Path | None) -> dict:
    """Return what every topology says whatever the target: board, catalogue, stops, vocabulary, timers,
    observations, limits and image identity.
    """
    identity = (
        cpu_profiles.runtime_profile(view.runtime_cpu).presented_identity
        if view is not None and view.runtime_cpu
        else ""
    )
    return {
        "board": hardware.board_map(
            direct=image_capability(view), cpu_compatible=identity),
        "catalog": _catalog(),
        "stops": events.catalogue(None if view is None else view.symbols),
        "taxonomy": vocabulary() | derive.enum_vocabulary(view),
        # Every soft timer by address, as the image names it: a trace record and a queue head carry only
        # the address.
        "timers": {} if view is None else {f"{address:#x}": label for address, label in view.timers.items()},
        "observations": observation_rates(view, manifest.asserted_names()),
        "limits": {
            "buckets": MAX_BUCKETS, "steps": MAX_STEPS, "repeats": MAX_REPEATS, "period": MAX_PERIOD,
            "restarts": derive.MAX_RESTARTS,
        },
        # Which build this is, by content. A report joining a run's
        # counts to an image's structure has to be able to refuse two
        # different images, and a path cannot tell them apart: a rebuild
        # writes the same one.
        "image": observe.image_id(elf) if elf is not None and elf.is_file() else "",
    }


def initial_topology() -> dict:
    """What a client sees before any target runs: the pickable world.

    The board map rides along, so the hardware picture is drawable
    before anything boots — it describes the machine, not the run.
    """
    return {
        "demo": None,
        "guests": [],
        **_world(image_answers(), cmake.default_image()),
    }


def _select_variant(demo_manifest: dict, name: str | None) -> dict:
    variants = manifest.manifest_variants(demo_manifest)
    if name is None:
        return variants[0]
    for variant in variants:
        if variant.get("name") == name:
            return variant
    raise SystemExit(f"[workbench] unknown variant '{name}'")


def run_guests(loaded: list[dict], configured: list[dict]) -> list[dict]:
    """The guests a run loads, placed by the configuration its image is built from. `name` is what the manifest calls
    one beyond its slot, "" where it says only that."""
    slots = {guest["load_pa"]: slot for slot, guest in enumerate(configured)}
    guests = []
    for guest in loaded:
        slot = slots.get(guest["load_addr"])
        if slot is None:
            raise SystemExit(f"[workbench] guest '{guest['name']}' loads where this image places no guest")
        window = configured[slot]
        guests.append({
            "slot": slot,
            "name": "" if guest["name"] == f"vm{slot}" else guest["name"],
            "vcpus": window["vcpus"],
            "pa": window["load_pa"],
            "ipa": window["entry"],
            "size": window["memory_size"],
            "uart": window["uart"],
        })
    return guests


def prepare(target: Target) -> Prepared:
    """Blocking: resolve the demo, build everything, describe the run."""
    name = manifest.resolve_demo(target.demo)
    _, demo_manifest = manifest.load_manifest(name)
    variant = _select_variant(demo_manifest, target.variant)
    scenario = artifacts.scenario_for(name, demo_manifest, variant)
    # After the build, so what the image can show is read from the image
    # this run will use rather than from whatever preceded it.
    elf = Path(scenario.elf) if scenario.elf else cmake.default_image()
    view = image_answers(elf)
    topology = {
        "demo": name,
        "variant": target.variant,
        "description": demo_manifest.get("description", ""),
        "guests": run_guests(
            demo_manifest.get("guests", []),
            board.configured_guests(manifest.variant_config(variant)),
        ),
        **_world(view, elf),
    }
    return Prepared(scenario, topology, view)


def _run_verify(scenario: expect.Scenario, stream, on_step, on_spawn, handlers=None) -> spawn.Run:
    """Blocking: one verification child, its console tee'd into `stream`."""
    return spawn.observe(
        scenario, stream=stream, on_step=on_step, on_spawn=on_spawn, handlers=handlers
    )


def _kill(child) -> None:
    try:
        child.terminate(force=True)
    except Exception:
        pass  # already gone


@dataclass(frozen=True)
class Deps:
    """Injection seam: tests swap the blocking edges, never the flow."""

    prepare: Callable[[Target], Prepared] = prepare
    launch: Callable[[tuple[str, ...]], spawn.LiveSession] = spawn.launch
    run_verify: Callable[..., spawn.Run] = _run_verify


class _LoopWriter:
    """File-like tee for OutputCapture: text written by the verification
    worker thread is marshalled onto the loop that owns the store."""

    def __init__(self, loop: asyncio.AbstractEventLoop, callback: Callable[[str], None]):
        self._loop = loop
        self._callback = callback

    def write(self, text: str) -> None:
        self._loop.call_soon_threadsafe(self._callback, text)

    def flush(self) -> None:
        return None


class Session:
    def __init__(
        self,
        store: StateStore,
        deps: Deps | None = None,
        surfaces: Surfaces | None = None,
    ):
        self._store = store
        self._deps = deps or Deps()
        self._lock = asyncio.Lock()
        self._assembler = anchors.LineAssembler()
        self._live: spawn.LiveSession | None = None
        self._verify_child = None
        self._fd: int | None = None
        self.state = SessionState()
        self.scenario: expect.Scenario | None = None
        self.surfaces = surfaces
        self.elf_path: Path | None = None
        # What the build resolved about this run's image.
        self.view: observe.View | None = None
        # The newest request about the machine. A select or a stop acts on what it finds after a wait only while it
        # is still this one.
        self._intent = object()
        # Set by the bridge: another machine stands where the last one did and nothing has read it yet, so what
        # was learned from the last one goes now.
        self.on_run_start: Callable[[], None] | None = None
        # Set by the bridge: hand back whatever holds the machine, before it is torn down.
        self.on_teardown: Callable[[], Awaitable[None]] | None = None
        # Set by the bridge: what to tell when a run's writer is gone.
        # Injected rather than imported so the session keeps knowing only
        # about the machine it owns, and its answer is discarded here.
        self.on_run_end: Callable[[int, bool], object] | None = None

    def enter_replay(self, said: dict) -> None:
        """Stand for a recorded run, by the last state it published."""
        self._become(SessionState.replaying(said))

    def regrade_paths(self, tracing: bool) -> None:
        """Republish the board's edges as graded for this run's image and `tracing`, if that changed them."""
        topology = self._store.topology
        board = topology.get("board")
        if not board:
            return
        regraded = paths.edges(
            board["cpus"],
            [block["id"] for block in board["blocks"]],
            image_capability(self.view, tracing),
        )
        if regraded == board["edges"]:
            return
        self._store.set_topology(topology | {"board": board | {"edges": regraded}})

    def adopt_command_ring(self, facts: dict) -> None:
        """Put this run's command offer on the topology, so a late reader learns the machine can be driven."""
        self._store.set_topology(self._store.topology | {"command": facts})

    def adopt_memory_map(self, captured: dict) -> None:
        """Put this run's page tables on the topology, so late joiners and recordings carry them."""
        self._store.set_topology(self._store.topology | {"memory": captured})

    def _end_run(self, run: int | None, producer_dead: bool) -> None:
        """Hand the end of a run's writer to `on_run_end`, then let go of the memory a dead one leaves.

        The finaliser owns idempotence, and reads that memory last.
        """
        if run is not None and self.on_run_end is not None:
            self.on_run_end(run, producer_dead)
        if producer_dead and self.surfaces is not None:
            self.surfaces.reset()

    def _become(self, state: SessionState) -> None:
        """The one place the session's state changes, said whole each time it does."""
        if state != self.state:
            self.state = state
            self._store.publish(Topic.SESSION, Kind.SNAPSHOT, state.as_dict())

    def _log_phase(self, phase: Phase, **said) -> None:
        self._store.publish(Topic.LIFE, Kind.EVENT, {"phase": phase.value, **said})

    def _enter(self, phase: Phase, **said) -> None:
        # The log first: a recorder opens the next run's file on it, and the state belongs in that file.
        self._log_phase(phase, **said)
        self._become(self.state.entered(phase, said.get("code")))

    def _launched(self, phase: Phase, demo: str) -> int:
        """Another machine stands where the last one did, whether a run or a verify launched it."""
        if self.on_run_start is not None:
            self.on_run_start()
        state = self.state.launched(phase)
        self._log_phase(phase, demo=demo, run_id=state.machine.run_id)
        self._become(state)
        return state.machine.run_id

    def require(self, act: Act) -> None:
        """Raise `Refused` unless the session can do this now."""
        if (reason := refusal(self.state, act)) is not None:
            raise Refused(reason)

    def begin_hold(self, act: Act, cmd: str) -> Hold:
        """Take the machine for one halt command, checked and taken in one step. Raises `Refused`."""
        self.require(act)
        hold = Hold(cmd)
        self._become(self.state.held(hold))
        return hold

    def end_hold(self, hold: Hold) -> None:
        """Let the machine go, unless it is already another command's or gone."""
        if self.state.machine.hold is hold:
            self._become(self.state.held(None))

    def rest(self, at: str | None) -> None:
        """The halt layer's word on the machine: stopped, on the event `at` names or on none, or running again."""
        self._become(self.state.resting(at))

    async def select(self, target: Target) -> int | None:
        """Replace the machine with `target`'s, unless a newer select or stop arrives before it launches.

        Returns the run it launched, or None.
        """
        mine = self._intent = object()
        async with self._lock:
            await self._stop_locked()  # whatever came since wants this machine gone too
            if self._intent is not mine:
                return None
            self._enter(Phase.BUILDING, demo=target.demo)
            loop = asyncio.get_running_loop()
            try:
                prepared = await loop.run_in_executor(None, self._deps.prepare, target)
            except (Exception, SystemExit) as error:
                self._enter(Phase.FAILED, error=str(error))
                return None
            if self._intent is not mine:
                self._enter(Phase.IDLE)
                return None
            self.scenario = prepared.scenario
            self._store.set_topology(prepared.topology)
            if target.verify:
                await self._verify_locked(target, prepared)
                return None
            command = list(prepared.scenario.command)
            if self.surfaces is not None:
                self.surfaces.reset()
                command = board.attach_workbench(
                    command,
                    shm_path=self.surfaces.shm_path,
                    gdb_path=self.surfaces.gdb_path,
                )
            self.elf_path = Path(prepared.scenario.elf) if prepared.scenario.elf else None
            # Set before the machine starts, so the observer stands by for
            # the first instruction instead of arriving seconds into the
            # boot it was meant to watch.
            self.view = prepared.view
            try:
                self._live = self._deps.launch(tuple(command))
            except (Exception, SystemExit) as error:
                self._enter(Phase.FAILED, error=str(error))
                return None
            self._assembler = anchors.LineAssembler()
            self._fd = self._live.fileno()
            loop.add_reader(self._fd, self._on_readable)
            return self._launched(Phase.RUNNING, target.demo)

    async def _verify_locked(self, target: Target, prepared: Prepared) -> None:
        """Run the demo's verification scenario in its own child.

        `observe` always terminates its child, so a verify run never
        shares the interactive pty; its console text still flows through
        the same assembler and anchor pipeline.
        """
        self._launched(Phase.VERIFYING, target.demo)
        loop = asyncio.get_running_loop()
        self._assembler = anchors.LineAssembler()
        writer = _LoopWriter(loop, self._ingest_text)
        total = len(prepared.scenario.steps)

        def on_step(step: expect.StepResult) -> None:
            loop.call_soon_threadsafe(self._publish_step, step, total)

        def on_spawn(child) -> None:
            # The worker owns this child and holds the session lock for
            # the whole scenario; publishing the handle is what lets
            # stop() reach in and end the run early.
            loop.call_soon_threadsafe(setattr, self, "_verify_child", child)

        # A verify run whose steps read the machine needs the machine to
        # be readable, and the bridge's own loops rest while it runs — so
        # the scenario's reader is the only one, and what it reads is
        # published here so the panels show the values that were judged.
        scenario, machine = prepared.scenario, None
        if expect.needs_observation(scenario.steps) and self.surfaces is not None:
            self.surfaces.reset()
            try:
                scenario, machine = verify.observable(
                    scenario, self.surfaces, scope="workbench",
                    on_reading=lambda topic, value: loop.call_soon_threadsafe(
                        self._publish_reading, topic, value
                    ),
                )
            except SystemExit as error:
                self._enter(Phase.FAILED, error=str(error))
                return

        try:
            run = await loop.run_in_executor(
                None, self._deps.run_verify, scenario, writer, on_step, on_spawn,
                None if machine is None else steps.handlers_for(machine),
            )
        except (Exception, SystemExit) as error:
            self._verify_child = None
            self._enter(Phase.FAILED, error=str(error))
            return
        finally:
            if machine is not None:
                machine.close()
        # Deliberately not a finally: on cancellation the worker thread
        # is still inside the scenario, and the handle is the only way
        # stop() can end it before the timeout.
        self._verify_child = None
        # Yield once: a fast child may finish before the await, and awaiting a done
        # future never yields, so queued progress frames would land after the outcome.
        await asyncio.sleep(0)
        for raw in self._assembler.flush():
            self._ingest(raw)
        result = run.result
        if result.termination_succeeded and self.surfaces is not None:
            self.surfaces.reset()
        data = {
            "carried": len(result.results),
            "total": total,
        }
        if not result.ok:
            data["failure"] = result.failure.value if result.failure else "unknown"
            if result.step_kind:
                data["step"] = result.step
        outcome = LifeEvent.VERIFY_PASS if result.ok else LifeEvent.VERIFY_FAIL
        self._store.announce(outcome, data, src=Src.SERIAL)
        self._enter(Phase.EXITED, code=0 if result.ok else 1)

    def _publish_reading(self, topic: str, value: object) -> None:
        """Publish a value a verify step read on its own topic, exactly as the poller would."""
        self._store.publish(topic, Kind.SNAPSHOT, {"values": value}, src=Src.SNAP)

    def _publish_step(self, step: expect.StepResult, total: int) -> None:
        # The step's kind and subject travel, not a bare pattern:
        # a reader that assumes one kind cannot describe the others, and
        # the screen is the place that assumption becomes a blank label.
        self._store.publish(
            Topic.VERIFY,
            Kind.EVENT,
            {
                "index": step.index,
                "total": total,
                "kind": step.kind,
                "subject": step.subject,
                "elapsed": step.elapsed_seconds,
            },
            src=Src.SERIAL,
        )

    def _ingest_text(self, text: str) -> None:
        for raw in self._assembler.feed(text.encode("utf-8")):
            self._ingest(raw)

    async def stop(self) -> bool:
        """Stop the machine, unless a newer select took it over, and say whether it is confirmed gone.

        The answer matters downstream: a reader can only drain a ring up
        to a fixed head, and the heads stop moving when the writer does.
        """
        mine = self._intent = object()
        child, self._verify_child = self._verify_child, None
        if child is not None:
            # A verify run holds the lock for its whole scenario; ending
            # the child is what makes the worker — and the lock — come
            # back now instead of at the scenario timeout.
            await asyncio.get_running_loop().run_in_executor(None, _kill, child)
        async with self._lock:
            if self._intent is not mine:
                return self._live is None
            dead = await self._stop_locked()
            # A verify run holds the lock to its end and publishes its
            # own outcome, so the stop's IDLE has to be said here or the
            # last phase a reader sees is that outcome.
            if self.state.phase is not Phase.IDLE:
                self._enter(Phase.IDLE)
            return dead

    async def _stop_locked(self) -> bool:
        if self.on_teardown is not None:
            # A run that ends while the H layer holds its stop leaves QEMU frozen mid-exit, and one that exited
            # by itself leaves the H layer on a stub that is gone.
            await self.on_teardown()
        if self._live is None:
            return True  # nothing running: no writer to outlive the reader
        run = self.state.machine.run_id
        self._detach_reader()
        live, self._live = self._live, None
        # terminate() blocks on the child's demise; keep the loop alive.
        dead = await asyncio.get_running_loop().run_in_executor(None, live.terminate)
        self._end_run(run, dead)
        if not dead:
            # A child that survived SIGKILL keeps its RAM backend pinned
            # in tmpfs; say so instead of pretending the slate is clean.
            target = self._store.topology.get("demo") or "current machine"
            self._store.announce(LifeEvent.STOP_FAILED, {"target": target})
        self._enter(Phase.IDLE)
        return dead

    def send_bytes(self, data: bytes) -> None:
        """Forward console input. Raises `Refused` when the child is gone, which the phase may not say yet."""
        if self._live is None:
            raise Refused("the machine is being stopped")
        try:
            self._live.write(data)
        except OSError as error:
            raise Refused(f"console write failed: {error}") from error

    def _detach_reader(self) -> None:
        # Always before terminate(): a reader on a dead fd spins the loop.
        if self._fd is not None:
            asyncio.get_running_loop().remove_reader(self._fd)
            self._fd = None

    def _on_readable(self) -> None:
        if self._live is None:
            return
        chunk = self._live.read_available()
        if chunk is None:
            self._detach_reader()
            live, self._live = self._live, None
            for raw in self._assembler.flush():
                self._ingest(raw)
            code = live.poll_exit()
            if code is None:
                # A pty error with the child still alive: reap it off
                # the loop instead of leaving it to the GC finalizer,
                # which sleeps inside this reader callback.
                future = asyncio.get_running_loop().run_in_executor(None, live.terminate)
                future.add_done_callback(lambda done: done.exception())
            # A reaped exit code is the confirmation; a pty error with the
            # child still alive is not, and the run seals as incomplete.
            self._end_run(self.state.machine.run_id, code is not None)
            self._enter(Phase.EXITED, code=code)
            return
        for raw in self._assembler.feed(chunk):
            self._ingest(raw)

    def _ingest(self, raw: str) -> None:
        line = anchors.split(raw)
        self._store.publish(
            Topic.CONSOLE,
            Kind.EVENT,
            {"vm": line.vm, "text": line.text},
            src=Src.SERIAL,
        )
        for anchor in anchors.classify(line):
            self._store.publish(
                Topic.EV,
                Kind.EVENT,
                {
                    "badge": anchor.badge.value,
                    "severity": anchor.severity.value,
                    "message": anchor.message,
                    "fields": anchor.fields,
                },
                src=Src.SERIAL,
            )
        outcome = anchors.lifecycle(line)
        if outcome is not None:
            event, data = outcome
            self._store.announce(event, data, src=Src.SERIAL)
            self._become(self.state.heard(event, data))
