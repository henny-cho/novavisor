"""Run one scenario and leave the same evidence behind, whoever asked.

The demo and firmware paths share this epilogue, so the failure tail goes to one
place.
"""

from __future__ import annotations

import contextlib
from collections.abc import Callable, Iterator
from dataclasses import dataclass, replace
from pathlib import Path

from . import expect, report, spawn, steps, surfaces


@dataclass(frozen=True)
class Sink:
    """Where a run's output and a failure's evidence go. Console only by default.

    A tail path implies its diagnostics sibling; name `diagnostics` only when
    the file has to sit somewhere else.
    """
    stream: object | None = None
    tail: Path | None = None
    diagnostics: Path | None = None

    def diagnostics_path(self) -> Path | None:
        if self.diagnostics is not None:
            return self.diagnostics
        if self.tail is None:
            return None
        return report.diagnostics_path_for_tail(self.tail)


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
            yield attached(scenario, opened), steps.handlers_for(machine)
    finally:
        opened.reset()


def run_scenario(
    scenario: expect.Scenario, sink: Sink, *, scope: str, opened: surfaces.Surfaces | None = None
) -> int:
    """0 when the run showed everything it promised, 1 otherwise. Without `opened` only its console is read."""
    print(f"[{scope}] --- {scenario.label} (phase {scenario.phase}) "
          f"timeout={scenario.timeout_seconds}s ---")

    def persist(capture, result: expect.VerificationResult) -> None:
        report.report_failure(result, scope=scope)
        spawn.preserve_tail(capture, sink.tail, scope=scope)
        diagnostics = sink.diagnostics_path()
        if diagnostics is not None:
            report.write_diagnostics(diagnostics, scenario.label, result)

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
