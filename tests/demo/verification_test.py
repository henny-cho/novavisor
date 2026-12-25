import contextlib
import hashlib
import importlib.util
import io
import json
import os
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path
from typing import NamedTuple
from unittest import mock

from novakit.core import board, config
from novakit.image import abi, elfsym, observe
from novakit.machine import events
from novakit.services import (
    artifacts,
    demo,
    expect,
    manifest,
    report,
    spawn,
    surfaces,
    verify,
)
from tests.machine.trace_test import RAM_BASE, REGION_SIZE, TRACE_PA, Region
from tests.support import command_ring, run_dirs

# The guard a run that is not about the panic path carries.
FATAL = spawn.fatal_patterns(expects_panic=False)


class FakeTimeout(Exception):
    pass


class FakeEof(Exception):
    pass


class FakeClock:
    def __init__(self):
        self.value = 0.0

    def __call__(self):
        return self.value

    def advance(self, seconds):
        self.value += seconds


class FakeChild:
    def __init__(self, clock, actions=None, terminate_result=True, terminate_error=None):
        self.clock = clock
        self.actions = list(actions or [])
        self.events = []
        self.terminate_calls = []
        self.terminate_result = terminate_result
        self.terminate_error = terminate_error

    def expect(self, pattern, timeout):
        self.events.append(("expect", pattern, timeout))
        action = self.actions.pop(0) if self.actions else None
        if isinstance(action, BaseException):
            raise action
        if action is not None:
            self.clock.advance(action)

    def send(self, data):
        self.events.append(("send", data))

    def terminate(self, force=False):
        self.terminate_calls.append(force)
        if self.terminate_error is not None:
            raise self.terminate_error
        return self.terminate_result


class Ran(NamedTuple):
    """What one `run_scenario` left behind."""

    code: int | None
    console: str
    tail: Path
    diagnostics: dict


class ScenarioHarness(unittest.TestCase):
    """Driving `verify.run_scenario` against a stand-in child.

    Holds the setup the scenario tests share (fake pexpect, scenario, tail log, diagnostics), so
    each test states only what its child does and what it then asserts.
    """

    def observe(self, child=None, *, label, launch=None, steps=None,
                interrupt=False, clock=False) -> Ran:
        """Run one scenario and hand back what it wrote.

        `launch` replaces the spawn, for a launch that never yields a child; `interrupt` expects a
        KeyboardInterrupt to escape; `clock` makes the module's clock the child's, for durations.
        """

        def hand_over(*_args, **_kwargs):
            return child

        class FakePexpect:
            TIMEOUT = FakeTimeout
            EOF = FakeEof
            spawn = staticmethod(launch or hand_over)

        prepared = expect.Scenario(
            label=label,
            phase=0,
            command=("fake-qemu",),
            timeout_seconds=10,
            steps=tuple(steps or ({"pattern": "ready"},)),
        )
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        paths = report.ArtifactPaths(Path(directory.name)).verify_run(label, 1)
        console = io.StringIO()
        patches = [
            mock.patch.object(spawn, "_require_pexpect", return_value=FakePexpect),
            mock.patch.dict(os.environ, {"GITHUB_ACTIONS": "true"}),
            contextlib.redirect_stdout(io.StringIO()),
            contextlib.redirect_stderr(console),
        ]
        if clock:
            patches.append(mock.patch.object(spawn.time, "monotonic", side_effect=child.clock))

        code = None
        with contextlib.ExitStack() as opened:
            for patch in patches:
                opened.enter_context(patch)
            if interrupt:
                # Entered last, so it unwinds first and takes the escape
                # before the redirects come off.
                opened.enter_context(self.assertRaises(KeyboardInterrupt))
            code = verify.run_scenario(prepared, verify.Sink(paths=paths), scope="nova demo")
        return Ran(
            code,
            console.getvalue(),
            paths.tail,
            json.loads(paths.diagnostics.read_text()),
        )


class DemoRunnerVerificationTest(ScenarioHarness):
    def setUp(self):
        super().setUp()
        # These cases compose a command from a manifest, with no built
        # image behind the path. Which CPU runs it is read from the
        # image's own view and proven where that view is written.
        self.enterContext(
            mock.patch.object(artifacts, "runtime_cpu", return_value="cortex-a57"))

    def verify(self, child, steps, timeout=10):
        return expect.observe_output(
            child,
            steps,
            timeout,
            clock=child.clock,
            timeout_error=FakeTimeout,
            eof_error=FakeEof,
        )

    def test_the_run_attaches_what_its_config_assigns_where_the_header_puts_it(self):
        command = artifacts.build_qemu_cmd(
            Path("/tmp/novavisor.elf"), "15_dma_isolation", Path("/tmp/demo"), {"guests": []}, config.REPO / "configs" / "dma.yml"
        )
        machine = abi.read_defines(
            config.BOARD_DIR / "qemu_virt" / "machine.h", ["NOVA_BOARD_EDU_SLOT", "NOVA_BOARD_EDU_FUNCTION"]
        )

        self.assertIn("virt,virtualization=on,gic-version=3,iommu=smmuv3,highmem-ecam=off", command)
        self.assertIn("none", command)
        attached = [argument for argument in command if argument.startswith("edu,")]
        self.assertEqual(len(attached), 1)
        self.assertTrue(
            attached[0].endswith(f"addr={machine['NOVA_BOARD_EDU_SLOT']}.{machine['NOVA_BOARD_EDU_FUNCTION']}")
        )

    def test_a_config_without_devices_attaches_none(self):
        command = artifacts.build_qemu_cmd(
            Path("/tmp/novavisor.elf"), "demo", Path("/tmp/demo"), {"guests": []}, config.DEFAULT_CONFIG
        )

        self.assertFalse(any(argument.startswith("edu,") for argument in command))

    def test_a_device_without_a_qemu_model_is_refused(self):
        with mock.patch.dict(board._QEMU_MODELS, clear=True), self.assertRaises(SystemExit):  # noqa: SLF001
            board.devices(config.REPO / "configs" / "dma.yml")

    def test_embedded_qemu_command_omits_external_loader(self):
        command = artifacts.build_qemu_cmd(
            Path("/tmp/novavisor.elf"),
            "embedded",
            Path("/tmp/demo"),
            {
                "payload_mode": "embedded",
                "guests": [{
                    "name": "guest",
                    "binary": "guest.bin",
                    "load_addr": 0x50000000,
                    "entry": 0x50000000,
                    "memory_size": 0x100000,
                }],
            },
            config.DEFAULT_CONFIG,
        )

        self.assertFalse(any("loader,file=" in argument for argument in command))

    def test_embedded_payload_manifest_pins_binary_digest_and_placement(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            binary = root / "guest.bin"
            binary.write_bytes(b"guest image")
            manifest = {
                "payload_mode": "embedded",
                "guests": [{
                    "name": "guest",
                    "binary": "guest.bin",
                    "load_addr": 0x50000000,
                    "entry": 0x50000000,
                    "memory_size": 0x100000,
                }],
            }
            with (
                mock.patch.object(config, "BUILD_ROOT", root / "build"),
                mock.patch.object(
                    artifacts, "resolve_guest_binary", return_value=binary
                ),
            ):
                path = artifacts.prepare_payload_manifest(
                    "embedded", root, manifest
                )

            payload = json.loads(path.read_text())["payloads"][0]
            self.assertEqual(payload["binary"], str(binary))
            self.assertEqual(payload["load_pa"], 0x50000000)
            self.assertEqual(
                payload["sha256"], hashlib.sha256(b"guest image").hexdigest()
            )

    def test_scenario_deadline_bounds_each_pattern_wait(self):
        clock = FakeClock()
        child = FakeChild(clock, actions=[8.0, 1.0])

        result = self.verify(child, [
            {"pattern": "boot", "within_seconds": 9},
            {"pattern": "ready", "within_seconds": 100},
        ])

        self.assertTrue(result.ok)
        self.assertEqual(child.events[0], ("expect", "boot", 9.0))
        self.assertEqual(child.events[1], ("expect", "ready", 2.0))

    def test_expired_scenario_does_not_accept_a_buffered_match(self):
        clock = FakeClock()
        child = FakeChild(clock, actions=[10.0])

        result = self.verify(child, [
            {"pattern": "boot"},
            {"pattern": "late-but-buffered"},
        ])

        self.assertEqual(result.failure, "timeout")
        self.assertEqual(result.step, "/late-but-buffered/")
        self.assertEqual(child.events, [("expect", "boot", 10.0)])

    def test_pattern_returned_after_its_deadline_is_timeout(self):
        clock = FakeClock()
        child = FakeChild(clock, actions=[7.0])

        result = self.verify(child, [
            {"pattern": "late", "within_seconds": 6, "send": "must-not-send"},
        ])

        self.assertEqual(result.failure, "timeout")
        self.assertEqual(result.step, "/late/")
        self.assertEqual(result.elapsed_seconds, 7.0)
        self.assertEqual(result.remaining_seconds, 3.0)
        self.assertEqual(result.results, ())
        self.assertFalse(any(event[0] == "send" for event in child.events))

    def test_fatal_output_stops_waiting_and_terminates_qemu(self):
        class FatalChild(FakeChild):
            """Answers with the fatal line, found by name.

            Returning a fixed index would assert where the bands sit in
            the monitored list, which is the caller's business and not
            this test's.
            """

            def expect(self, patterns, timeout):
                self.events.append(("expect", patterns, timeout))
                self.clock.advance(0.5)
                return list(patterns).index(FATAL[0])

        clock = FakeClock()
        child = FatalChild(clock)
        result = expect.observe_output(
            child,
            [{"pattern": "guest-ready"}],
            120,
            clock=clock,
            timeout_error=FakeTimeout,
            eof_error=FakeEof,
            fatal_patterns=FATAL,
        )

        self.assertEqual(result.failure, "fatal")
        self.assertEqual(result.offender, FATAL[0])
        self.assertEqual(result.step, "/guest-ready/")
        self.assertEqual(result.elapsed_seconds, 0.5)
        self.assertEqual(child.terminate_calls, [True])

    def test_manifest_forbidden_output_stops_before_expected_pattern(self):
        class ForbiddenChild(FakeChild):
            def expect(self, patterns, timeout):
                self.events.append(("expect", patterns, timeout))
                self.clock.advance(0.25)
                return 0

        clock = FakeClock()
        child = ForbiddenChild(clock)
        forbidden = (r"\[dma\] VM 0 resumed generation 4",)
        result = expect.observe_output(
            child,
            [{"pattern": "dma lifecycle boot 3"}],
            20,
            clock=clock,
            timeout_error=FakeTimeout,
            eof_error=FakeEof,
            fatal_patterns=FATAL,
            forbidden_patterns=forbidden,
        )

        self.assertEqual(result.failure, "forbidden")
        self.assertEqual(result.offender, forbidden[0])
        self.assertEqual(result.step, "/dma lifecycle boot 3/")
        self.assertEqual(result.elapsed_seconds, 0.25)
        self.assertEqual(child.terminate_calls, [True])

    def test_manifest_forbid_patterns_are_shared_and_validated(self):
        demo_manifest = {"forbid": ["generation 4"]}
        self.assertEqual(
            manifest.manifest_pattern_list(demo_manifest, "forbid"),
            ("generation 4",),
        )
        for invalid in ("generation 4", [""], ["["]):
            with self.subTest(invalid=invalid):
                with self.assertRaises(SystemExit):
                    manifest.manifest_pattern_list({"forbid": invalid}, "forbid")

    def test_forbidden_output_after_last_expected_is_detected_during_drain(self):
        class BufferedForbiddenChild(FakeChild):
            def __init__(self, clock):
                super().__init__(clock)
                self.expect_calls = 0

            def expect(self, patterns, timeout):
                self.events.append(("expect", patterns, timeout))
                self.expect_calls += 1
                if self.expect_calls == 1:
                    return 1
                return 0

        clock = FakeClock()
        child = BufferedForbiddenChild(clock)
        forbidden = ("generation 4",)
        result = expect.observe_output(
            child,
            [{"pattern": "boot 3"}],
            20,
            clock=clock,
            timeout_error=FakeTimeout,
            eof_error=FakeEof,
            forbidden_patterns=forbidden,
        )

        self.assertEqual(result.failure, "forbidden")
        self.assertEqual(result.offender, forbidden[0])
        self.assertEqual(result.error, "after every step was carried out")
        self.assertEqual(child.terminate_calls, [True])

    def test_clean_eof_after_last_expected_preserves_success(self):
        class CleanChild(FakeChild):
            def __init__(self, clock):
                super().__init__(clock)
                self.expect_calls = 0

            def expect(self, patterns, timeout):
                self.events.append(("expect", patterns, timeout))
                self.expect_calls += 1
                return 1

        child = CleanChild(FakeClock())
        result = expect.observe_output(
            child,
            [{"pattern": "boot 3"}],
            20,
            clock=child.clock,
            timeout_error=FakeTimeout,
            eof_error=FakeEof,
            forbidden_patterns=("generation 4",),
        )

        self.assertTrue(result.ok)
        self.assertEqual(child.terminate_calls, [True])

    def test_send_occurs_only_after_its_pattern_matches(self):
        clock = FakeClock()
        child = FakeChild(clock)

        result = self.verify(child, [
            {"pattern": "login:", "send": "root\n"},
            {"pattern": "#", "send": "nova-mixed\n"},
        ])

        self.assertTrue(result.ok)
        self.assertEqual(child.events, [
            ("expect", "login:", 10.0),
            ("send", "root\n"),
            ("expect", "#", 10.0),
            ("send", "nova-mixed\n"),
        ])

        timed_out = FakeChild(FakeClock(), actions=[FakeTimeout()])
        result = self.verify(timed_out, [{"pattern": "login:", "send": "root\n"}])
        self.assertEqual(result.failure, "timeout")
        self.assertFalse(any(event[0] == "send" for event in timed_out.events))

    def test_child_is_terminated_on_all_exit_paths(self):
        cases = [
            ("success", [], None),
            ("timeout", [FakeTimeout()], "timeout"),
            ("eof", [FakeEof()], "eof"),
            ("exception", [RuntimeError("boom")], "exception"),
        ]

        for name, actions, failure in cases:
            with self.subTest(name=name):
                child = FakeChild(FakeClock(), actions=actions)
                result = self.verify(child, [{"pattern": "ready"}])
                self.assertEqual(result.failure, failure)
                self.assertEqual(child.terminate_calls, [True])

    def test_child_is_terminated_when_initial_clock_read_fails(self):
        class FailingClock:
            def __call__(self):
                raise RuntimeError("clock failed")

        child = FakeChild(FailingClock())
        result = self.verify(child, [{"pattern": "ready"}])
        self.assertEqual(result.failure, "exception")
        self.assertEqual(result.error, "RuntimeError: clock failed")
        self.assertEqual(child.terminate_calls, [True])

    def test_step_diagnostics_record_timing(self):
        clock = FakeClock()
        child = FakeChild(clock, actions=[2.0, 3.0])
        carried = []

        result = expect.observe_output(
            child,
            [{"pattern": "boot"}, {"pattern": "ready"}],
            10,
            clock=clock,
            timeout_error=FakeTimeout,
            eof_error=FakeEof,
            on_step=carried.append,
        )

        self.assertTrue(result.ok)
        self.assertEqual(carried, list(result.results))
        self.assertEqual(carried[0], expect.StepResult(1, "pattern", "boot", 2.0, 2.0, 8.0))
        self.assertEqual(carried[1], expect.StepResult(2, "pattern", "ready", 5.0, 3.0, 5.0))

    def test_timeout_diagnostics_include_elapsed_and_scenario_remaining(self):
        class TimedTimeoutChild(FakeChild):
            def expect(self, pattern, timeout):
                self.events.append(("expect", pattern, timeout))
                self.clock.advance(timeout)
                raise FakeTimeout()

        clock = FakeClock()
        child = TimedTimeoutChild(clock)
        result = self.verify(
            child,
            [{"pattern": "load-done", "within_seconds": 6}],
            timeout=10,
        )

        self.assertEqual(result.failure, "timeout")
        self.assertEqual(result.step, "/load-done/")
        self.assertEqual(result.wait_seconds, 6.0)
        self.assertEqual(result.elapsed_seconds, 6.0)
        self.assertEqual(result.remaining_seconds, 4.0)

    def test_termination_failure_is_a_separate_verification_error(self):
        returned_false = FakeChild(FakeClock(), terminate_result=False)
        result = self.verify(returned_false, [{"pattern": "ready"}])
        self.assertIsNone(result.failure)
        self.assertFalse(result.ok)
        self.assertFalse(result.termination_succeeded)
        self.assertEqual(result.termination_error, "terminate(force=True) returned false")

        raised = FakeChild(FakeClock(), terminate_error=OSError("kill failed"))
        result = self.verify(raised, [{"pattern": "ready"}])
        self.assertFalse(result.ok)
        self.assertEqual(result.termination_error, "OSError: kill failed")

    def test_keyboard_interrupt_preserves_diagnostics_then_propagates(self):
        child = FakeChild(FakeClock(), actions=[KeyboardInterrupt()])
        ran = self.observe(child, label="interrupt", interrupt=True)

        self.assertEqual(ran.diagnostics["failure"]["kind"], "interrupted")
        self.assertEqual(ran.diagnostics["termination"], {
            "attempted": True,
            "succeeded": True,
            "error": "",
        })
        self.assertEqual(child.terminate_calls, [True])

    def test_failure_capture_keeps_only_the_recent_32_kib_of_utf8(self):
        capture = spawn.OutputCapture(None)
        discarded = "discarded-prefix:"
        payload = discarded + ("한" * (40 * 1024)) + "recent-tail"

        capture.write(payload)

        expected = payload.encode("utf-8")[-32 * 1024:].decode("utf-8", errors="ignore")
        self.assertLessEqual(len(capture.tail.encode("utf-8")), 32 * 1024)
        self.assertEqual(capture.tail, expected)
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            spawn.print_tail(capture, scope="nova demo")
        self.assertNotIn(discarded, stderr.getvalue())
        self.assertIn("recent-tail", stderr.getvalue())

    def test_repeat_runs_all_attempts_and_records_elapsed_time(self):
        clock = FakeClock()
        outcomes = [
            (1.5, 0),
            (2.0, 1),
            (0.25, RuntimeError("broken")),
            (0.5, SystemExit("missing image")),
        ]
        reported = []

        def verify_once(_number):
            elapsed, outcome = outcomes.pop(0)
            clock.advance(elapsed)
            if isinstance(outcome, BaseException):
                raise outcome
            return outcome

        attempts = expect.run_repeated(
            4,
            verify_once,
            clock=clock,
            on_attempt=reported.append,
        )

        self.assertEqual(
            [attempt.status for attempt in attempts],
            ["pass", "fail", "fail", "fail"],
        )
        self.assertEqual(
            [attempt.elapsed_seconds for attempt in attempts],
            [1.5, 2.0, 0.25, 0.5],
        )
        self.assertEqual(attempts[2].error, "RuntimeError: broken")
        self.assertEqual(attempts[3].error, "SystemExit: missing image")
        self.assertEqual(reported, attempts)

    def test_repeat_summary_is_durable_after_each_attempt(self):
        attempt = expect.RepeatAttempt(1, "fail", 2.125, "RuntimeError: broken")
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "summary.csv"

            report.initialize_repeat_summary(path)
            report.append_repeat_summary(path, attempt)

            self.assertEqual(path.read_text().splitlines(), [
                "run,status,elapsed_seconds,error",
                "1,fail,2.125,RuntimeError: broken",
            ])

    def test_unexpected_process_error_preserves_bounded_tail(self):
        class LoggingFailureChild(FakeChild):
            def expect(self, pattern, timeout):
                del pattern, timeout
                self.logfile_read.write(
                    "[vm_power] VM 1 restored 4096/134217728 bytes in 17 ms\n"
                    + "discarded:"
                    + ("한" * (40 * 1024))
                    + "recent"
                )
                raise RuntimeError("expect failed")

        child = LoggingFailureChild(FakeClock())
        ran = self.observe(child, label="attempt")

        self.assertEqual(ran.code, 1)
        tail = ran.tail.read_text()
        self.assertLessEqual(len(tail.encode("utf-8")), 32 * 1024)
        self.assertNotIn("discarded:", tail)
        self.assertTrue(tail.endswith("recent"))
        self.assertEqual(child.terminate_calls, [True])
        self.assertEqual(ran.diagnostics["failure"]["kind"], "exception")
        self.assertEqual(
            ran.diagnostics["failure"]["error"],
            "RuntimeError: expect failed",
        )
        self.assertIn("raise RuntimeError", ran.diagnostics["failure"]["traceback"])
        self.assertEqual(ran.diagnostics["termination"], {
            "attempted": True,
            "succeeded": True,
            "error": "",
        })

    def test_timeout_and_cleanup_interrupt_share_console_and_diagnostics(self):
        class TimeoutChild(FakeChild):
            def expect(self, pattern, timeout):
                del pattern
                self.clock.advance(timeout)
                self.logfile_read.write("waiting for guest\n")
                raise FakeTimeout()

        child = TimeoutChild(
            FakeClock(),
            terminate_error=KeyboardInterrupt(),
        )
        ran = self.observe(
            child,
            label="timeout",
            steps=({"pattern": "ready", "within_seconds": 6},),
            interrupt=True,
            clock=True,
        )

        self.assertIn("timeout waiting for /ready/", ran.console)
        self.assertIn("QEMU cleanup: KeyboardInterrupt", ran.console)
        self.assertEqual(ran.diagnostics["failure"]["kind"], "timeout")
        self.assertEqual(
            ran.diagnostics["failure"]["step"], {"kind": "pattern", "subject": "ready"}
        )
        self.assertEqual(ran.diagnostics["failure"]["elapsed_seconds"], 6.0)
        self.assertEqual(ran.diagnostics["failure"]["remaining_seconds"], 4.0)
        self.assertEqual(ran.diagnostics["termination"], {
            "attempted": True,
            "succeeded": False,
            "error": "KeyboardInterrupt",
        })

    def test_spawn_failure_is_recorded_without_stopping_the_suite(self):
        def spawn_fails(*_args, **_kwargs):
            raise OSError("spawn failed")

        ran = self.observe(label="spawn", launch=spawn_fails)

        self.assertEqual(ran.code, 1)
        self.assertEqual(ran.diagnostics["failure"]["kind"], "spawn")
        self.assertEqual(ran.diagnostics["failure"]["error"], "OSError: spawn failed")
        self.assertIn("raise OSError", ran.diagnostics["failure"]["traceback"])
        self.assertEqual(ran.diagnostics["termination"], {
            "attempted": False,
            "succeeded": False,
            "error": "not attempted: process was not started",
        })


@unittest.skipUnless(importlib.util.find_spec("pexpect"), "pexpect is not installed")
class InvalidOutputBytesTest(unittest.TestCase):
    def test_invalid_utf8_output_does_not_fail_the_drain(self):
        """Firmware console bytes are not guaranteed UTF-8: SMP cores
        interleave multibyte writes and a SIGKILL cuts them anywhere.
        The verifier must decode such output rather than turn a fully
        matched run into a post-termination exception."""
        scenario = expect.Scenario(
            label="demo",
            phase=1,
            command=("/bin/sh", "-c", "printf 'ok\\nabc\\342zz\\n'; sleep 5"),
            timeout_seconds=5,
            steps=({"pattern": "ok"},),
            forbidden_patterns=("NEVER",),
        )

        run = spawn.observe(scenario, stream=None)

        self.assertTrue(run.result.ok, run.result)

class QuietChild(FakeChild):
    """A console that never prints during a wait.

    `expect` burns the timeout it was handed and raises, which is what a
    real child does when nothing arrives — and what makes a poll loop
    driven by a fake clock terminate.
    """

    def expect(self, patterns, timeout):
        self.events.append(("expect", patterns, timeout))
        self.clock.advance(timeout)
        raise FakeTimeout()


def satisfied_after(polls: int):
    """A handler carried out on the n-th look."""

    def handler(_step):
        looks = {"n": 0}

        def poll():
            looks["n"] += 1
            return expect.CARRIED if looks["n"] >= polls else expect.PENDING

        return poll

    return handler


class HandledStepTest(unittest.TestCase):
    """Steps that are not console patterns: dispatch, guard, and reporting."""

    def carry(self, child, steps, handlers, **kwargs):
        return expect.observe_output(
            child,
            steps,
            kwargs.pop("timeout", 10),
            clock=child.clock,
            timeout_error=FakeTimeout,
            eof_error=FakeEof,
            handlers=handlers,
            poll_seconds=0.5,
            **kwargs,
        )

    def test_every_kind_is_dispatched_by_its_key(self):
        clock = FakeClock()
        child = QuietChild(clock)
        seen = []

        def record(kind):
            def handler(step):
                seen.append((kind, step[kind]))
                return lambda: expect.CARRIED

            return handler

        result = self.carry(
            child,
            [
                {"observe": "smmu.stream"},
                {"event": "smmu.attach"},
                {"command": "stop 0"},
            ],
            {kind: record(kind) for kind in ("observe", "event", "command")},
        )

        self.assertTrue(result.ok)
        self.assertEqual(
            seen, [("observe", "smmu.stream"), ("event", "smmu.attach"), ("command", "stop 0")]
        )
        self.assertEqual(
            [(step.kind, step.subject) for step in result.results],
            [("observe", "smmu.stream"), ("event", "smmu.attach"), ("command", "stop 0")],
        )

    def test_a_step_with_no_handler_fails_loudly(self):
        clock = FakeClock()
        result = self.carry(QuietChild(clock), [{"observe": "smmu.stream"}], {})

        self.assertEqual(result.failure, "exception")
        self.assertEqual(result.step, "observe smmu.stream")
        self.assertIn("no handler for a observe step", result.error)

    def test_a_step_that_never_settles_times_out_naming_itself(self):
        clock = FakeClock()
        child = QuietChild(clock)

        result = self.carry(
            child,
            [{"observe": "smmu.stream", "within_seconds": 2}],
            {"observe": lambda _step: lambda: expect.PENDING},
        )

        self.assertEqual(result.failure, "timeout")
        self.assertEqual(result.step, "observe smmu.stream")
        self.assertEqual(result.wait_seconds, 2.0)

    def test_a_handler_reporting_a_reason_carries_it_into_the_failure(self):
        clock = FakeClock()
        result = self.carry(
            QuietChild(clock),
            [{"observe": "smmu.stream"}],
            {"observe": lambda _step: lambda: expect.step_failed("state=abort, wanted translate")},
        )

        self.assertEqual(result.failure, "exception")
        self.assertEqual(result.step, "observe smmu.stream")
        self.assertEqual(result.error, "state=abort, wanted translate")

    def test_forbidden_output_during_a_handled_wait_still_stops_the_run(self):
        """The guard is why the drain exists, not a side effect of it."""

        class ForbiddenDuringWait(QuietChild):
            def expect(self, patterns, timeout):
                self.events.append(("expect", patterns, timeout))
                self.clock.advance(timeout)
                return list(patterns).index(forbidden[0])

        clock = FakeClock()
        forbidden = (r"\[dma\] VM 0 resumed generation 4",)
        child = ForbiddenDuringWait(clock)

        result = self.carry(
            child,
            [{"observe": "smmu.stream", "within_seconds": 5}],
            {"observe": satisfied_after(3)},
            forbidden_patterns=forbidden,
        )

        self.assertEqual(result.failure, "forbidden")
        self.assertEqual(result.offender, forbidden[0])
        self.assertEqual(result.step, "observe smmu.stream")

    def test_the_console_is_read_while_a_handled_step_waits(self):
        """An unread pty stops a talkative guest on its next write."""
        clock = FakeClock()
        child = QuietChild(clock)

        result = self.carry(
            child,
            [{"observe": "smmu.stream", "within_seconds": 5}],
            {"observe": satisfied_after(4)},
        )

        self.assertTrue(result.ok)
        self.assertEqual(len([e for e in child.events if e[0] == "expect"]), 3)


class RunSurfacesTest(unittest.TestCase):
    """Every run given surfaces is launched one way, and leaves them with no machine."""

    SCENARIO = expect.Scenario(
        label="console",
        phase=0,
        command=("qemu", "-machine", "virt", "-m", "1"),
        timeout_seconds=10,
        steps=({"pattern": "ready"},),
    )

    def launched(self, opened: surfaces.Surfaces | None) -> dict:
        """What reaches the launch, which is then stopped there."""
        seen = {}

        def remember(scenario, **kwargs):
            seen.update(command=" ".join(scenario.command), handlers=kwargs["handlers"])
            if opened is not None:
                seen["left"] = opened.shm_path.exists()
                opened.shm_path.touch()
            raise RuntimeError("stop here: the launch is what this test wants")

        with mock.patch.object(spawn, "observe", side_effect=remember), self.assertRaises(RuntimeError):
            verify.run_scenario(self.SCENARIO, verify.Sink(), scope="test", opened=opened)
        return seen

    def test_a_console_scenarios_machine_can_be_read_too(self):
        opened = surfaces.Surfaces(Path(self.enterContext(tempfile.TemporaryDirectory())))
        opened.shm_path.touch()  # an earlier attempt's
        seen = self.launched(opened)
        self.assertIn("memory-backend=wbram", seen["command"])
        self.assertIn(str(opened.shm_path), seen["command"])
        self.assertEqual(sorted(seen["handlers"]), ["command", "event", "observe", "walk"])
        self.assertFalse(seen["left"], "no machine starts beside another's memory")
        self.assertFalse(opened.shm_path.exists(), "and its own goes even when the run raises")

    def test_a_run_without_surfaces_is_read_by_its_console_alone(self):
        self.assertEqual(self.launched(None), {"command": "qemu -machine virt -m 1", "handlers": None})

    def test_a_run_without_surfaces_is_not_started_to_read_its_machine(self):
        scenario = replace(self.SCENARIO, steps=({"pattern": "ready"}, {"observe": "smmu.stream"}))
        with mock.patch.object(spawn, "observe") as launch, self.assertRaisesRegex(SystemExit, "smmu.stream"):
            verify.run_scenario(scenario, verify.Sink(), scope="test")
        launch.assert_not_called()


class KeptMachineTest(unittest.TestCase):
    """A failed run leaves the image it booted and the records its machine still held."""

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        (self.root / "run").mkdir()
        self.opened = surfaces.Surfaces(self.root / "run")
        self.opened.image_path.write_text("booted")
        self.paths = report.ArtifactPaths(self.root / "kept")
        self.paths.initialize()

    def failed(self, ram: bytes | None) -> tuple[report.RunPaths, str]:
        """A run whose machine left `ram` behind and then failed, and what the terminal was told."""
        def observe(*_args, **_kwargs):
            if ram is not None:
                self.opened.shm_path.write_bytes(ram)
            return spawn.Run(expect.VerificationResult(failure=expect.FailureKind.EOF), spawn.OutputCapture(None))

        paths, said = self.paths.verify_run("d", 1), io.StringIO()
        platform = {"NOVA_BOARD_PHYS_RAM_BASE": RAM_BASE, "NOVA_BOARD_TRACE_PA": TRACE_PA,
                    "NOVA_BOARD_TRACE_SIZE": REGION_SIZE}
        with (
            mock.patch.object(spawn, "observe", side_effect=observe),
            mock.patch.object(verify.hardware, "platform", return_value=platform),
            contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(said),
        ):
            code = verify.run_scenario(RunSurfacesTest.SCENARIO, verify.Sink(paths=paths), scope="t", opened=self.opened)
        self.assertEqual(code, 1)
        self.assertFalse(self.opened.shm_path.exists())
        return paths, said.getvalue()

    def rings(self) -> bytes:
        """The RAM of a machine whose rings hold three traps."""
        region = Region(rings=1, capacity=8)
        self.addCleanup(region.cleanup)
        for ts in range(3):
            region.emit(0, ts=ts, code=events.BY_ID["trap"].code)
        return bytes(region.buffer)

    def test_its_records_are_kept_as_the_terminal_prints_them(self):
        paths, said = self.failed(self.rings())
        self.assertEqual(paths.image.read_text(), "booted")
        kept = paths.trace.read_text().splitlines()
        self.assertIn("records 3", kept[0])
        self.assertEqual(sum("cpu0 trap" in line for line in kept), 3)
        self.assertNotIn("evidence:", said)

    def test_a_machine_without_rings_leaves_the_rest_and_no_empty_file(self):
        paths, said = self.failed(bytes(TRACE_PA - RAM_BASE + REGION_SIZE))
        self.assertTrue(paths.image.is_file() and paths.tail.is_file() and paths.diagnostics.is_file())
        self.assertFalse(paths.trace.exists())
        self.assertIn("[t] evidence:", said)

    def test_evidence_that_cannot_be_kept_costs_neither_the_rest_nor_the_failure(self):
        run = self.paths.verify_run("d", 1)
        for lost in (run.tail, run.diagnostics, run.trace, run.image):
            with self.subTest(lost=lost.name):
                self.paths.initialize()
                if lost is run.image:
                    self.opened.image_path.unlink()
                else:
                    lost.mkdir()  # a name that cannot be written to
                paths, said = self.failed(self.rings())
                left = [path for path in (paths.tail, paths.diagnostics, paths.trace, paths.image) if path.is_file()]
                self.assertEqual(len(left), 3, said)
                self.assertIn("EOF before", said)
                self.assertEqual(said.count("evidence:"), 1)
                if lost.is_dir():
                    lost.rmdir()


class VariantsTest(unittest.TestCase):
    """A demo of two variants, verified and soaked: each boots the image built for it, one machine at a time."""

    def setUp(self):
        self.shm = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.kept = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(run_dirs.under(self.shm))
        self.ran: list[tuple] = []
        self.fails = ""  # the variant that does
        variants = {"enabled": True, "variants": [{"name": "one"}, {"name": "two"}]}
        for patch in (
            mock.patch.object(demo.manifest, "load_manifest", return_value=(None, variants)),
            mock.patch.object(demo.artifacts, "build_demos"),
            mock.patch.object(demo.artifacts, "scenario_for", side_effect=self.scenario_for),
            mock.patch.object(demo.report, "append_github_summary"),
            mock.patch.object(spawn, "observe", side_effect=self.observe),
            contextlib.redirect_stdout(io.StringIO()),
            contextlib.redirect_stderr(io.StringIO()),
        ):
            self.enterContext(patch)

    @staticmethod
    def scenario_for(_name, _manifest, variant, *, into, **_built):
        into.write_text(variant["name"])
        observe.artifact_of(into).write_text("{}")
        return replace(RunSurfacesTest.SCENARIO, label=variant["name"], elf=into)

    def observe(self, scenario, **_kwargs):
        Path(scenario.command[-3].split("mem-path=")[1].split(",")[0]).touch()
        self.ran.append((scenario.label, scenario.elf.read_text(), len(list(self.shm.glob("*/guest-ram")))))
        failure = expect.FailureKind.EOF if scenario.label == self.fails else None
        return spawn.Run(expect.VerificationResult(failure=failure), spawn.OutputCapture(None))

    def left(self) -> dict[str, str]:
        """The files beside the bundle, and what the images hold."""
        return {path.name: path.read_text() if path.suffix == ".elf" else "" for path in self.kept.iterdir() if path.is_file()}

    def test_a_soak_builds_each_once_and_one_machines_memory_is_there_at_a_time(self):
        self.assertEqual(demo.soak("d", 2), 0)
        self.assertEqual(self.ran, [("one", "one", 1), ("two", "two", 1)] * 2)
        self.assertEqual(list(self.shm.iterdir()), [])

    def test_a_soak_keeps_the_image_that_failed_once_and_each_attempts_own_files(self):
        self.fails = "two"
        self.assertEqual(demo.soak("d", 2, artifact_dir=self.kept), 1)
        self.assertEqual(self.left(), {
            "variant-02.elf": "two", "variant-02.observe.json": "",
            **{f"attempt-{attempt}-variant-02.{kind}": "" for attempt in ("01", "02")
               for kind in ("qemu-tail.log", "diagnostics.json")},
        })
        self.assertTrue((self.kept / "evidence" / "sha256sums.txt").is_file())

    def test_a_verification_keeps_the_image_that_failed_and_stops_there(self):
        self.fails = "one"
        self.assertEqual(demo.verify_one("d", self.kept), 1)
        self.assertEqual([label for label, *_ in self.ran], ["one"])
        self.assertEqual(self.left(), {
            "d-variant-01.elf": "one", "d-variant-01.observe.json": "",
            "d-variant-01.qemu-tail.log": "", "d-variant-01.diagnostics.json": "",
        })


class StepAnchorTest(unittest.TestCase):
    """Where a scenario divides what has happened from what it still waits for.

    Only trace records can draw that line: console output reaches this process by another route,
    so a console line cannot place a record in time.
    """

    class FakeMachine:
        """Enough of a machine to exercise the anchor.

        The real one reads a mapped ring; what a step does with what it
        finds there is the same either way.
        """

        def __init__(self, decoded):
            self._decoded = list(decoded)
            self._anchor = 0
            self.issued = []

        def after_anchor(self):
            for index in range(self._anchor, len(self._decoded)):
                yield index, self._decoded[index]

        def anchor_at(self, index):
            self._anchor = max(self._anchor, index)

        def records(self):
            return self._decoded

        def writer(self):
            machine = self

            class Writer:
                @staticmethod
                def as_dict():
                    return {"ops": [{"name": "start", "code": 6, "args": [{}]}]}

                @staticmethod
                def issue(op, *args):
                    machine.issued.append((op, args))

            return Writer

    def test_a_second_event_step_looks_past_the_first(self):
        from novakit.services import steps

        machine = self.FakeMachine([
            {"event": "smmu.attach", "stream": 16},   # at boot
            {"event": "smmu.attach", "stream": 16},   # after recovery
        ])
        handler = steps.event_handler(machine)

        self.assertEqual(handler({"event": "smmu.attach"})(), expect.CARRIED)
        self.assertEqual(handler({"event": "smmu.attach"})(), expect.CARRIED)
        # Two in the run, two claimed, nothing left to claim a third.
        self.assertEqual(handler({"event": "smmu.attach"})(), expect.PENDING)

    def test_the_fault_first_makes_the_attach_mean_recovery(self):
        from novakit.services import steps

        machine = self.FakeMachine([
            {"event": "smmu.attach", "stream": 16},
            {"event": "smmu.fault", "stream": 16},
            {"event": "smmu.attach", "stream": 16},
        ])
        handler = steps.event_handler(machine)

        self.assertEqual(handler({"event": "smmu.fault"})(), expect.CARRIED)
        # The one left is the re-attach, not the one the run booted with.
        self.assertEqual(handler({"event": "smmu.attach"})(), expect.CARRIED)
        self.assertEqual(handler({"event": "smmu.attach"})(), expect.PENDING)

    def test_a_command_anchors_where_it_was_issued_not_where_it_answered(self):
        """EL2 emits a verdict after carrying the command out, so the
        records a command caused are older than its answer."""
        from novakit.services import steps

        machine = self.FakeMachine([
            {"event": "smmu.attach", "stream": 16},   # at boot
        ])
        poll = steps.command_handler(machine)({"command": "start 0"})

        self.assertEqual(poll(), expect.PENDING)  # issues, anchors here
        machine._decoded += [
            {"event": "smmu.attach", "stream": 16},                   # the effect
            {"event": "command", "op": "start", "result": "ok"},      # the answer
        ]
        self.assertEqual(poll(), expect.CARRIED)

        attach = steps.event_handler(machine)({"event": "smmu.attach"})
        self.assertEqual(attach(), expect.CARRIED)


class ObservationStepTest(unittest.TestCase):
    def test_a_publication_in_progress_is_retried(self):
        from novakit.image import elfsym
        from novakit.services import steps

        class Machine:
            def __init__(self):
                self.reads = 0

            def reading(self, _topic):
                self.reads += 1
                if self.reads == 1:
                    raise elfsym.TornRead("publisher is inside the window")
                return {"state": "translate"}

        poll = steps.handlers_for(Machine())["observe"](
            {"observe": "smmu.stream", "equals": {"state": "translate"}}
        )

        self.assertEqual(poll(), expect.PENDING)
        self.assertEqual(poll(), expect.CARRIED)


class NamedByDemosTest(unittest.TestCase):
    """What the demos hold a run to and ask of it, read off the steps of every variant."""

    DEMOS = [
        ("plain", {"steps": [{"pattern": "ready"}, {"observe": "sched.slots"}, {"command": "stop 2"}]}),
        ("varied", {"variants": [{"steps": [{"event": "trap"}, {"command": "mark 7"}]}, {"steps": [{"walk": "vm1"}]}, {}]}),
    ]

    def setUp(self):
        self.enterContext(mock.patch.object(manifest, "iter_demos", return_value=self.DEMOS))

    def test_an_observation_an_event_and_the_bank_a_walk_roots_in_are_asserted(self):
        self.assertEqual(manifest.asserted_names(), {"sched.slots", "trap", "ctx.el1"})

    def test_an_issued_command_is_its_opcode(self):
        self.assertEqual(manifest.issued_ops(), {"stop", "mark"})


class TerminalCommandTest(unittest.TestCase):
    """The hand-driven twin of a `command` step. It shares the step's
    issuing and verdict reading, so what is tested here is the loop and
    what it hands back to a shell."""

    def machine_with(self, ops, records):
        anchor = {"at": 0}

        class Writer:
            @staticmethod
            def as_dict():
                return {"ops": [{"name": name, "code": code, "args": [{}]} for code, name in enumerate(ops)]}

            @staticmethod
            def issue(*_args):
                records.append({"event": "command", "op": ops[0], "result": "range"})

        class Machine:
            @staticmethod
            def writer():
                return Writer

            @staticmethod
            def records():
                return records

            @staticmethod
            def anchor_at(index):
                anchor["at"] = index

            @staticmethod
            def after_anchor():
                for index in range(anchor["at"], len(records)):
                    yield index, records[index]

        return Machine

    def test_the_verdict_comes_back_as_the_machines_own_result_name(self):
        from novakit.services import steps

        machine = self.machine_with(["stop"], [])

        answer, said = steps.carry_out(machine, "stop 7", 1.0, lambda _s: None)

        self.assertEqual(answer, "range")
        self.assertEqual(said, "stop 7 -> range")

    def test_what_is_no_command_is_refused_and_nothing_is_written(self):
        from novakit.services import steps

        ring = command_ring.Machine(self.enterContext(tempfile.TemporaryDirectory()))
        writer = ring.writer()
        self.addCleanup(writer.close)
        machine = mock.Mock(**{"records.return_value": [], "writer.return_value": writer})
        for text, why in (
            ("bogus 0", "offers no bogus command (it offers mark, slice, spi)"),
            ("", "offers no empty command (it offers mark, slice, spi)"),
            ("spi 0", "spi takes 2 argument(s), not 1"),
            ("mark 0 1", "mark takes 1 argument(s), not 2"),
            ("mark one", "mark takes numbers, not one"),
            ("mark -1", "must be 0..0xffffffffffffffff, not -1"),
        ):
            with self.subTest(text=text):
                answer, said = steps.carry_out(machine, text, 1.0, lambda _s: None)
                step = steps.command_handler(machine)({"command": text})()

                self.assertEqual(answer, "")
                self.assertIn(why, said)
                self.assertIn(why, step.error)
        self.assertEqual(ring.widx, 0)

    def test_an_image_composed_without_the_ring_is_refused_at_once(self):
        """Its symbols name no command page, so no wait would bring one."""
        from novakit.services import steps

        machine = steps.Machine(surfaces.Surfaces(Path("run")))
        slept = []
        with mock.patch.object(machine, "view", return_value=observe.View({}, elfsym.SymbolTable({}))):
            answer, said = steps.carry_out(machine, "stop 0", 1.0, slept.append)

        self.assertEqual((answer, said), ("", "this image publishes no command page"))
        self.assertFalse(slept)

    def test_waiting_out_a_ring_that_never_appears_says_so(self):
        from novakit.machine import regions
        from novakit.services import steps

        class Silent:
            @staticmethod
            def writer():
                raise regions.NotYet("no command ring on this page")

        slept = []
        answer, said = steps.carry_out(Silent, "stop 0", 0.4, slept.append)

        self.assertEqual(answer, "")
        self.assertIn("no command ring was advertised", said)
        self.assertTrue(slept)
