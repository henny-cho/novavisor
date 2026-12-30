"""Run one scenario and leave the same evidence behind, whoever asked.

The demo and firmware paths share this epilogue, so the failure tail goes to one
place.
"""

from __future__ import annotations

import contextlib
import shutil
import sys
from collections.abc import Callable, Iterator
from dataclasses import dataclass, replace
from pathlib import Path

from ..core import board
from ..image import abi
from ..machine import hardware, trace
from ..machine.regions import LayoutMismatch, NotYet
from . import expect, report, spawn, steps, surfaces

# Newest records a failed run's trace is kept to: a long stretch of any demo, in a file a reader can open.
_KEPT_RECORDS = 20_000


@dataclass(frozen=True)
class Sink:
    """Where a run's output and a failure's evidence go. Console only by default."""
    stream: object | None = None
    paths: report.RunPaths = report.RunPaths()


def announce(scope: str, scenario: expect.Scenario) -> Callable[[expect.StepResult], None]:
    total = len(scenario.steps)

    def carried(step: expect.StepResult) -> None:
        print(f"[{scope}] step[{step.index}/{total}] "
              f"{expect.describe_step(step.kind, step.subject)} "
              f"elapsed={step.elapsed_seconds:.1f}s "
              f"wait={step.waited_seconds:.1f}s "
              f"remaining={step.remaining_seconds:.1f}s")

    return carried


def attached(scenario: expect.Scenario, opened: surfaces.Surfaces) -> expect.Scenario:
    """The scenario, its machine readable through a run's surfaces: one way to launch, for the bridge's verify runs too."""
    return replace(scenario, command=tuple(opened.attach(scenario.command)))


def _fill_ivc_page(ram_path: Path, size: int) -> None:
    """Start the machine's RAM with a non-zero IVC page: QEMU hands out zeros, a board whatever its RAM held."""
    platform = hardware.platform()
    with open(ram_path, "wb") as ram:
        ram.truncate(size)
        ram.seek(platform["NOVA_BOARD_IVC_SHM_PA"] - platform["NOVA_BOARD_PHYS_RAM_BASE"])
        ram.write(b"\xa5" * abi.read_define(abi.GUEST_LAYOUT, "NOVA_IVC_SHM_SIZE"))


@contextlib.contextmanager
def _launchable(
    scenario: expect.Scenario, opened: surfaces.Surfaces | None
) -> Iterator[tuple[expect.Scenario, dict[str, expect.StepHandler] | None]]:
    """The scenario to launch and what answers the steps a console cannot; its machine's memory goes with the block."""
    if opened is None:
        for step in scenario.steps:
            if expect.step_kind(step) != "pattern":
                raise SystemExit(f"nova: {scenario.label} reads the machine ({expect.step_subject(step)}), "
                                 "and this run offers only its console")
        yield scenario, None
        return
    opened.reset()
    try:
        with contextlib.closing(steps.Machine(opened)) as machine:
            launched = attached(scenario, opened)
            _fill_ivc_page(opened.shm_path, board.aperture_bytes(launched.command))
            yield launched, steps.handlers_for(machine, scenario.steps)
    finally:
        opened.reset()


@contextlib.contextmanager
def _evidence(scope: str) -> Iterator[None]:
    """One piece of what a failure leaves. One that cannot be kept is said in a line, and costs neither the rest
    nor the failure's own words."""
    try:
        yield
    except (OSError, NotYet, LayoutMismatch) as error:
        print(f"[{scope}] evidence: {error}", file=sys.stderr)


def run_scenario(
    scenario: expect.Scenario, sink: Sink, *, scope: str, opened: surfaces.Surfaces | None = None
) -> int:
    """0 when the run showed everything it promised, 1 otherwise. Without `opened` only its console is read."""
    print(f"[{scope}] --- {scenario.label} (phase {scenario.phase}) "
          f"timeout={scenario.timeout_seconds}s ---")

    def persist(capture, result: expect.VerificationResult) -> None:
        report.report_failure(result, scope=scope)
        kept = sink.paths
        with _evidence(scope):
            spawn.preserve_tail(capture, kept.tail, scope=scope)
        if kept.diagnostics is not None:
            with _evidence(scope):
                report.write_diagnostics(kept.diagnostics, scenario.label, result)
        if opened is None:
            return
        if kept.trace is not None:  # ahead of the image, which can be built again
            with _evidence(scope):
                trace.report(opened.shm_path, hardware.platform(), _KEPT_RECORDS, into=kept.trace)
        if kept.image is not None:
            with _evidence(scope):
                shutil.copy2(opened.image_path, kept.image)

    with _launchable(scenario, opened) as (launched, handlers):
        try:
            run = spawn.observe(
                launched, stream=sink.stream, on_step=announce(scope, launched), handlers=handlers
            )
        except expect.Interrupted as interrupted:
            persist(interrupted.capture, interrupted.result)
            raise interrupted.cause.with_traceback(interrupted.cause.__traceback__) from None

        if not run.result.ok:
            persist(run.capture, run.result)
            return 1

    print(f"\n[{scope}] PASS: {scenario.label}")
    return 0
