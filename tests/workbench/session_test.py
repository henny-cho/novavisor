"""Session lifecycle and socket-edge behaviour of the workbench bridge."""

from __future__ import annotations

import asyncio
import contextlib
import errno
import importlib.util
import io
import json
import os
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from pathlib import Path
from unittest import mock

from novakit.core import board
from novakit.image import observe
from novakit.machine import (
    commands,
    derive,
    events,
    halt,
    hardware,
    observations,
    paths,
    snapshot,
    trace,
)
from novakit.machine.observations import Obs
from novakit.machine.regions import NotYet, Refused
from novakit.services import expect, manifest, spawn, surfaces
from novakit.services.surfaces import Surfaces
from novakit.services.workbench import inspector, recording, server
from novakit.services.workbench import session as session_module
from novakit.services.workbench.protocol import (
    MAX_BUCKETS,
    MAX_PERIOD,
    MAX_REPEATS,
    MAX_STEPS,
    Asker,
    Clock,
    Envelopes,
    Kind,
    Topic,
)
from novakit.services.workbench.server import Bridge
from novakit.services.workbench.session import (
    Deps,
    Phase,
    Prepared,
    Session,
    Target,
    _catalog,
    run_guests,
)
from novakit.services.workbench.state import SessionState
from novakit.services.workbench.store import StateStore
from novakit.services.workbench.trace_drain import (
    TRACE_DRAIN_FLOOR,
    TRACE_TURN_SECONDS,
)

# The T-layer fixture, and the board numbers it is placed at.
from tests.machine.trace_test import RAM_BASE, REGION_SIZE, TRACE_PA, Region
from tests.support import bridge as support
from tests.support import run_dirs
from tests.support.regions import trace_region


class FakeLive:
    """A LiveSession stand-in over a socketpair.

    A real fd, so the event loop's add_reader path is genuinely
    exercised: the test writes firmware output into `peer` and reads
    console input back from it.
    """

    def __init__(self):
        self.sock, self.peer = socket.socketpair()
        self.peer.settimeout(2)
        self.exit_code = 0
        self.terminated = False

    def fileno(self) -> int:
        return self.sock.fileno()

    def read_available(self, size: int = 65536) -> bytes | None:
        try:
            data = self.sock.recv(size)
        except OSError:
            return None
        return data or None

    def write(self, data: bytes) -> None:
        self.sock.sendall(data)

    def poll_exit(self) -> int | None:
        self.sock.close()  # asked once the reader has seen the end
        return self.exit_code

    def terminate(self) -> bool:
        self.terminated = True
        self.sock.close()
        self.peer.close()
        return True


def scenario() -> expect.Scenario:
    return expect.Scenario(
        label="demo",
        phase=1,
        command=("qemu-system-aarch64", "-machine", "virt", "-m", "16", "-kernel", "novavisor.elf"),
        timeout_seconds=5,
        steps=(),
    )


def deps_for(live: FakeLive) -> Deps:
    return Deps(
        prepare=lambda target, _into: Prepared(scenario(), {"demo": target.demo}),
        launch=lambda _command: live,
    )


def store() -> StateStore:
    return StateStore(Envelopes(Clock()))


class Draining(unittest.IsolatedAsyncioTestCase):
    """Waiting on a store until it has published what a test is after.

    Nothing below drives a clock, so every wait here is on real work
    landing: the point is to fail with the frames that did arrive rather
    than on a sleep somebody tuned.
    """

    async def drain_until(self, state, predicate, timeout: float = 2.0) -> list[dict]:
        frames: list[dict] = []
        deadline = asyncio.get_running_loop().time() + timeout
        while asyncio.get_running_loop().time() < deadline:
            frames.extend(state.drain())
            if predicate(frames):
                return frames
            await asyncio.sleep(0.01)
        self.fail(f"condition not met; frames={frames}")


class SessionTest(Draining):
    async def test_select_publishes_building_topo_running(self):
        live = FakeLive()
        self.addCleanup(live.terminate)
        state = store()
        session = Session(state, deps_for(live))

        await session.select(Target(demo="10_console_mux"))

        frames = state.drain()
        milestones = [
            (frame["topic"], frame["data"].get("phase"))
            for frame in frames
            if frame["topic"] in ("life", "topo")
        ]
        self.assertEqual(
            milestones,
            [("life", "building"), ("topo", None), ("life", "running")],
        )

    async def test_firmware_output_becomes_console_and_event_frames(self):
        live = FakeLive()
        self.addCleanup(live.terminate)
        state = store()
        session = Session(state, deps_for(live))
        await session.select(Target(demo="10_console_mux"))
        state.drain()

        live.peer.sendall(b"[vm0] echo: ping\n[smp] core 1 online\n")

        frames = await self.drain_until(
            state, lambda seen: sum(frame["topic"] == "console" for frame in seen) >= 2
        )
        console = [frame for frame in frames if frame["topic"] == "console"]
        self.assertEqual(console[0]["data"], {"vm": 0, "text": "echo: ping"})
        self.assertEqual(console[0]["src"], "serial")
        events = [frame for frame in frames if frame["topic"] == "ev"]
        self.assertEqual(events[0]["data"]["badge"], "SMP")
        self.assertEqual(events[0]["data"]["fields"], {"core": "1"})

    async def test_console_input_reaches_the_child_byte_exact(self):
        live = FakeLive()
        self.addCleanup(live.terminate)
        session = Session(store(), deps_for(live))
        await session.select(Target(demo="10_console_mux"))

        session.send_bytes(b"ping\n")
        session.send_bytes(b"\x14")  # the Ctrl-T contract

        received = b""
        while len(received) < 6:
            received += live.peer.recv(16)
        self.assertEqual(received, b"ping\n\x14")

    async def test_input_with_no_child_to_take_it_is_refused(self):
        session = Session(store())
        with self.assertRaises(Refused):
            session.send_bytes(b"x")

    async def test_child_eof_publishes_the_exit_code(self):
        live = FakeLive()
        self.addCleanup(live.terminate)
        state = store()
        session = Session(state, deps_for(live))
        await session.select(Target(demo="10_console_mux"))
        state.drain()
        live.exit_code = 7

        live.peer.close()

        frames = await self.drain_until(
            state,
            lambda seen: any(frame["data"].get("phase") == "exited" for frame in seen),
        )
        exited = [frame for frame in frames if frame["data"].get("phase") == "exited"]
        self.assertEqual(exited[0]["data"], {"phase": "exited", "code": 7})

    async def test_prepare_failure_is_published_not_raised(self):
        def prepare(_target: Target, _into) -> Prepared:
            raise SystemExit("no such demo")

        state = store()
        session = Session(state, Deps(prepare=prepare, launch=lambda _command: FakeLive()))

        await session.select(Target(demo="nope"))

        phases = [frame["data"].get("phase") for frame in state.drain()]
        self.assertIn("failed", phases)

    async def test_surfaces_attach_observation_args_to_the_launch(self):
        board_scenario = expect.Scenario(
            label="demo",
            phase=1,
            command=("qemu-system-aarch64", "-machine", "virt", "-m", "1024"),
            timeout_seconds=5,
            steps=(),
        )
        live = FakeLive()
        self.addCleanup(live.terminate)
        launched: list[tuple[str, ...]] = []

        def launch(command):
            launched.append(command)
            return live

        with tempfile.TemporaryDirectory() as directory:
            surfaces = Surfaces(Path(directory))
            deps = Deps(
                prepare=lambda target, _into: Prepared(board_scenario, {"demo": target.demo}),
                launch=launch,
            )
            session = Session(store(), deps, surfaces)

            await session.select(Target(demo="10_console_mux"))

            joined = " ".join(launched[0])
            self.assertIn("memory-backend-file,id=wbram,size=1024M", joined)
            self.assertIn(str(surfaces.shm_path), joined)
            self.assertIn("virt,memory-backend=wbram", joined)

    async def test_the_run_takes_its_image_from_the_scenario(self):
        """Not from the command line it just built: that would be a
        second answer to a question the builder already answered."""
        live = FakeLive()
        self.addCleanup(live.terminate)
        carried = expect.Scenario(
            label="demo",
            phase=1,
            command=("qemu-system-aarch64", "-kernel", "/elsewhere/other.elf"),
            timeout_seconds=5,
            steps=(),
            elf=Path("/built/here/novavisor.elf"),
        )
        deps = Deps(
            prepare=lambda target, _into: Prepared(carried, {"demo": target.demo}),
            launch=lambda _command: live,
        )
        session = Session(store(), deps)

        await session.select(Target(demo="10_console_mux"))

        self.assertEqual(session.elf_path, Path("/built/here/novavisor.elf"))

    async def test_without_surfaces_the_command_is_untouched(self):
        live = FakeLive()
        self.addCleanup(live.terminate)
        launched: list[tuple[str, ...]] = []
        deps = Deps(
            prepare=lambda target, _into: Prepared(scenario(), {"demo": target.demo}),
            launch=lambda command: (launched.append(command), live)[1],
        )

        await Session(store(), deps).select(Target(demo="10_console_mux"))

        self.assertEqual(launched[0], scenario().command)

    async def test_console_write_failure_is_reported_not_raised(self):
        class BrokenPipe(FakeLive):
            def write(self, _data: bytes) -> None:
                raise OSError("pty gone")

        live = BrokenPipe()
        self.addCleanup(live.terminate)
        session = Session(store(), deps_for(live))
        await session.select(Target(demo="10_console_mux"))

        with self.assertRaisesRegex(Refused, "console write failed"):
            session.send_bytes(b"ping\n")

    async def test_stop_reports_a_child_that_survived(self):
        class Immortal(FakeLive):
            def terminate(self) -> bool:
                self.terminated = True
                return False

        live = Immortal()
        # The override is a child that refuses to die, so the socketpair
        # it holds is released by the base implementation at cleanup.
        self.addCleanup(FakeLive.terminate, live)
        state = store()
        session = Session(state, deps_for(live))
        await session.select(Target(demo="10_console_mux"))
        state.drain()

        await session.stop()

        frames = state.drain()
        phases = named(f["data"] for f in frames if f["topic"] == "life")
        self.assertEqual(phases, ["stop-failed", "idle"])
        self.assertEqual(frames[0]["data"]["target"], "10_console_mux")

    async def test_select_replaces_the_previous_child(self):
        first, second = FakeLive(), FakeLive()
        self.addCleanup(second.terminate)
        lives = iter((first, second))
        state = store()
        session = Session(
            state,
            Deps(
                prepare=lambda target, _into: Prepared(scenario(), {"demo": target.demo}),
                launch=lambda _command: next(lives),
            ),
        )

        await session.select(Target(demo="10_console_mux"))
        await session.select(Target(demo="18_mixed"))

        self.assertTrue(first.terminated)
        self.assertFalse(second.terminated)


class VerifyStreamTest(unittest.IsolatedAsyncioTestCase):
    @staticmethod
    def verify_scenario() -> expect.Scenario:
        return expect.Scenario(
            label="demo",
            phase=1,
            command=("qemu-system-aarch64",),
            timeout_seconds=5,
            steps=({"pattern": "a"}, {"pattern": "b"}, {"pattern": "c"}),
        )

    def deps_with(self, run_verify) -> Deps:
        return Deps(
            prepare=lambda target, _into: Prepared(self.verify_scenario(), {"demo": target.demo}),
            launch=lambda _command: FakeLive(),
            run_verify=run_verify,
        )

    async def test_verify_streams_progress_console_and_outcome(self):
        # expect.observe_output numbers steps from 1.
        carried = tuple(
            expect.StepResult(index, "pattern", f"p{index}", float(index), 0.5, 4.0)
            for index in range(1, 4)
        )

        def run_verify(_scenario, stream, on_step, _on_spawn, _handlers=None) -> spawn.Run:
            stream.write("[vm0] echo: ping\n[smp] ")
            stream.write("core 1 online\n")
            for step in carried:
                on_step(step)
            return spawn.Run(
                expect.VerificationResult(results=carried),
                spawn.OutputCapture(None),
            )

        state = store()
        session = Session(state, self.deps_with(run_verify))

        await session.select(Target(demo="10_console_mux", verify=True))

        frames = state.drain()
        phases = named(frame["data"] for frame in frames if frame["topic"] == "life")
        self.assertEqual(
            phases,
            ["building", "verifying", "verify-pass", "exited"],
        )
        progress = [frame["data"] for frame in frames if frame["topic"] == "verify"]
        self.assertEqual(len(progress), 3)
        self.assertEqual(
            progress[0],
            {"index": 1, "total": 3, "kind": "pattern", "subject": "p1", "elapsed": 1.0},
        )
        console = [frame["data"] for frame in frames if frame["topic"] == "console"]
        self.assertEqual(console[0], {"vm": 0, "text": "echo: ping"})
        events = [frame["data"] for frame in frames if frame["topic"] == "ev"]
        self.assertEqual(events[0]["badge"], "SMP")
        exited = [frame["data"] for frame in frames if frame["data"].get("phase") == "exited"]
        self.assertEqual(exited[0]["code"], 0)

    async def test_a_verify_run_is_another_machine_and_a_joiner_is_told_only_of_it(self):
        def run_verify(_scenario, stream, _on_step, _on_spawn, _handlers=None) -> spawn.Run:
            stream.write("[vm0] judged\n")
            return spawn.Run(expect.VerificationResult(), spawn.OutputCapture(None))

        bridge = Bridge(ui_root=support.NOWHERE, deps=self.deps_with(run_verify))
        support.stand_running(bridge, 4)
        bridge.store.publish(Topic.CONSOLE, Kind.EVENT, {"vm": 0, "text": "the run before"})
        await bridge.session.select(Target(demo="10_console_mux", verify=True))

        opening, *told = bridge._connect_payload()
        self.assertEqual(opening["data"]["session"]["run_id"], 5)
        self.assertEqual(told[0]["data"], {"phase": "verifying", "demo": "10_console_mux", "run_id": 5})
        self.assertEqual([f["data"]["text"] for f in told if f["topic"] == "console"], ["judged"])

    async def test_verify_failure_reports_kind_and_step(self):
        def run_verify(_scenario, _stream, _on_step, _on_spawn, _handlers=None) -> spawn.Run:
            return spawn.Run(
                expect.VerificationResult(
                    failure=expect.FailureKind.TIMEOUT,
                    step_kind="pattern",
                    step_subject="echo: ping",
                ),
                spawn.OutputCapture(None),
            )

        state = store()
        session = Session(state, self.deps_with(run_verify))

        await session.select(Target(demo="10_console_mux", verify=True))

        frames = state.drain()
        outcome = [
            frame["data"] for frame in frames if frame["data"].get("event") == "verify-fail"
        ]
        self.assertEqual(
            outcome[0],
            {
                "event": "verify-fail",
                "carried": 0,
                "total": 3,
                "failure": "timeout",
                "step": "/echo: ping/",
            },
        )
        exited = [frame["data"] for frame in frames if frame["data"].get("phase") == "exited"]
        self.assertEqual(exited[0]["code"], 1)


class VerifyInterruptTest(unittest.IsolatedAsyncioTestCase):
    async def test_stop_ends_an_active_verify_run(self):
        """stop() must reach the verify child even though the worker
        holds the session lock for the whole scenario."""
        import threading

        killed = threading.Event()

        class Child:
            def terminate(self, force: bool = False) -> bool:
                del force
                killed.set()
                return True

        def run_verify(_scenario, _stream, _on_step, on_spawn, _handlers=None) -> spawn.Run:
            on_spawn(Child())
            if not killed.wait(timeout=5):
                raise AssertionError("verify child was never terminated")
            return spawn.Run(
                expect.VerificationResult(failure=expect.FailureKind.EOF),
                spawn.OutputCapture(None),
            )

        state = store()
        session = Session(
            state,
            Deps(
                prepare=lambda target, _into: Prepared(
                    expect.Scenario(
                        label="demo",
                        phase=1,
                        command=("qemu-system-aarch64",),
                        timeout_seconds=5,
                        steps=({"pattern": "a"},),
                    ),
                    {"demo": target.demo},
                ),
                launch=lambda _command: FakeLive(),
                run_verify=run_verify,
            ),
        )
        session.on_run_end = sealed = mock.Mock()

        select = asyncio.create_task(session.select(Target(demo="10", verify=True)))
        deadline = asyncio.get_running_loop().time() + 2
        while session._verify_child is None:
            self.assertLess(asyncio.get_running_loop().time(), deadline, "spawn never surfaced")
            await asyncio.sleep(0.01)

        await session.stop()
        await select

        self.assertTrue(killed.is_set())
        sealed.assert_called_once_with(1, True)
        phases = named(f["data"] for f in state.drain() if f["topic"] == "life")
        self.assertIn("verify-fail", phases)
        self.assertIn("exited", phases)
        # The stop has the last word. The verify run publishes its own
        # outcome while still holding the lock, so a reader that took
        # that as final would keep offering to stop a session that ended.
        self.assertEqual(phases[-1], "idle")


class HeldSurfacesTest(unittest.TestCase):
    """A run is there for as long as its opener lives, whatever files it has made so far."""

    LONG_AGO = (0, 0)

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.shm = Path(directory.name)
        self.enterContext(run_dirs.under(self.shm))

    def abandoned(self, *names: str) -> Surfaces:
        run = Surfaces(Path(tempfile.mkdtemp(prefix="nova-wb-", dir=self.shm)))
        for name in names:
            (run.directory / name).touch()
        return run

    def test_a_sweep_takes_only_what_nobody_holds(self):
        with surfaces.open_surfaces(driven=True) as waiting, surfaces.open_surfaces(driven=False) as finished:
            finished.shm_path.touch()
            killed, killed_idle = self.abandoned("guest-ram", "port"), self.abandoned("port")
            for run in (waiting, finished, killed, killed_idle):
                os.utime(run.directory, self.LONG_AGO)
            starting = self.abandoned()

            surfaces.sweep_stale_surfaces(self.shm)

            left = set(self.shm.iterdir())
            self.assertEqual(left, {run.directory for run in (waiting, finished, starting)})

    def test_a_killed_opener_is_no_longer_found(self):
        script = (
            "import pathlib, sys, time\n"
            "from novakit.services import surfaces\n"
            "surfaces._SHM = pathlib.Path(sys.argv[1])\n"
            "with surfaces.open_surfaces(driven=False) as run:\n"
            "    run.port_path.write_text('8790'); run.shm_path.touch()\n"
            "    print('open', flush=True); time.sleep(60)\n"
        )
        opener = subprocess.Popen(
            [sys.executable, "-c", script, str(self.shm)], stdout=subprocess.PIPE, text=True,
        )
        with opener:
            self.assertEqual(opener.stdout.readline(), "open\n")
            found = surfaces.to_read(), surfaces.to_drive()
            opener.kill()
        (left,) = map(Surfaces, self.shm.iterdir())
        self.assertEqual(found, (left, left))
        self.assertTrue(left.port_path.exists(), "nobody was there to clean up")
        self.assertEqual((surfaces.to_read(), surfaces.to_drive()), (None, None))
        surfaces.sweep_stale_surfaces(self.shm, min_age_seconds=0)
        self.assertFalse(left.directory.exists())

    def test_a_directory_that_cannot_be_asked_about_is_left_alone(self):
        run = self.abandoned("guest-ram")
        with mock.patch.object(surfaces.fcntl, "flock", side_effect=OSError(errno.ENOLCK, "no locks")):
            surfaces.sweep_stale_surfaces(self.shm, min_age_seconds=0)
        self.assertTrue(run.directory.exists())

    def test_the_run_found_is_the_one_that_changed_last(self):
        with surfaces.open_surfaces(driven=False) as newer, surfaces.open_surfaces(driven=False) as older:
            for age, run in enumerate((newer, older)):
                run.shm_path.touch()
                os.utime(run.directory, (1000 - age, 1000 - age))
            self.assertEqual((surfaces.to_read(), surfaces.to_drive()), (newer, newer))

    def test_everything_a_run_put_there_goes_with_it(self):
        with surfaces.open_surfaces(driven=True) as run:
            run.shm_path.touch()
            run.port_path.write_text("8790")
        self.assertFalse(run.directory.exists())


class EndedRunTest(unittest.TestCase):
    """The RAM file stands for a machine: a terminal finds one by it."""

    def ended(self, producer_dead: bool) -> tuple[bool, bool]:
        """Whether the memory was there to be drained, and whether it is after."""
        run = Surfaces(Path(self.enterContext(tempfile.TemporaryDirectory())))
        run.shm_path.touch()
        session = Session(store(), Deps(prepare=None, launch=None))
        session.surfaces = run
        seen = []
        session.on_run_end = lambda _run, _dead: seen.append(run.shm_path.exists())
        session._end_run(1, producer_dead)
        return seen[0], run.shm_path.exists()

    def test_a_dead_machines_memory_goes_once_it_was_read(self):
        self.assertEqual(self.ended(True), (True, False))

    def test_one_that_may_still_run_keeps_its_own(self):
        self.assertEqual(self.ended(False), (True, True))


class PreparedRunTest(unittest.IsolatedAsyncioTestCase):
    """What stands in a run's directory while the next one is made ready, and what becomes of a target that cannot be."""

    def setUp(self):
        self.run = Surfaces(Path(self.enterContext(tempfile.TemporaryDirectory())))

    @staticmethod
    def prepared() -> Prepared:
        command = ("qemu", "-machine", "virt", "-m", "1")
        return Prepared(expect.Scenario(label="d", phase=0, command=command, timeout_seconds=5, steps=()), {})

    async def test_an_image_never_stands_beside_the_last_machines_memory(self):
        seen = []

        def prepare(_target, into) -> Prepared:
            seen.append((into, self.run.shm_path.exists()))
            raise RuntimeError("that is all this wants")

        self.run.shm_path.touch()
        await Session(store(), Deps(prepare=prepare, launch=None), self.run).select(Target(demo="d"))
        self.assertEqual(seen, [(self.run.image_path, False)])

    async def test_a_host_without_the_room_fails_the_target_and_not_the_bridge(self):
        for verify in (False, True):
            with (
                self.subTest(verify=verify),
                mock.patch.object(board.shutil, "disk_usage", return_value=mock.Mock(free=0)),
            ):
                state = store()
                deps = Deps(prepare=lambda _target, _into: self.prepared(), launch=None, run_verify=None)
                session = Session(state, deps, self.run)
                await session.select(Target(demo="d", verify=verify))
                self.assertIs(session.state.phase, Phase.FAILED)
                self.assertIn("MiB free", str(state.drain()))

    async def test_a_bridge_closes_after_what_it_was_preparing(self):
        """Or the build would go on under a run whose directory is gone."""
        bridge = support.bridge(surfaces=self.run)
        building, built, seen = threading.Event(), threading.Event(), []

        def prepare(_target, _into) -> Prepared:
            building.set()
            built.wait(5)
            seen.append("built")
            return self.prepared()

        bridge.session._deps = Deps(prepare=prepare, launch=lambda _command: seen.append("launched"))
        bridge.spawn(bridge.session.select(Target(demo="d")))
        await asyncio.to_thread(building.wait, 5)
        closing = asyncio.create_task(bridge.close())
        await asyncio.sleep(0.05)
        self.assertFalse(closing.done())
        built.set()
        await asyncio.wait_for(closing, 5)
        self.assertEqual((seen, bridge.session.state.phase), (["built"], Phase.IDLE))


class CatalogTest(unittest.TestCase):
    """What the picker may offer, read from the manifests themselves."""

    def entry(self, demo_id):
        (found,) = [item for item in _catalog() if item["id"] == demo_id]
        return found

    def test_a_demos_named_variants_are_offered(self):
        self.assertEqual(self.entry("12")["variants"], ["heartbeat", "dma"])

    def test_a_demo_without_variants_offers_none(self):
        # The synthetic variant behind a plain manifest has no name, so
        # there is nothing to pick between and the picker stays hidden.
        self.assertEqual(self.entry("02")["variants"], [])


class InitialTopologyTest(unittest.TestCase):
    def setUp(self):
        # None of it is the image's to answer, and reading one takes seconds.
        self.enterContext(mock.patch.object(session_module, "image_answers", return_value=None))

    def test_lists_the_pickable_world(self):
        from novakit.services.workbench.session import initial_topology

        topology = initial_topology()

        self.assertIsNone(topology["demo"])
        names = [entry["name"] for entry in topology["catalog"]]
        self.assertIn("10_console_mux", names)
        self.assertIn("badges", topology["taxonomy"])
        # Every classified event carries its own severity, so the
        # enumerated list beside them answered nothing.
        self.assertNotIn("severities", topology["taxonomy"])

    def test_publishes_the_bounds_a_request_is_clamped_to(self):
        """The window width and the step count are the reader's to choose,
        so the ceilings ride the wire. A client carrying its own copy asks
        for what the bridge would then cut without saying so."""
        from novakit.services.workbench.session import initial_topology

        self.assertEqual(
            initial_topology()["limits"],
            {"buckets": MAX_BUCKETS, "steps": MAX_STEPS, "repeats": MAX_REPEATS, "period": MAX_PERIOD,
             "restarts": derive.MAX_RESTARTS},
        )


class RunGuestsTest(unittest.TestCase):
    """The manifest names the guests; the configuration the image is built from places them."""

    def test_a_guest_takes_its_slot_and_its_shape_from_the_configuration(self):
        configured = [
            {"name": "vm0", "load_pa": 0x1000, "memory_size": 0x100, "vcpus": 2, "uart": "none"},
            {"name": "vm1", "load_pa": 0x2000, "memory_size": 0x200, "vcpus": 1, "uart": "vuart"},
        ]
        (guest,) = run_guests({"vm1": "pong.bin"}, configured)
        self.assertEqual(guest, {"slot": 1, "name": "pong", "vcpus": 1, "pa": 0x2000, "ipa": 0x5000_0000,
                                 "size": 0x200, "uart": "vuart"})

    def test_a_guest_the_configuration_names_goes_by_that_name(self):
        configured = [{"name": "linux", "load_pa": 0x1000, "memory_size": 0x100, "vcpus": 1, "uart": "vuart"}]
        self.assertEqual(run_guests({"linux": "Image"}, configured)[0]["name"], "linux")

    def test_every_shipped_variant_configures_the_guests_it_loads(self):
        for name, demo in manifest.iter_demos():
            for variant in manifest.manifest_variants(demo):
                with self.subTest(demo=name, variant=variant.get("name")):
                    configured = board.configured_guests(manifest.variant_config(variant))
                    self.assertLessEqual(demo["guests"].keys(), {guest["name"] for guest in configured})


class PollLoopTest(Draining):
    """The S-layer loop against scripted providers: faults and restarts
    must end one run's polling, never the loop."""

    def bridge_with_run(self, directory: Path):
        return support.running(directory, shm=b"ram", view=_image())

    async def test_provider_fault_ends_the_run_not_the_loop(self):
        from unittest import mock

        class GoodProvider:
            def __init__(self):
                self.closed = False
                # No image behind it, so no page tables to publish, no
                # publisher behind it, so no firmware clock to quote, and
                # one topic to poll — the one the drains below wait for.
                self.regimes: dict = {}
                self.observations = (Obs("sched.cpu", "nova::vcpu::g_sched"),)

            def read(self, _obs, *, live=True, since=None):
                del live, since
                return snapshot.Reading({"n": 1})

            def close(self):
                self.closed = True

        state = {"fail": True}

        def factory(_elf, _shm, _base, _view=None):
            if state["fail"]:
                raise RuntimeError("boom")
            return GoodProvider()

        with tempfile.TemporaryDirectory() as name:
            bridge = self.bridge_with_run(Path(name))
            with mock.patch.object(snapshot, "open_provider", factory):
                poll = asyncio.create_task(bridge._poller_service.loop())
                try:
                    await self.drain_until(
                        bridge.store,
                        lambda seen: any(
                            frame["data"].get("event") == "snapshot-unavailable"
                            for frame in seen
                        ),
                    )
                    # The fault ended run 1's S layer; run 2 must poll again.
                    state["fail"] = False
                    support.relaunch(bridge)
                    await self.drain_until(
                        bridge.store,
                        lambda seen: any(frame["topic"] == "sched.cpu" for frame in seen),
                    )
                finally:
                    poll.cancel()


class _Symbols:
    """A symbol table carrying exactly the names it was handed."""

    def __init__(self, names):
        self._names = set(names)

    def has(self, name: str) -> bool:
        return name in self._names

    has_function = has


def _image(*names: str) -> observe.View:
    return observe.View(resolved={}, symbols=_Symbols(names), runtime_cpu="a57")


STOPPABLE = tuple(event.symbol for event in events.EVENTS if event.edge)


class RegradeTest(unittest.TestCase):
    """Paths are graded against the image this run built.

    A variant may build another preset, so the default image is stocked
    with the opposite answer to prove which one the grades came from."""

    def grades(self, run: observe.View, default: observe.View) -> set[str]:
        made = Session(store())
        made._store.set_topology({"demo": "x", "board": hardware.board_map()})
        made.view = run
        with mock.patch.object(session_module, "image_answers", return_value=default):
            made.regrade_paths(tracing=False)
        return {edge["grade"] for edge in made._store.topology["board"]["edges"]}

    def test_a_path_this_image_cannot_witness_stays_grey(self):
        self.assertNotIn(paths.GRADE_DIRECT, self.grades(_image(), _image(*STOPPABLE)))

    def test_a_path_it_can_is_upgraded(self):
        self.assertIn(paths.GRADE_DIRECT, self.grades(_image(*STOPPABLE), _image()))


class TraceAttachTest(unittest.IsolatedAsyncioTestCase):
    """Binding the T reader to a run.

    Two questions live here — does this image have a trace layer, and
    has the region been formatted yet — and the point of these tests is
    that neither is answered by counting failures of the other.
    """

    def region_bytes(
        self,
        *,
        formatted: bool,
        version: int = trace.VERSION,
        early: int = 0,
        capacity: int = 16,
    ) -> bytes:
        """A RAM backend with, or without, a region placed at its start."""
        buffer = bytearray(REGION_SIZE)
        if formatted:
            trace_region(
                buffer, 0,
                rings=1, capacity=capacity, freq_hz=62_500_000, early=early,
                version=version,
            )
        return bytes(buffer)

    def bridge_at(self, directory: Path):
        # The region sits at the very start of the RAM aperture here, so
        # the fixture is the region and not half a gigabyte of run-up.
        return support.running(directory, board={
            "NOVA_BOARD_PHYS_RAM_BASE": 0,
            "NOVA_BOARD_TRACE_PA": 0,
            "NOVA_BOARD_TRACE_SIZE": REGION_SIZE,
        })

    def states(self, bridge) -> list[str]:
        return [
            frame["data"]["state"]
            for frame in bridge.store.drain()
            if frame["data"].get("event") == "trace"
        ]

    def test_an_unformatted_region_is_waited_on_never_concluded_absent(self):
        """The old reader gave up after a fixed number of ticks, which
        on a slow machine told an image with tracing that it had none —
        and then called drain() on the None it had just decided on."""
        with tempfile.TemporaryDirectory() as name:
            directory = Path(name)
            bridge = self.bridge_at(directory)
            bridge.session.surfaces.shm_path.write_bytes(self.region_bytes(formatted=False))

            for _ in range(500):  # far past any budget the old code had
                self.assertFalse(bridge._trace_service.attach())
            self.assertEqual(self.states(bridge), ["waiting"])  # said once

            # And a tick after all that must still be a working tick.
            bridge._trace_service.pump()

            # EL2 gets there eventually; nothing had to be reset for the
            # reader to notice.
            bridge.session.surfaces.shm_path.write_bytes(
                self.region_bytes(formatted=True, early=4)
            )
            self.assertTrue(bridge._trace_service.attach())
            self.assertEqual(self.states(bridge), ["active"])
            self.assertEqual(bridge._trace_service.tracer.geometry.early, 4)
            bridge._trace_service.drop()

    def test_an_image_without_the_writer_says_so_and_keeps_looking(self):
        """The image answers whether to expect a ring, once the S layer
        has parsed it. A one-sided answer, so it changes what is said
        and not what is done."""

        with tempfile.TemporaryDirectory() as name:
            directory = Path(name)
            bridge = self.bridge_at(directory)
            bridge.session.surfaces.shm_path.write_bytes(self.region_bytes(formatted=False))

            # Without an image the answer is unknown, which is not the
            # same as no.
            self.assertFalse(bridge._trace_service.attach())
            self.assertEqual(self.states(bridge), ["waiting"])

            bridge.session.view = _image()
            self.assertFalse(bridge._trace_service.attach())
            self.assertEqual(self.states(bridge), ["none"])

            # A region turning up anyway wins: the report was a reading
            # of the image, not a verdict on the run.
            bridge.session.surfaces.shm_path.write_bytes(self.region_bytes(formatted=True))
            self.assertTrue(bridge._trace_service.attach())
            self.assertEqual(self.states(bridge), ["active"])
            bridge._trace_service.drop()

    async def test_rings_that_stop_reading_end_the_trace_and_keep_what_it_gave(self):
        with tempfile.TemporaryDirectory() as name:
            bridge = self.bridge_at(Path(name))
            bridge.session.surfaces.shm_path.write_bytes(self.region_bytes(formatted=True))
            drain = bridge._trace_service
            self.assertTrue(drain.attach())
            drain.consume([trace.Record(ts=1_000, code=1, cpu=0, a=0, b=0, c=0)])

            loop = asyncio.create_task(drain.loop())
            with mock.patch.object(trace.TraceReader, "pending", side_effect=ValueError("mmap closed")):
                await asyncio.sleep(0.05)
            await asyncio.sleep(0.05)
            loop.cancel()

            self.assertEqual(self.states(bridge), ["active", "failed"])
            self.assertEqual(bridge._history.span().count, 1, "the run's records went with the reader")
            self.assertFalse(drain.drain_to_head(producer_dead=True).complete)

            support.relaunch(bridge)
            self.assertTrue(drain.attach())
            drain.drop()

    def test_a_tail_that_cannot_be_read_seals_the_run_incomplete(self):
        with tempfile.TemporaryDirectory() as name:
            bridge = self.bridge_at(Path(name))
            bridge.session.surfaces.shm_path.write_bytes(self.region_bytes(formatted=True))
            drain = bridge._trace_service
            self.assertTrue(drain.attach())
            with mock.patch.object(trace.TraceReader, "behind", side_effect=ValueError("mmap closed")):
                self.assertFalse(drain.drain_to_head(producer_dead=True).complete)
            self.assertEqual(self.states(bridge), ["active", "failed"])

    def test_a_layout_disagreement_is_loud_and_not_retried_away(self):
        """A version skew is the one refusal asking again cannot fix,
        and decoding past it would produce plausible-looking events."""
        with tempfile.TemporaryDirectory() as name:
            directory = Path(name)
            bridge = self.bridge_at(directory)
            bridge.session.surfaces.shm_path.write_bytes(
                self.region_bytes(formatted=True, version=trace.VERSION + 1)
            )

            self.assertFalse(bridge._trace_service.attach())
            self.assertEqual(self.states(bridge), ["mismatch"])
            support.relaunch(bridge)
            self.assertFalse(bridge._trace_service.attach())
            self.assertEqual(self.states(bridge), ["mismatch"], "the next run was not told")

    async def test_a_relaunch_reaches_every_layer_and_says_nothing_of_the_last_run(self):
        with tempfile.TemporaryDirectory() as name:
            launched = []
            deps = Deps(
                prepare=lambda target, _into: Prepared(scenario(), {"demo": target.demo}),
                launch=lambda _command: launched.append(FakeLive()) or launched[-1],
            )
            bridge = Bridge(ui_root=Path(name), deps=deps, surfaces=Surfaces(Path(name)))
            bridge._board = self.bridge_at(Path(name))._board
            drain, halts = bridge._trace_service, bridge._halt_service
            await bridge.session.select(Target(demo="one"))
            bridge.session.surfaces.shm_path.write_bytes(self.region_bytes(formatted=True))
            self.assertTrue(drain.attach())
            drain.consume([trace.Record(ts=1_000, code=1, cpu=0, a=0, b=0, c=0)])
            halts.stopped_at = {"sysreg": {"pc": "0x1000"}}
            bridge.store.drain()

            await bridge.session.select(Target(demo="two"))
            self.addCleanup(launched[-1].terminate)
            support.ask(bridge, '{"topic":"uart","data":{"bytes":"ping"},"request_id":"uart:1"}')
            self.assertEqual(launched[-1].peer.recv(16), b"ping")
            self.assertIsNone(drain.tracer)
            self.assertEqual(bridge._history.span().count, 0)
            self.assertEqual(halts.stopped_at, {})
            self.assertFalse(halts.released, "the next machine cannot be stopped")
            life = [frame["data"] for frame in bridge.store.drain() if frame["topic"] == "life"]
            self.assertEqual([said.get("phase", said.get("event")) for said in life], ["idle", "building", "running"])

    async def test_a_new_run_starts_a_new_epoch(self):
        """A new run drops the last run's records and stop, since its clock starts again.

        Kept, the old records are newer than everything the new run emits and win every window, and
        the new machine's first stop is compared against the old one's.
        """
        with tempfile.TemporaryDirectory() as name:
            directory = Path(name)
            bridge = self.bridge_at(directory)
            bridge.session.surfaces.shm_path.write_bytes(self.region_bytes(formatted=True))
            self.assertTrue(bridge._trace_service.attach())

            bridge._history.append(
                [trace.Record(ts=stamp, code=1, cpu=0, a=0, b=0, c=0)
                 for stamp in (1_000, 1_001, 1_002)]
            )
            bridge._halt_service.stopped_at = {"sysreg": {"pc": "0x1000"}}
            self.assertEqual(bridge._history.span().count, 3)

            support.relaunch(bridge)
            self.assertTrue(bridge._trace_service.attach())

            self.assertEqual(bridge._history.span().count, 0, "kept the last run's records")
            self.assertEqual(bridge._halt_service.stopped_at, {}, "kept the last run's stop")
            # The new run's own records land, and are the whole of it.
            bridge._history.append([trace.Record(ts=5, code=1, cpu=0, a=0, b=0, c=0)])
            span = bridge._history.span()
            self.assertEqual((span.count, span.first, span.last), (1, 5, 5))
            bridge._trace_service.drop()

    def test_the_allowance_follows_the_time_a_turn_took(self):
        """A drain turn that overruns its budget stalls every other
        answer the bridge owes, so the allowance moves with what the
        last turn cost: halved when it overran, doubled only while the
        ring still had more, and never past the ring or under the floor.
        """
        with tempfile.TemporaryDirectory() as name:
            directory = Path(name)
            bridge = self.bridge_at(directory)
            bridge.session.surfaces.shm_path.write_bytes(
                self.region_bytes(formatted=True, capacity=128)
            )
            self.assertTrue(bridge._trace_service.attach())
            drain = bridge._trace_service
            self.assertEqual(drain.drain_limit, TRACE_DRAIN_FLOOR)

            # Cheap turn with the ring still behind: take more next time.
            drain.pace(TRACE_TURN_SECONDS / 4, capped=True)
            self.assertEqual(drain.drain_limit, TRACE_DRAIN_FLOOR * 2)
            # A cheap turn that emptied the ring asks for nothing more.
            drain.pace(TRACE_TURN_SECONDS / 4, capped=False)
            self.assertEqual(drain.drain_limit, TRACE_DRAIN_FLOOR * 2)
            # Overran: give the loop back to whoever else is waiting.
            drain.pace(TRACE_TURN_SECONDS * 2, capped=False)
            self.assertEqual(drain.drain_limit, TRACE_DRAIN_FLOOR)
            drain.pace(TRACE_TURN_SECONDS * 2, capped=False)
            self.assertEqual(drain.drain_limit, TRACE_DRAIN_FLOOR, "the floor holds")

            # Growth stops at the ring: a limit past it cannot be reached.
            for _ in range(4):
                drain.pace(TRACE_TURN_SECONDS / 4, capped=True)
            self.assertEqual(drain.drain_limit, 128)
            bridge._trace_service.drop()


class TraceSummaryTest(unittest.TestCase):
    """What a drain says it drained."""

    def test_the_drain_states_its_record_count_once(self):
        """On the horizon the browser already reads it from. A second
        count beside it is a number free to disagree the moment either
        one is filtered or clamped."""
        region = Region(rings=1)
        self.addCleanup(region.cleanup)
        for ts in range(3):
            region.emit(0, ts=ts, code=events.BY_ID["trap"].code)
        with tempfile.TemporaryDirectory() as name:
            bridge = support.running(Path(name), board={
                "NOVA_BOARD_PHYS_RAM_BASE": RAM_BASE,
                "NOVA_BOARD_TRACE_PA": TRACE_PA,
                "NOVA_BOARD_TRACE_SIZE": REGION_SIZE,
            })
            bridge.session.surfaces.shm_path.write_bytes(bytes(region.buffer))
            self.assertTrue(bridge._trace_service.attach())
            self.addCleanup(bridge._trace_service.drop)
            bridge._trace_service.pump()

            (event,) = [
                frame for frame in bridge.store.drain()
                if frame["topic"] == "trace" and frame["kind"] == "event"
            ]
            self.assertEqual(event["data"]["span"]["n"], 3)
            self.assertNotIn("count", event["data"])


class NewestRequestTest(unittest.IsolatedAsyncioTestCase):
    """The machine follows the last thing asked of it, whatever it was waiting on when the asking happened."""

    def session(self, launched: list, *, building: threading.Event | None = None, built: list | None = None) -> Session:
        def prepare(target, _into):
            if built is not None:
                built.append(target.demo)
            if building is not None:
                building.wait(2)
            return Prepared(scenario(), {"demo": target.demo})

        def launch(_command):
            launched.append(made._store.topology["demo"])
            live = FakeLive()
            live.terminate = lambda: (time.sleep(0.05), FakeLive.terminate(live))[1]
            return live

        made = Session(store(), Deps(prepare=prepare, launch=launch))
        return made

    async def test_a_stop_during_a_build_is_not_a_launch(self):
        launched, building = [], threading.Event()
        session = self.session(launched, building=building)
        selecting = asyncio.create_task(session.select(Target(demo="one")))
        while session.state.phase is not session_module.Phase.BUILDING:
            await asyncio.sleep(0)
        stopping = asyncio.create_task(session.stop())
        await asyncio.sleep(0)
        building.set()
        await asyncio.gather(selecting, stopping)
        self.assertEqual(launched, [])
        self.assertIs(session.state.phase, session_module.Phase.IDLE)

    async def test_selects_queued_on_a_teardown_launch_only_the_last(self):
        launched, built = [], []
        session = self.session(launched, built=built)
        await session.select(Target(demo="first"))
        first = asyncio.create_task(session.select(Target(demo="a")))
        await asyncio.sleep(0.01)  # `a` is waiting for the teardown by now
        runs = await asyncio.gather(first, *(session.select(Target(demo=name)) for name in ("b", "c")))
        self.assertEqual((launched, runs), (["first", "c"], [None, None, 2]))
        self.assertEqual(built, ["first", "c"], "built a machine nobody would launch")
        await session.stop()

    async def test_a_stop_a_newer_launch_overtook_leaves_that_machine_running(self):
        session = self.session([])
        session._verify_child = object()
        with mock.patch.object(session_module, "_kill", lambda _child: time.sleep(0.05)):
            stopping = asyncio.create_task(session.stop())
            await asyncio.sleep(0)
            self.assertEqual(await session.select(Target(demo="newer")), 1)
            self.assertFalse(await stopping)
        self.assertIs(session.state.phase, session_module.Phase.RUNNING)
        await session.stop()

    async def test_a_launch_it_cannot_read_leaves_the_machine_alone(self):
        bridge = support.bridge()
        with (
            mock.patch.object(bridge.session, "select") as select,
            mock.patch.object(bridge._halt_service, "release") as release,
        ):
            support.ask(bridge, '{"topic":"target","data":{"demo":"one","stops":5},"request_id":"target:1"}')
        select.assert_not_called()
        release.assert_not_called()
        self.assertEqual([frame.get("reply_to") for frame in support.heard(bridge)], ["target:1"])

    async def test_a_machine_that_ended_is_not_a_paused_one(self):
        session = self.session([])
        await session.select(Target(demo="one"))
        session.rest("")
        session._live.peer.close()
        while session.state.phase is session_module.Phase.RUNNING:
            await asyncio.sleep(0.01)
        self.assertIsNone(session.state.machine.rest)

    async def test_a_machine_that_ended_by_itself_is_torn_down_before_the_next(self):
        session, torn = self.session([]), []

        async def teardown():
            torn.append(session.state.phase)

        session.on_teardown = teardown
        await session.select(Target(demo="one"))
        session._live.peer.close()
        while session.state.phase is session_module.Phase.RUNNING:
            await asyncio.sleep(0.01)
        torn.clear()
        await session.select(Target(demo="two"))
        self.assertEqual(torn, [session_module.Phase.EXITED])
        await session.stop()


class BackgroundLossTest(unittest.IsolatedAsyncioTestCase):
    """Work nobody awaits ends with a reason, whichever loop it was."""

    async def test_every_loop_that_dies_says_so(self):
        bridge = support.bridge()

        async def dies():
            raise RuntimeError("gone")

        with mock.patch.object(bridge, "_flush_loop", dies), contextlib.redirect_stderr(io.StringIO()) as terminal:
            bridge._ensure_flusher()
            await asyncio.sleep(0)
            await asyncio.sleep(0)
        self.assertIn({"event": "task-failed", "error": "gone"}, [f["data"] for f in bridge.store.drain()])
        self.assertIn("gone", terminal.getvalue())

    async def test_a_recording_that_fails_leaves_the_wire_running(self):
        with tempfile.TemporaryDirectory() as directory:
            recorder = recording.Recorder(Path(directory), {})
            self.addCleanup(recorder._wire.close)
            bridge = Bridge(ui_root=support.NOWHERE, recorder=recorder)
            with (
                mock.patch.object(recorder, "_wire") as full,
                contextlib.redirect_stderr(io.StringIO()),
            ):
                full.write.side_effect = OSError("disk full")
                bridge.store.publish(Topic.CONSOLE, Kind.EVENT, {"vm": 0, "text": "a"})
                recorder.flush()
            said = [f["data"] for f in bridge.store.drain() if f["topic"] == "life"]
            self.assertEqual(said, [{"event": "recording-failed", "error": "disk full"}])
            # A run boundary writes the meta: it must reach its phase with the disk gone.
            self.assertIsNotNone(bridge.finalize_run(1, True))

    async def test_a_joiner_is_given_what_was_kept_and_not_a_queue_of_what_went_by(self):
        bridge = support.bridge()
        kept = bridge.store.publish("sched.cpu", Kind.SNAPSHOT, {"values": 1})
        with mock.patch.object(server, "FLUSH_INTERVAL_SECONDS", 0.001):
            flusher = asyncio.create_task(bridge._flush_loop())
            await asyncio.sleep(0.02)
            flusher.cancel()
        self.assertEqual(bridge.store.drain(), [])
        self.assertEqual(bridge._connect_payload()[1:], [kept])

    async def test_a_recording_that_cannot_open_the_next_run_leaves_the_wire_in_order(self):
        with tempfile.TemporaryDirectory() as directory:
            recorder = recording.Recorder(Path(directory), {})
            bridge = Bridge(ui_root=support.NOWHERE, recorder=recorder)
            bridge.store.publish(Topic.LIFE, Kind.EVENT, {"phase": "running", "run_id": 1})
            bridge.store.drain()
            with (
                mock.patch.object(recorder, "_open", side_effect=OSError("disk full")),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                bridge.store.publish(Topic.LIFE, Kind.EVENT, {"phase": "building"})
            frames = bridge.store.drain()
            self.assertEqual(
                [f["data"] for f in frames], [{"phase": "building"}, {"event": "recording-failed", "error": "disk full"}]
            )
            self.assertEqual([f["seq"] for f in frames], sorted(f["seq"] for f in frames))


class MeasureTest(unittest.TestCase):
    def test_a_measurement_whose_recording_ended_early_fails(self):
        async def starts(session, _target):
            session.state = SessionState(Phase.RUNNING)

        async def ends_at_once(_session, _seconds):
            pass

        with (
            tempfile.TemporaryDirectory() as directory,
            mock.patch.object(server, "open_surfaces"),
            mock.patch.object(server, "initial_topology", return_value={}),
            mock.patch.object(server, "_until_gone", ends_at_once),
            mock.patch.object(Bridge, "watch_machine"),
            mock.patch.object(Session, "select", starts),
            mock.patch.object(recording.Recorder, "_flush", side_effect=OSError("disk full")),
            contextlib.redirect_stderr(io.StringIO()),
            contextlib.redirect_stdout(io.StringIO()) as said,
        ):
            with self.assertRaisesRegex(SystemExit, "disk full"):
                server.measure(target=Target("any"), record=Path(directory), runs=1)
        self.assertIn("ended early: disk full", said.getvalue())

    @unittest.skipUnless(importlib.util.find_spec("websockets"), "websockets is not installed")
    def test_a_visitor_is_handed_a_bridge_that_answers_and_its_failure_ends_the_visit(self):
        opened = []

        def visitor(address: str) -> int:
            with urllib.request.urlopen(address, timeout=5) as page:
                opened.append(page.status)
            return 3

        with (
            tempfile.TemporaryDirectory() as directory,
            mock.patch.object(server, "open_surfaces", return_value=contextlib.nullcontext()),
            mock.patch.object(server, "initial_topology", return_value={}),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            self.assertEqual(server.visit(record=Path(directory), live=visitor, replay=self.fail), 3)
        self.assertEqual(opened, [200])


@unittest.skipUnless(importlib.util.find_spec("websockets"), "websockets is not installed")
class ConnectionHandlerTest(unittest.IsolatedAsyncioTestCase):
    """The socket handler against a scripted connection: a client that
    dies is not a server fault, and one bad message is not a disconnect."""

    class FakeConnection:
        def __init__(self, messages=(), error=None):
            self.sent: list[str] = []
            self._messages = list(messages)
            self._error = error
            self.closed = None

        async def send(self, payload: str) -> None:
            self.sent.append(payload)

        async def close(self, code: int, reason: str) -> None:
            self.closed = (code, reason)

        async def __aiter__(self):
            await asyncio.sleep(0)  # what arrives over a socket has let the other side write first
            for message in self._messages:
                yield message
            if self._error is not None:
                raise self._error

    class StayingConnection(FakeConnection):
        """A page that stays until it is cut off, taking nothing it is sent when it has `stalled`."""

        def __init__(self, messages=(), stalled=False):
            super().__init__(messages)
            self._stalled = stalled
            self._cut = asyncio.Event()
            self.transport = mock.Mock(abort=self._cut.set)

        async def send(self, payload: str) -> None:
            if self._stalled:
                await asyncio.Future()
            await super().send(payload)

        async def __aiter__(self):
            async for message in super().__aiter__():
                yield message
            await self._cut.wait()
            raise ConnectionResetError("cut off")

    async def test_hard_close_ends_the_connection_quietly(self):
        # websockets re-raises a non-clean close (a keepalive timeout, a
        # reset) out of the message iterator.
        from websockets.exceptions import ConnectionClosedError

        for error in (ConnectionClosedError(None, None), ConnectionResetError("reset by peer")):
            with self.subTest(error=error):
                bridge = support.bridge()
                connection = self.FakeConnection(error=error)

                await bridge._handler(connection)

                self.assertEqual(len(connection.sent), 1)  # the replay still went out
                self.assertEqual((bridge._pages, bridge.store.drain()), ({}, []))

    async def test_a_page_that_stops_reading_is_cut_off_and_holds_up_nobody(self):
        bridge = support.bridge()
        reading, stalled = self.StayingConnection(), self.StayingConnection(stalled=True)
        async with asyncio.TaskGroup() as handlers:
            served = [handlers.create_task(bridge._handler(page)) for page in (reading, stalled)]
            await asyncio.sleep(0.01)
            for number in range(server.BACKLOG + 1):
                self.assertIn(stalled, bridge._pages, f"cut off after {number} unread messages")
                bridge.store.publish("load", Kind.SNAPSHOT, {"values": number})
                bridge._deliver()
                await asyncio.sleep(0)
            await asyncio.wait_for(served[1], 5)
            self.assertEqual(list(bridge._pages), [reading])
            heard = [frame["data"]["values"] for message in reading.sent[1:] for frame in json.loads(message)]
            self.assertEqual(heard, list(range(server.BACKLOG + 1)))
            bridge.store.drain()
            await bridge.close()  # which waits for no page either
        self.assertEqual((bridge._pages, bridge.store.drain()), ({}, []))

    async def test_a_message_without_an_identity_closes_only_its_socket(self):
        bridge = support.bridge()
        connection = self.FakeConnection(messages=[5])

        await bridge._handler(connection)

        self.assertEqual(connection.closed[0], 1008)
        self.assertEqual(
            [frame for frame in bridge.store.drain() if frame["topic"] == "life"], []
        )

    async def test_an_identified_bad_request_costs_a_reply_not_the_socket(self):
        bridge = support.bridge()
        connection = self.StayingConnection(messages=[
            '{"topic":"nonesuch","data":{},"request_id":"fake:1"}',
            '{"topic":"uart","data":{"bytes":"x"},"request_id":"fake:2"}',
        ])

        served = asyncio.create_task(bridge._handler(connection))
        await asyncio.sleep(0.01)
        bridge._deliver()
        await asyncio.sleep(0.01)
        refusals = {frame["reply_to"]: frame["data"]["reason"] for frame in json.loads(connection.sent[1])}
        self.assertIn("unknown uplink", refusals["fake:1"])
        self.assertIn("session is idle", refusals["fake:2"])
        self.assertIsNone(connection.closed)
        connection.transport.abort()
        await served

    async def test_abort_is_not_refused_by_the_advance_it_cancels(self):
        """An abort is only ever sent *while* an advance is running, so
        putting it behind the busy guard rejects it exactly when it is
        needed — and the advance then waits forever with no way out."""
        bridge = support.bridge()
        held = Held()
        holding(bridge, held)

        ask_halt(bridge, "run", stops=["vgic.bind"])
        ask_halt(bridge, "abort")  # in the same turn, before the run has begun
        await asyncio.wait_for(bridge.settled(), 5)

        self.assertNotIn("uplink-rejected", named(life_of(bridge)))
        self.assertIsNone(bridge.session.state.machine.hold)

    async def test_a_machine_gone_before_it_is_armed_ends_the_wait(self):
        bridge = support.bridge()
        bridge.session.surfaces = Surfaces(Path("/nonexistent"))

        await bridge._halt_service.arm_at_launch(1, ["vgic.bind"], Asker(support.READER, "target:1"))

        self.assertEqual(support.heard(bridge), [])

    async def test_stops_are_armed_on_the_run_their_own_request_launched(self):
        for run, stops, armed in ((3, ["vgic.bind"], True), (None, ["vgic.bind"], False), (3, [], False)):
            bridge = support.bridge()
            with (
                mock.patch.object(bridge.session, "select", mock.AsyncMock(return_value=run)),
                mock.patch.object(bridge._halt_service, "arm_at_launch", mock.AsyncMock()) as arm,
            ):
                support.ask(bridge, json.dumps(
                    {"topic": "target", "data": {"demo": "01_hello", "stops": stops}, "request_id": "target:1"}))
                await bridge.settled()
            self.assertEqual(arm.await_args_list, [mock.call(run, stops, Asker(support.READER, "target:1"))] if armed else [])

    async def test_a_stop_uplink_ends_the_run(self):
        """The uplink that means "no machine". Without it the launch
        control could only ever select, and pressing it while a machine
        ran rebuilt that machine instead of stopping it."""
        bridge = support.bridge()
        called = asyncio.Event()

        async def stop() -> bool:
            called.set()
            return True

        bridge.session.stop = stop
        support.ask(bridge, '{"topic":"stop","data":{},"request_id":"stop:1"}')
        await bridge.settled()

        self.assertTrue(called.is_set())
        self.assertEqual(
            [
                frame["data"]
                for frame in support.heard(bridge)
                if frame["data"].get("event") == "uplink-rejected"
            ],
            [],
        )

    async def test_of_two_commands_in_one_turn_one_has_the_machine(self):
        bridge = support.bridge()
        held = Held()
        holding(bridge, held)

        ask_halt(bridge, "stop")
        ask_halt(bridge, "step")
        await bridge.settled()

        self.assertFalse(held.stepping)
        reasons = [said.get("reason") for said in life_of(bridge) if said.get("event") == "uplink-rejected"]
        self.assertEqual(reasons, ["halt: inspection in progress: stop"])

    async def test_a_halt_command_that_is_not_one_is_refused_by_name(self):
        """The H layer's vocabulary is closed. An unknown command must be
        refused with the word in it and nothing spawned — a stray cmd
        that reached the inspector would take the machine for a stop
        nobody asked for."""
        bridge = support.bridge()
        support.stand_running(bridge)
        bridge.session.surfaces = Surfaces(Path("/nonexistent"))

        support.ask(bridge, '{"topic":"halt","data":{"cmd":"invalid_cmd"},"request_id":"halt:1"}')

        self.assertEqual(bridge._tasks, set())
        self.assertEqual(
            [
                (frame["reply_to"], frame["data"]["reason"])
                for frame in support.heard(bridge)
                if frame["data"].get("event") == "uplink-rejected"
            ],
            [("halt:1", "halt: unknown cmd 'invalid_cmd'")],
        )

    async def test_the_first_stop_has_nothing_to_compare_against(self):
        """A stop publishes the whole machine and says what moved since
        the last one. The first stop of a run has no previous reading,
        and a mask taken against nothing would report every register as
        moved exactly when the reader has no way to know better."""

        class Stopped:
            """The gdb side of a stop, reduced to what a sweep reads."""

            def __init__(self, values):
                self.values = values

            def pause(self):
                return self.values

        def sysreg(bridge) -> dict:
            frames = [f for f in bridge.store.drain() if f["topic"] == "sysreg"]
            self.assertEqual(len(frames), 1, f"expected one sweep, got {frames}")
            return frames[0]["data"]

        bridge = support.bridge()
        held = Stopped({"pc": "0x1000", "HCR_EL2": "0x80000000"})
        service = holding(bridge, held)
        await service.sweep_to_panels(held)
        self.assertEqual(
            sysreg(bridge), {"values": {"pc": "0x1000", "HCR_EL2": "0x80000000"}}
        )

        held.values = {"pc": "0x1004", "HCR_EL2": "0x80000000"}
        await service.sweep_to_panels(held)
        stop = sysreg(bridge)
        self.assertEqual(stop["values"]["pc"], "0x1004")
        self.assertEqual(stop["changed"], {"pc": True})


class Held:
    """The gdb side of an inspection, reduced to what the controller
    drives: it stops when told and never on its own."""

    def __init__(self):
        self.armed: list[str] = []
        self.paused = False
        self.interrupts = 0
        self.stepping = False
        self.threads: set[int] = set()  # whoever touched the stub

    def pause(self) -> dict:
        self.paused = True
        return {"pc": "0x1000"}

    def begin(self, wanted) -> None:
        self.armed = sorted(wanted)
        self.paused = False

    def wait(self, _timeout: float) -> None:
        self.threads.add(threading.get_ident())
        return None

    def step(self, _count: int, cancelled) -> dict:
        self.stepping = True
        while not cancelled():
            time.sleep(0.001)
        return {"steps": 0, "stalled": False, "stop": halt.Stop(pc=0x1004, thread="01").payload()}

    def interrupt(self) -> halt.Stop:
        self.interrupts += 1
        return halt.Stop(pc=0x1004, thread="01")

    def resume(self) -> None:
        self.threads.add(threading.get_ident())
        self.paused = False


class Refusing(Held):
    """An image that lacks the stop asked for: arming refuses before the machine runs."""

    def begin(self, wanted) -> None:
        raise Refused(f"stops this image does not carry: {', '.join(sorted(wanted))}")


def life_of(bridge) -> list[dict]:
    """What the life topic said, in order, each named by its phase or its event."""
    return [frame["data"] for frame in support.heard(bridge) if frame["topic"] == "life"]


def named(entries: list[dict]) -> list[str]:
    return [entry.get("event") or entry["phase"] for entry in entries]


def holding(bridge, held):
    """A bridge whose H layer already has a stub open on this run's machine."""
    support.stand_running(bridge)
    service = bridge._halt_service
    service.inspector = held
    return service


def ask_halt(bridge, cmd: str, **data) -> None:
    support.ask(bridge, json.dumps({"topic": "halt", "data": {"cmd": cmd, **data}, "request_id": f"halt:{cmd}"}))


def states_of(frames: list[dict]) -> list[tuple]:
    """Where the machine stood, by each state the session published: what it rested on and what held it."""
    return [(f["data"]["rest"], f["data"]["hold"]) for f in frames if f["topic"] == "session"]


class HaltFlightTest(unittest.IsolatedAsyncioTestCase):
    """The hold is the bridge's fact. A control that remembered its own
    click instead could not see a run armed at launch, a page reloaded
    mid-run, or the forty-nine repeats of an 자동 run still to come."""

    async def test_an_inspection_is_reported_at_both_ends(self):
        bridge = support.bridge()
        holding(bridge, Held())

        ask_halt(bridge, "stop")
        await bridge.settled()

        frames = support.heard(bridge)
        self.assertEqual(states_of(frames), [(None, "stop"), ("", "stop"), ("", None)])
        self.assertEqual([f["data"]["event"] for f in frames if f["topic"] == "life"], ["paused"])

    async def test_a_run_says_when_the_machine_runs_again_and_ends_on_abort(self):
        bridge = support.bridge()
        held = Held()
        holding(bridge, held)

        ask_halt(bridge, "run", stops=["vgic.bind"], repeat=2)
        while not held.armed:
            await asyncio.sleep(0.01)
        ask_halt(bridge, "abort")
        await bridge.settled()

        frames = support.heard(bridge)
        # The resume is on the wire, with what it is armed for. Aborted after the first repeat: the second never began.
        life = [frame["data"] for frame in frames if frame["topic"] == "life"]
        self.assertEqual([said["event"] for said in life if said["event"] != "waiting"], ["armed", "stopped"])
        self.assertEqual(life[0]["stops"], ["vgic.bind"])
        self.assertEqual(
            states_of(frames), [(None, "run"), ("", "run"), (None, "run"), ("", "run"), ("", None)]
        )
        self.assertEqual(held.interrupts, 1)

    async def test_a_machine_at_rest_is_named_by_the_event_it_is_on(self):
        bridge = support.bridge()
        held = Held()
        held.wait = lambda _timeout: halt.Stop(pc=0x1004, thread="01", event="vgic.bind")
        holding(bridge, held)

        ask_halt(bridge, "run", stops=["vgic.bind"])
        await bridge.settled()
        self.assertEqual(bridge.session.state.machine.rest, "vgic.bind")
        for landed in ("trap", ""):
            stop = halt.Stop(pc=0x1008, thread="01", event=landed).payload()
            held.step = lambda _count, _cancelled, stop=stop: {"steps": 1, "stalled": False, "stop": stop}
            ask_halt(bridge, "step")
            await bridge.settled()
            self.assertEqual(bridge.session.state.machine.rest, landed)

    async def test_the_last_runs_repeats_cannot_cost_the_next_run_its_stop(self):
        """An 자동 run rests between repeats with its machine gone under it; the next run takes its own hold."""
        bridge = support.bridge()
        first = Held()
        first.wait = lambda _timeout: halt.Stop(pc=0x1004, thread="01", event="vgic.bind")
        service = holding(bridge, first)
        ask_halt(bridge, "run", stops=["vgic.bind"], repeat=2, period=10)
        while bridge.session.state.machine.rest != "vgic.bind":
            await asyncio.sleep(0.01)

        await service.release()
        support.relaunch(bridge)
        second = service.inspector = Held()
        arming = asyncio.create_task(service.arm_at_launch(2, ["vgic.arm"], Asker(support.READER, "target:2")))
        while not second.armed:
            await asyncio.sleep(0.01)
        self.assertEqual(second.armed, ["vgic.arm"])
        self.assertEqual(bridge.session.state.machine.hold.cmd, "run", "the first run's end let the second one go")
        ask_halt(bridge, "abort")
        await asyncio.wait_for(asyncio.gather(arming, bridge.settled()), 5)
        self.assertNotIn("uplink-rejected", named(life_of(bridge)))

    async def test_a_teardown_ends_a_wait_without_a_second_reader_or_a_complaint(self):
        bridge = support.bridge()
        held = Held()
        service = holding(bridge, held)
        ask_halt(bridge, "run", stops=["vgic.bind"])
        while not held.armed:
            await asyncio.sleep(0.01)

        await service.release()
        await bridge.settled()

        self.assertEqual(len(held.threads), 1, "two threads read one stub")
        self.assertEqual(held.interrupts, 0)
        self.assertIsNone(bridge.session.state.machine.hold)
        self.assertNotIn("uplink-rejected", named(life_of(bridge)))

    async def test_a_machine_given_back_mid_step_is_not_stopped_again(self):
        """Its teardown is under way: a stub held now leaves QEMU frozen mid-exit."""
        bridge = support.bridge()
        held = Held()
        held.paused = True
        service = holding(bridge, held)
        ask_halt(bridge, "step", count=5000)
        while not held.stepping:
            await asyncio.sleep(0.01)

        await service.release()
        await bridge.settled()

        self.assertFalse(held.paused)
        self.assertEqual(life_of(bridge), [])

        ask_halt(bridge, "stop")
        await bridge.settled()
        self.assertIsNone(service.inspector)
        self.assertIn("the machine is being stopped", life_of(bridge)[0]["reason"])

    async def test_a_refused_run_hands_back_the_machine_it_stopped(self):
        """Arming needs the machine stopped, so a refusal after that would
        strand it stopped while the reader still sees it running."""
        bridge = support.bridge()
        held = Refusing()
        holding(bridge, held)

        ask_halt(bridge, "run", stops=["nope"])
        await bridge.settled()

        resumed, refused = life_of(bridge)
        self.assertEqual(resumed["event"], "resumed")
        self.assertEqual(refused["reason"], "halt: stops this image does not carry: nope")
        self.assertFalse(held.paused)
        self.assertIsNone(bridge.session.state.machine.rest)

    async def test_a_halt_asked_for_out_of_its_range_never_touches_the_machine(self):
        """Refused once held, it would have stopped a running machine and let it go again."""
        bridge = support.bridge()
        held = Held()
        holding(bridge, held)
        for cmd, asked in (
            ("run", {"repeat": MAX_REPEATS + 1}), ("run", {"repeat": True}), ("run", {"period": -1}), ("run", {"period": "1"}),
            ("run", {"stops": "trap"}), ("run", {"stops": [None]}), ("step", {"count": 0}), ("step", {"count": MAX_STEPS + 1}),
        ):
            with self.subTest(cmd=cmd, asked=asked):
                ask_halt(bridge, cmd, **asked)
                self.assertEqual(bridge._tasks, set())
                (refused,) = support.heard(bridge)
                (name,) = asked
                self.assertRegex(refused["data"]["reason"], f"^halt: {name} must be ")

    async def test_a_machine_that_ended_itself_is_told_as_that_and_not_as_a_defect(self):
        bridge = support.bridge()
        held = Held()
        held.armed = ["vgic.bind"]
        held.wait = mock.Mock(side_effect=ConnectionError("gdb stub closed the connection"))
        holding(bridge, held)
        ask_halt(bridge, "run", stops=["vgic.bind"])
        await bridge.settled()
        self.assertEqual(life_of(bridge)[-1]["reason"], "halt: the machine did not answer: gdb stub closed the connection")

    async def test_a_hold_that_fails_still_lets_go_on_the_wire(self):
        bridge = support.bridge()
        support.stand_running(bridge)  # and no surfaces to open a stub on
        ask_halt(bridge, "stop")
        self.assertEqual(bridge._connect_payload()[0]["data"]["session"]["hold"], "stop")
        await bridge.settled()

        frames = support.heard(bridge)
        self.assertEqual(states_of(frames), [(None, "stop"), (None, None)])
        self.assertEqual([f["data"]["event"] for f in frames if f["topic"] == "life"], ["uplink-rejected"])


class SignalTeardownTest(unittest.IsolatedAsyncioTestCase):
    """Ctrl-C and a supervisor's SIGTERM both end the runner's task — also
    when the process inherited SIGINT ignored, which is what a bridge under
    nohup or a supervisor gets, and where Python installs no handler."""

    async def test_either_signal_cancels_the_task_even_with_sigint_ignored(self):
        loop = asyncio.get_running_loop()
        before = signal.signal(signal.SIGINT, signal.SIG_IGN)
        try:
            for signum in (signal.SIGINT, signal.SIGTERM):
                with self.subTest(signal=signum.name):
                    runner = asyncio.create_task(asyncio.sleep(5))
                    server._cancel_on_signals(runner)
                    try:
                        signal.raise_signal(signum)
                        with self.assertRaises(asyncio.CancelledError):
                            await asyncio.wait_for(runner, 2)
                    finally:
                        loop.remove_signal_handler(signum)
        finally:
            signal.signal(signal.SIGINT, before)


class ListeningTest(unittest.IsolatedAsyncioTestCase):
    async def test_a_bridge_others_can_reach_says_so(self):
        """The address is only named: nothing is opened on it."""
        self.enterContext(run_dirs.under(Path(self.enterContext(tempfile.TemporaryDirectory()))))
        for host, warned in (("127.0.0.1", False), ("localhost", False), ("0.0.0.0", True), ("", True)):
            with (
                self.subTest(host=host),
                mock.patch.object(Bridge, "open", new=mock.AsyncMock()) as opened,
                mock.patch.object(Bridge, "port", 8790),
                mock.patch.object(server, "initial_topology", return_value={}),
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(io.StringIO()) as err,
            ):
                serving = asyncio.create_task(
                    server._serve_forever(host=host, port=8790, target=None, trace_history=64, record=None)
                )
                await asyncio.wait({serving}, timeout=0.1)
                serving.cancel()
                await asyncio.wait({serving})
                opened.assert_awaited_once_with(host, 8790)
                self.assertEqual("anyone who can reach this address" in err.getvalue(), warned)


class StopFloorTest(unittest.IsolatedAsyncioTestCase):
    """A sweep reads raw addresses the firmware never stamped. The stop's
    instant is unreadable too, so every reading of a stop carries the
    freshest firmware clock the frozen memory holds — one value, a floor."""

    class Swept:
        def __init__(self, newest: int | None):
            self.newest = newest

        def sweep(self):
            return [(Obs(topic="sched.cpu"), [1, 2])]

        def newest_stamp(self):
            return self.newest

    async def stop(self, ring: int | None, slot: int | None) -> list[dict]:
        bridge = support.bridge()
        held = Held()
        service = holding(bridge, held)
        service._newest_ts = lambda: ring

        async def poller():
            return self.Swept(slot)

        service._ensure_poller = poller
        await service.sweep_to_panels(held)
        return [frame for frame in bridge.store.drain() if frame["topic"] in ("sysreg", "sched.cpu")]

    async def test_every_reading_of_a_stop_carries_the_same_floor(self):
        for ring, slot, expected in ((70, 40, 70), (30, 40, 40), (None, 40, 40), (70, None, 70)):
            with self.subTest(ring=ring, slot=slot):
                snapshots = await self.stop(ring, slot)
                self.assertEqual({frame["topic"] for frame in snapshots}, {"sysreg", "sched.cpu"})
                self.assertEqual({frame["data"]["ts"] for frame in snapshots}, {expected})

    async def test_a_stop_ahead_of_the_memory_it_reads_is_no_failure(self):
        bridge = support.bridge()
        held = Held()
        service = holding(bridge, held)
        service._newest_ts = lambda: None
        service._ensure_poller = mock.AsyncMock(side_effect=NotYet("no RAM file"))
        await service.sweep_to_panels(held)
        self.assertEqual([frame["topic"] for frame in bridge.store.drain()], ["session", "sysreg"])

    async def test_a_read_that_failed_with_its_machine_gone_is_no_failure(self):
        """A teardown took the memory away under it; with the machine still there the same fault is said."""
        def attached(fault):
            return {"side_effect": fault}

        def swept(fault):
            return {"return_value": mock.Mock(**{"newest_stamp.return_value": None, "sweep.side_effect": fault})}

        for poller in (attached, swept):
            for gone in (False, True):
                with self.subTest(poller=poller.__name__, gone=gone):
                    bridge = support.bridge()
                    held = Held()
                    service = holding(bridge, held)
                    service._newest_ts = lambda: None

                    def fault(*_args, service=service, gone=gone):
                        if gone:
                            service.inspector = None
                        raise RuntimeError("torn")

                    service._ensure_poller = mock.AsyncMock(**poller(fault))
                    with self.assertRaises(inspector.Released) if gone else contextlib.nullcontext():
                        await service.sweep_to_panels(held)
                    self.assertEqual("torn" in str(bridge.store.drain()), not gone)

    async def test_no_clock_means_no_stamp_rather_than_zero(self):
        snapshots = await self.stop(None, None)
        self.assertEqual(len(snapshots), 2)
        self.assertTrue(all("ts" not in frame["data"] for frame in snapshots))


@unittest.skipUnless(importlib.util.find_spec("websockets"), "websockets is not installed")
class ServerSmokeTest(unittest.IsolatedAsyncioTestCase):
    """Runs only where the pinned websockets package is installed."""

    @staticmethod
    def _get(port: int) -> bytes:
        with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
            sock.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")
            chunks = []
            while chunk := sock.recv(4096):
                chunks.append(chunk)
        return b"".join(chunks)

    async def until(self, connection, expected: dict, timeout: float = 2.0) -> None:
        """Read batches until one carries `expected`.

        A flush between the send and the reply splits them across batches, so reading exactly one
        batch would assert the flush loop's schedule rather than a behaviour.
        """
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout
        seen: list[dict] = []
        while expected not in seen:
            left = deadline - loop.time()
            if left <= 0:
                self.fail(f"{expected} never arrived; saw {seen}")
            try:
                batch = json.loads(await asyncio.wait_for(connection.recv(), left))
            except TimeoutError:
                self.fail(f"{expected} never arrived; saw {seen}")
            seen += [frame["data"] for frame in batch]

    async def test_a_page_served_elsewhere_cannot_drive_the_machine(self):
        from websockets.asyncio.client import connect
        from websockets.exceptions import InvalidStatus

        bridge = support.bridge()
        await bridge.open("127.0.0.1", 0)
        try:
            with self.assertRaises(InvalidStatus) as refused:
                async with connect(f"ws://127.0.0.1:{bridge.port}/ws", origin="http://evil.example"):
                    pass
            self.assertEqual(refused.exception.response.status_code, 403)
        finally:
            await bridge.close()

    async def test_static_page_and_ws_frames_share_one_port(self):
        from websockets.asyncio.client import connect

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "index.html").write_text("<title>wb</title>")
            bridge = support.bridge(ui_root=root)
            await bridge.open("127.0.0.1", 0)
            try:
                page = await asyncio.to_thread(self._get, bridge.port)
                self.assertIn(b"200", page.split(b"\r\n", 1)[0])
                self.assertTrue(page.endswith(b"<title>wb</title>"))

                async with connect(f"ws://127.0.0.1:{bridge.port}/ws") as connection:
                    replay = json.loads(await asyncio.wait_for(connection.recv(), 2))
                    self.assertIsInstance(replay, list)
                    self.assertEqual(replay[0]["topic"], "topo")
                    # Connect-time session state rides the fresh topo.
                    self.assertTrue(replay[0]["data"]["bridge"])
                    self.assertEqual(replay[0]["data"]["session"], SessionState().as_dict())

                    # A flush may put other frames ahead of the answer, so it is found, not indexed.
                    await connection.send(
                        '{"topic":"nonesuch","data":{},"request_id":"smoke:1"}'
                    )
                    await self.until(
                        connection,
                        {
                            "event": "uplink-rejected",
                            "reason": "unknown uplink topic: 'nonesuch'",
                        },
                    )

                    await connection.send(
                        '{"topic":"halt","data":{"cmd":"stop"},"request_id":"smoke:2"}'
                    )
                    await self.until(
                        connection,
                        {"event": "uplink-rejected", "reason": "halt: session is idle"},
                    )
            finally:
                await bridge.close()

class VerifyObservationTest(unittest.IsolatedAsyncioTestCase):
    """A verify run the bridge serves is a machine like any other: readable
    while it is judged, sealed when it ends, and its memory gone with it."""

    @staticmethod
    def _run_verify(seen):
        def run_verify(scenario, _stream, _on_step, _on_spawn, handlers=None) -> spawn.Run:
            seen["command"] = scenario.command
            seen["handlers"] = None if handlers is None else sorted(handlers)
            return spawn.Run(expect.VerificationResult(), spawn.OutputCapture(None))

        return run_verify

    async def _served(self, scenario, demo):
        seen: dict = {}
        with tempfile.TemporaryDirectory() as directory:
            deps = Deps(
                prepare=lambda target, _into: Prepared(scenario, {"demo": target.demo}),
                launch=lambda _command: None,
                run_verify=self._run_verify(seen),
            )
            session = Session(store(), deps, Surfaces(Path(directory)))
            await session.select(Target(demo=demo, verify=True))
        return seen

    async def test_a_scenario_gets_surfaces_and_handlers(self):
        seen = await self._served(
            expect.Scenario(
                label="demo",
                phase=1,
                command=("qemu-system-aarch64", "-machine", "virt", "-m", "1024"),
                timeout_seconds=5,
                steps=({"pattern": "ready"},),
            ),
            "01_hello",
        )

        self.assertIn("memory-backend=wbram", " ".join(seen["command"]))
        self.assertEqual(seen["handlers"], ["command", "event", "observe", "walk"])

    def verifying(self, run_verify, *, view: observe.View | None = None) -> Bridge:
        """A bridge whose scenario is `run_verify`, on a run's own directory."""
        run = Surfaces(Path(self.enterContext(tempfile.TemporaryDirectory())))
        command = ("qemu", "-machine", "virt", "-m", "1")
        scenario = expect.Scenario(
            label="demo", phase=1, command=command, timeout_seconds=5, steps=(), elf=run.image_path
        )
        deps = Deps(
            prepare=lambda target, _into: Prepared(scenario, {"demo": target.demo}, view), run_verify=run_verify
        )
        bridge = Bridge(ui_root=support.NOWHERE, surfaces=run, deps=deps)
        bridge.store.drain()
        return bridge

    async def test_its_trace_is_followed_while_it_is_judged_and_sealed_before_the_outcome(self):
        region = Region(rings=1, capacity=8)
        self.addCleanup(region.cleanup)
        shm, drained = [], threading.Event()

        def run_verify(_scenario, _stream, on_step, *_rest) -> spawn.Run:
            for ts in range(3):
                region.emit(0, ts=ts, code=events.BY_ID["trap"].code)
            shm[0].write_bytes(bytes(region.buffer))
            self.assertTrue(drained.wait(5), "nobody read the rings of a machine being judged")
            on_step(expect.StepResult(0, "pattern", "ready", 0.1, 0.1, 4.9))
            return spawn.Run(expect.VerificationResult(), spawn.OutputCapture(None))

        bridge = self.verifying(run_verify)
        bridge._board = {"NOVA_BOARD_PHYS_RAM_BASE": RAM_BASE, "NOVA_BOARD_TRACE_PA": TRACE_PA,
                         "NOVA_BOARD_TRACE_SIZE": REGION_SIZE}
        shm.append(bridge.session.surfaces.shm_path)
        bridge.watch_machine()
        self.addAsyncCleanup(bridge.close)
        selecting = asyncio.create_task(bridge.session.select(Target(demo="d", verify=True)))
        while not len(bridge._history):
            self.assertFalse(selecting.done())
            await asyncio.sleep(0.01)
        drained.set()
        await selecting

        told = [frame["data"] for frame in bridge._connect_payload()[1:] if frame["topic"] in ("life", "verify")]
        order = [said.get("event") or said.get("phase") or said["subject"] for said in told]
        self.assertEqual([o for o in order if o in ("ready", "run-sealed", "verify-pass", "exited")],
                         ["ready", "run-sealed", "verify-pass", "exited"])

    async def test_its_state_is_polled_and_its_command_ring_left_alone(self):
        # A second turn of the loop: what it opens beside the readings is opened by the end of the first.
        polled, reads = threading.Event(), []

        class Provider:
            regimes: dict = {}
            observations = (Obs("sched.cpu", "nova::vcpu::g_sched"),)

            def read(self, _obs, *, live=True, since=None):
                del live, since
                reads.append(_obs)
                if len(reads) == 2:
                    polled.set()
                return snapshot.Reading({"n": 1})

            def close(self):
                pass

        def run_verify(*_args) -> spawn.Run:
            polled.wait(5)
            return spawn.Run(expect.VerificationResult(), spawn.OutputCapture(None))

        view = _image(observations.COMMAND_PAGE)
        view.symbols.extent_of = lambda _name: (0, 0)
        bridge = self.verifying(run_verify, view=view)
        self.addAsyncCleanup(bridge.close)
        with (
            mock.patch.object(snapshot, "open_provider", return_value=Provider()),
            mock.patch.object(commands, "Writer") as writer,
        ):
            bridge.watch_machine()
            await bridge.session.select(Target(demo="d", verify=True))
        self.assertTrue(polled.is_set(), "nobody polled a machine being judged")
        writer.assert_not_called()
        self.assertNotIn("command", bridge.store.topology)

    async def test_a_machine_that_ended_is_sealed_whole_and_its_memory_goes(self):
        for ended in (True, False):
            with self.subTest(ended=ended):
                bridge = self.verifying(lambda *_args, ended=ended: spawn.Run(
                    expect.VerificationResult(termination_succeeded=ended), spawn.OutputCapture(None)))
                sealed, memory = mock.Mock(), bridge.session.surfaces.shm_path
                bridge.session.on_run_end = sealed
                bridge.session.on_run_start = memory.touch
                await bridge.session.select(Target(demo="d", verify=True))
                sealed.assert_called_once_with(1, ended)
                self.assertEqual(memory.exists(), not ended)
                said = [frame["data"].get("event") for frame in bridge.store.drain() if frame["topic"] == "life"]
                self.assertEqual("stop-failed" in said, not ended)

    async def test_a_machine_that_never_started_is_not_said_to_have_survived(self):
        never = expect.spawn_failure(OSError("no such file"))
        bridge = self.verifying(lambda *_args: spawn.Run(never, spawn.OutputCapture(None)))
        await bridge.session.select(Target(demo="d", verify=True))
        said = [frame["data"].get("event") for frame in bridge.store.drain() if frame["topic"] == "life"]
        self.assertIn("verify-fail", said)
        self.assertNotIn("stop-failed", said)

    async def test_a_scenario_that_raised_seals_a_machine_nobody_saw_end(self):
        bridge = self.verifying(mock.Mock(side_effect=OSError("no pty left")))
        bridge.session.on_run_end = sealed = mock.Mock()
        await bridge.session.select(Target(demo="d", verify=True))
        sealed.assert_called_once_with(1, False)
        self.assertIs(bridge.session.state.phase, Phase.FAILED)
