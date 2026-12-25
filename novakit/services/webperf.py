"""What the workbench UI costs, and whether it keeps up.

The browser measurement lives beside the page; this picks its toolchain, takes what the page is fed out of
a recorded run, and judges and prints the numbers. `core` is cost times the bridge's publish rate, as a fraction of one core.
"""

from __future__ import annotations

import json
import shutil
import subprocess  # noqa: TID251 — one probe that must answer rather than raise
import sys
import tempfile
from collections import Counter
from pathlib import Path

from ..core import config, proc
from ..machine import regimes
from . import firmperf
from .workbench import history, recording, server, session
from .workbench.protocol import MAX_BUCKETS, Clock, Envelopes, Kind, Phase, Src, Topic

# Enough of a core that the UI is visibly behind for as long as it lasts.
BUSY_SHARE = 0.5
# What one answer to a strip that follows covers: it asks this often.
FOLLOWED_SECONDS = 0.25
# The topic that moves a walk on screen, which an image without an SMMU does not have.
MOVER = "smmu.stream"


def _browser() -> Path | None:
    """Where the pinned Playwright keeps its browser, if it has one."""
    try:
        found = subprocess.run(
            ["node", "-e", "process.stdout.write(require('playwright').chromium.executablePath())"],
            cwd=config.WEB_DIR,
            env=config.command_env(),
            capture_output=True,
            text=True,
            check=True,
            timeout=60,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    path = Path(found.stdout.strip())
    return path if path.is_file() else None


def _toolchain() -> int:
    """The web toolchain, installed from its own lock as the gate does."""
    missing = [
        tool
        for tool in ("node", "npm")
        if shutil.which(tool, path=config.command_env()["PATH"]) is None
    ]
    if missing:
        print(f"[perf] missing tools: {', '.join(missing)}; run ./bootstrap", file=sys.stderr)
        return 1
    lock = config.WEB_DIR / "package-lock.json"
    installed = config.WEB_DIR / "node_modules" / ".package-lock.json"
    if not installed.is_file() or installed.stat().st_mtime < lock.stat().st_mtime:
        proc.run(["npm", "ci"], cwd=config.WEB_DIR)
    if _browser() is not None:
        return 0
    # A hundred megabytes is a fair price for a measurement someone asked
    # for and a poor one for every CI run, so it is asked for rather than
    # fetched, and no gate depends on it.
    here = config.WEB_DIR.relative_to(config.REPO)
    print(
        "[perf] the pinned Playwright has no browser. Install it once:\n"
        f"    (cd {here} && npx playwright install chromium)",
        file=sys.stderr,
    )
    return 1


def _table(document: dict) -> None:
    print(f"[perf] {document['browser']}, median of {document['samples']}")
    print(f"  {'scenario':<15}{'rate':>6}{'script':>9}{'render':>9}{'total':>9}{'core':>8}")
    for scenario in document["scenarios"]:
        when = "once" if scenario["once"] else f"{scenario['rate_hz']:g}Hz"
        share = scenario["share"]
        load = "      —" if share is None else f"{share:7.1%}"
        print(
            f"  {scenario['name']:<15}{when:>6}"
            f"{scenario['script_ms']:>9.2f}{scenario['render_ms']:>9.2f}"
            f"{scenario['total_ms']:>9.2f}{load}"
        )
        print(f"      {scenario['what']}")
    print(f"  a frame is {document['scenarios'][0]['budget_ms']:.2f}ms")


def _findings(document: dict) -> list[str]:
    """Two different complaints, and a third the browser makes itself.

    A batch over one frame is felt when it happens; a share over half a
    core is felt for as long as it keeps happening, which is the worse of
    the two and the reason the publish rate is carried this far.
    """
    said = []
    for scenario in document["scenarios"]:
        if not scenario["once"] and scenario["total_ms"] > scenario["budget_ms"]:
            said.append(f"{scenario['name']}: {scenario['total_ms']:.2f}ms is more than a frame")
        if (scenario["share"] or 0) > BUSY_SHARE:
            said.append(
                f"{scenario['name']}: {scenario['share']:.0%} of a core "
                f"at {scenario['rate_hz']:g}Hz"
            )
        if scenario["longtasks"]:
            said.append(
                f"{scenario['name']}: {scenario['longtasks']} long task(s), "
                f"worst {scenario['worst_longtask_ms']}ms"
            )
    said += [f"page fault: {fault}" for fault in document["faults"]]
    return said


def _followed(run: recording.Recording) -> dict | None:
    """The answer to a following strip that holds the most records of any in this run, as one that lists them."""
    stride = int(run.meta.get("freq_hz", 0) * FOLLOWED_SECONDS)
    if not stride:
        return None
    counts = Counter(record.ts // stride for record in run.records)
    at = max((at for at, count in counts.items() if count <= MAX_BUCKETS), key=counts.get, default=None)
    if at is None:
        return None
    held = history.History()
    held.freq_hz = run.meta["freq_hz"]
    held.adopt(run.records)
    first, last = at * stride, (at + 1) * stride - 1
    return server.window_answer(
        held.slice(first, last), held.span().as_dict(), first, last, MAX_BUCKETS, MAX_BUCKETS, set())


def staged(run: recording.Recording) -> dict:
    """What one recorded run gives a page, as frames: what it opens on, the lines and rows the run logged, the newest
    reading of every topic, a drain's summary, and the answers to a following strip, a walk and a cursor."""
    said: dict[str, list[dict]] = {}
    for frame in run.frames:
        said.setdefault(frame["topic"], []).append(frame)
    world = run.topology
    state = next((f["data"] for f in reversed(said.get(Topic.SESSION, [])) if f["data"]["phase"] == Phase.RUNNING), None)
    drains = [f for f in said.get(Topic.TRACE, []) if f["data"].get("edges")]
    followed = _followed(run)
    tables = world.get("memory") or {"regimes": []}
    walked = next((entry["id"] for entry in tables["regimes"] if entry["ground"] == regimes.CAPTURED), None)
    held = {
        "a running machine": state, "console lines": said.get(Topic.CONSOLE), "log rows": said.get(Topic.EV),
        "a drain": drains, "a stretch of trace short enough to list": followed, "page tables": walked,
        **{topic: said.get(topic) for topic in (*world.get("observations", {}), MOVER)},
    }
    if missing := [name for name, what in held.items() if not what]:
        raise SystemExit(f"[perf] {run.directory} lacks {', '.join(missing)}")

    envelopes = Envelopes(Clock())
    return {
        "opening": [
            envelopes.private(Topic.TOPO, Kind.SNAPSHOT, {**world, "bridge": "perf", "session": state}),
            *said.get(Topic.LIFE, []),
        ],
        "lines": said[Topic.CONSOLE],
        "rows": said[Topic.EV],
        "readings": [said[topic][-1] for topic in world["observations"]],
        "summary": max(drains, key=lambda frame: sum(frame["data"]["edges"].values())),
        "window": envelopes.answer("", Topic.TRACE, Kind.SNAPSHOT, followed, src=Src.TRACE),
        "walk": envelopes.answer(
            "", Topic.PROBE, Kind.SNAPSHOT, regimes.answer(tables, {"regime": walked}), src=Src.SNAP),
        "mover": said[MOVER][-1],
        "cursor": envelopes.answer("", Topic.CURSOR, Kind.SNAPSHOT, {"ts": 0, "wire": 0, "unread": []}),
    }


def measure(samples: int, as_json: bool, check: bool, recorded: Path | None) -> int:
    """Feed the page what `recorded` holds, or a run of the measured workload taken for this and thrown away."""
    code = _toolchain()
    if code:
        return code
    with tempfile.TemporaryDirectory(prefix="nova-perf-") as taken:
        if recorded is None:
            code = server.measure(target=session.Target(demo=firmperf.WORKLOAD), record=Path(taken), runs=1)
            if code:
                return code
        try:
            run = recording.load(recorded or Path(taken))
        except (recording.Unreadable, OSError) as error:
            raise SystemExit(f"[perf] {error}") from error

    finished = proc.run(
        ["node", "perf/measure.mjs", str(samples)],
        cwd=config.WEB_DIR,
        capture=True,
        check=False,
        stdin=json.dumps(staged(run)),
    )
    if not finished.stdout.strip():
        sys.stderr.write(finished.stderr)
        return finished.returncode or 1
    document = json.loads(finished.stdout)

    if as_json:
        print(json.dumps(document, indent=1))
    else:
        sys.stderr.write(finished.stderr)
        _table(document)
    findings = _findings(document)
    for finding in findings:
        print(f"[perf] {finding}", file=sys.stderr)
    if document["faults"]:
        return 1
    return 1 if check and findings else 0
