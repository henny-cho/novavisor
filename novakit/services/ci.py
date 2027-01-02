"""CI lanes: ownership, execution order, timing, and failure evidence."""

from __future__ import annotations

import re
import shutil
import sys
import time
from collections.abc import Callable
from dataclasses import dataclass
from functools import partial

import yaml

from ..core import actions, config, cpu_profiles, proc
from ..image import abi, observe
from ..machine import events
from . import (
    checks,
    cmake,
    demo,
    firmperf,
    gates,
    manifest,
    report,
    suite,
    tfa,
    webcheck,
)
from .workbench import recording

RUNTIME_PRESETS = (
    "aarch64-release",
    "aarch64-minimal-release",
    "aarch64-standard-release",
    # The two CPU pairings a QEMU run can prove. In this tuple and not a
    # separate one, so their images get the same build, structure and ELF
    # analysis as every other shipped image rather than a narrower check.
    "aarch64-a57-on-n1-release",
    "aarch64-n1-on-n1-release",
)
# Where a failing lane may have left something worth keeping: every tree
# it builds, the firmware profiles' included.
EVIDENCE_PRESETS = (config.HV_PRESET, *RUNTIME_PRESETS, *(profile.preset for profile in tfa.PROFILES.values()))
EVIDENCE = report.ArtifactPaths(config.BUILD_ROOT / "ci-evidence")


@dataclass(frozen=True)
class Lane:
    name: str
    steps: tuple[tuple[str, Callable[[], int]], ...]
    need_guests: bool = False
    need_firmware: bool = False
    cache_scope: str = "target"
    timeout_minutes: int = 15

    def __post_init__(self) -> None:
        # Step names key the job summary, so a repeat would report two
        # outcomes under one heading. Refuse the table, not the report.
        names = [step for step, _ in self.steps]
        if len(names) != len(set(names)):
            raise ValueError(f"lane {self.name}: duplicate step name")


# Keep these adapters late-bound so tests and callers can replace a service
# operation without rebuilding the immutable lane table.
def _format() -> int:
    return gates.format_sources(check=True)


def _tests() -> int:
    return gates.test()


def _static() -> int:
    return gates.static_analysis()


def _manifest() -> int:
    # Runs after static-analysis, whose lint pass built the debug ELF.
    return checks.verify_manifest()


def _presets() -> int:
    for preset in RUNTIME_PRESETS:
        cmake.build(cmake.BuildSpec.of(preset=preset))
    return 0


# What each CPU pairing must have compiled to. Two runs of one demo
# would pass just as happily on two identical binaries, so the flag is
# read back before the runs are believed.
CPU_PAIRINGS = (
    ("aarch64-a57-on-n1-release", "cortex-a57"),
    ("aarch64-n1-on-n1-release", "neoverse-n1"),
)


def _cpu_profiles() -> int:
    """That the pairings differ where they claim to, and that a bad one is refused.

    The refusal is checked here because a refused pairing never reaches QEMU for a demo to show.
    """
    for preset, expected in CPU_PAIRINGS:
        elf = cmake.preset_dir(preset) / "novavisor.elf"
        cpu = observe.cpu_pairing(elf)
        built = cpu_profiles.build_profile(cpu.build)
        if built.mcpu != expected:
            raise SystemExit(
                f"[ci] {preset} was built for {built.mcpu}, expected {expected}")
        cpu_profiles.require_compatible(built, cpu_profiles.runtime_profile(cpu.runtime))
        print(f"[ci] {preset}: -mcpu={built.mcpu} on {cpu.runtime}")

    # N1 codegen on a baseline core: refused at configure, so QEMU is
    # never handed a machine that would fault on an unknown instruction.
    refused = proc.run(
        [
            "cmake", "-S", str(config.REPO), "-B", str(config.BUILD_ROOT / "cpu-negative"),
            f"-DCMAKE_TOOLCHAIN_FILE={config.REPO / 'cmake' / 'toolchain-aarch64.cmake'}",
            "-DNOVA_BOARD=qemu_virt", "-DNOVA_TIER=full",
            "-DNOVA_CPU_BUILD_PROFILE=n1-tuned", "-DNOVA_CPU_RUNTIME_PROFILE=a57",
        ],
        capture=True, check=False,
    )
    if refused.returncode == 0 or "neoverse-n1-codegen" not in (refused.stdout + refused.stderr):
        raise SystemExit("[ci] an N1 build on a baseline core was not refused by name")
    print("[ci] n1-tuned on a57: refused at configure")
    return 0


def _structure() -> int:
    # After presets: the analyser reads the images that step builds, and
    # its suite skips wherever they are absent.
    return firmperf.gate()


# The line the measured workload closes with, and how many samples it owes.
# The floor is the isolation protocol's rather than the guest's count:
# a workload that produced more would still be measuring the same thing.
SAMPLES = 100_000
REPORTED = re.compile(r"irq_latency: (\d+)")
# The row judged — the guest's samples, split by the vINTID they came
# from. Both halves out of the headers both sides compile against.
LATENCY_ROW = (
    events.BY_ID["irq.latency"].code,
    abi.read_define(abi.HVC_ABI, "NOVA_TIMER_VINTID"),
)


def _measurement() -> int:
    """One real run through the whole report, and the same answer twice.

    The unit tests build recordings by hand, so they can only show the
    rules hold for what they wrote. Whether a machine actually records
    what those rules assume needs a machine, which is this lane.
    """
    preset = firmperf.demo_preset(firmperf.WORKLOAD)
    into = cmake.preset_dir(preset) / "measurements" / firmperf.WORKLOAD
    shutil.rmtree(into, ignore_errors=True)  # the lane's own scratch
    firmperf.measure(firmperf.WORKLOAD, runs=2)
    firmperf.verify(
        recording.load_all(into), key=LATENCY_ROW, samples=SAMPLES, reported=REPORTED
    )
    firmperf.structure(preset, recorded=into)
    if firmperf.report(preset, recorded=into) != firmperf.report(preset, recorded=into):
        raise SystemExit("[ci] the same recording reported differently twice")
    return 0


def _firmware_chain() -> int:
    # The N1SDP deliverable is the FIP: TF-A for that platform around the BL33, whose copy inside reads back equal.
    tfa.package_platform("n1sdp", tfa.build_profile("n1sdp"))
    # The board header against the vendor tree that TF-A ships; the host lane has no TF-A source and skips it.
    proc.run([sys.executable, "-m", "unittest", "-v", "tests.image.board_dt_test"])
    return tfa.verify_chain(build_only=False)


def _demos() -> int:
    if suite.fetch_all() != 0:
        return 1
    return suite.verify_all(EVIDENCE)


def _page() -> int:
    # After demos: they build into the one directory this reads its demo from.
    return webcheck.check(webcheck.DEMO)


LANES = (
    Lane("host", (("format", _format), ("tests", _tests)), cache_scope="host", timeout_minutes=15),
    Lane("static", (("static-analysis", _static), ("manifest", _manifest)), cache_scope="target", timeout_minutes=20),
    Lane(
        "runtime",
        (
            ("presets", _presets),
            ("cpu-profiles", _cpu_profiles),
            ("structure", _structure),
            ("measurement", _measurement),
            ("firmware", _firmware_chain),
            ("demos", _demos),
            ("page", _page),
        ),
        need_guests=True,
        need_firmware=True,
        cache_scope="target",
        timeout_minutes=40,
    ),
)


def _soak(name: str, runs: int) -> int:
    if demo.fetch(name) != 0:
        return 1
    return demo.soak(name, runs, summary=EVIDENCE.root / "soak-summary.csv", artifact_dir=EVIDENCE.root)


def _soak_lane(lane: str, name: str, runs: int, timeout_minutes: int) -> Lane:
    # A demo with a fetch script boots external images, so the lane restores their cache.
    return Lane(
        lane,
        (("soak", partial(_soak, name, runs)),),
        need_guests=manifest.fetch_script(name) is not None,
        timeout_minutes=timeout_minutes,
    )


# Nightly recovery soaks: one demo verified over and over. Not part of `all`, which is what a push runs.
SOAK_LANES = (
    _soak_lane("soak-dma", "15_dma_isolation", runs=10, timeout_minutes=45),
    _soak_lane("soak-mixed", "14_mixed_recovery", runs=5, timeout_minutes=90),
)
BY_NAME = {lane.name: lane for lane in (*LANES, *SOAK_LANES)}


def _image_digest() -> str:
    """Which toolchain image the lanes run in; the workflow's own pin is its only record."""
    workflow = yaml.safe_load((config.REPO / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8"))
    _, digest = workflow["jobs"]["lane"]["container"]["image"].split("@sha256:")
    return digest


def lane_metadata(name: str) -> dict[str, str]:
    """Provide the single source of truth for CI workflow cache and environment parameters."""
    if name not in BY_NAME:
        raise ValueError(f"unknown lane: {name}")
    lane = BY_NAME[name]
    versions = config.tool_versions()
    return {
        "guests": "true" if lane.need_guests else "false",
        "firmware": "true" if lane.need_firmware else "false",
        "cache_scope": lane.cache_scope,
        "timeout_minutes": str(lane.timeout_minutes),
        "firmware_pin": versions.get("TFA_COMMIT", ""),
        "image": _image_digest(),
        "compiler": f"{versions.get('ARM_GNU_VERSION', '')}-tidy{versions.get('CLANG_TIDY_VERSION', '')}",
    }


def _ccache_stats() -> tuple[str, ...]:
    """Return the summary's compiler-cache block when ccache is available."""
    ccache = shutil.which("ccache", path=config.command_env().get("PATH"))
    if ccache is None:
        return ()
    stats = proc.run([ccache, "--show-stats"], capture=True, check=False)
    if stats.returncode != 0:
        return ()
    return (
        "<details><summary>ccache</summary>",
        "",
        "```text",
        stats.stdout.rstrip("\n"),
        "```",
        "</details>",
    )


def _append_summary(lane: str, steps: list[tuple[str, str, float]]) -> None:
    actions.step_summary(
        f"## nova ci {lane}",
        "",
        "| Step | Result | Seconds |",
        "| --- | --- | ---: |",
        *(f"| {name} | {status} | {elapsed:.1f} |" for name, status, elapsed in steps),
        "",
        *_ccache_stats(),
    )


def run_lane(lane: str) -> int:
    """Run one lane (or every push lane), timing each step and reporting the table."""
    steps: list[tuple[str, str, float]] = []
    EVIDENCE.initialize()

    def run_step(name: str, action: Callable[[], int]) -> None:
        started = time.monotonic()
        status = "pass"
        try:
            if action() != 0:
                raise SystemExit(f"CI step failed: {name}")
        except BaseException:
            status = "fail"
            raise
        finally:
            steps.append((name, status, time.monotonic() - started))

    selected = LANES if lane == "all" else (BY_NAME[lane],)
    try:
        for entry in selected:
            for name, action in entry.steps:
                run_step(f"{entry.name}/{name}", action)
    finally:
        if any(status == "fail" for _, status, _ in steps):
            report.collect_lane_evidence(EVIDENCE, EVIDENCE_PRESETS)
        _append_summary(lane, steps)
    return 0
