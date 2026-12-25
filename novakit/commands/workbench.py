"""CLI adapter for the live workbench."""

from __future__ import annotations

from pathlib import Path
from typing import Annotated

import typer  # noqa: TID251 — typer stops at this layer

from ..services import manifest, webcheck
from ..services.workbench import (
    client,
    history,
    server,
    session,
)

app = typer.Typer(
    help="Observe and drive the firmware under QEMU.",
    no_args_is_help=True,
    add_completion=False,
    rich_markup_mode=None,
)


def _demo(value: str | None) -> str | None:
    if value is None:
        return None
    try:
        return manifest.resolve_demo(value)
    except SystemExit as error:
        raise typer.BadParameter(str(error)) from error


Demo = Annotated[
    str | None,
    typer.Argument(
        metavar="[DEMO]",
        help="Demo ID or directory name to launch on startup.",
        callback=_demo,
        autocompletion=manifest.demo_names,
    ),
]
Host = Annotated[str, typer.Option(help="Bind address for the UI and WebSocket.")]
DrivenHost = Annotated[
    str,
    typer.Option(help="Bind address for the UI and WebSocket. Whoever can reach it can drive the machine."),
]
Port = Annotated[
    int,
    typer.Option(min=1, max=65535, help="TCP port serving both HTTP and WebSocket."),
]
Variant = Annotated[str | None, typer.Option(metavar="NAME", help="Demo variant name.")]
Verify = Annotated[
    bool,
    typer.Option("--verify", help="Run the verification scenario, streaming its progress."),
]
TraceHistory = Annotated[
    int,
    typer.Option(
        "--trace-history",
        metavar="RECORDS",
        min=1024,
        help=(
            "Drained trace records the bridge keeps, at 32 bytes each. "
            f"The default {history.DEFAULT_CAPACITY} is 16 MiB. How long that "
            "reaches back depends on the run's event rate, so the trace summary "
            "publishes the span actually held rather than promising a duration."
        ),
    ),
]


Record = Annotated[
    Path | None,
    typer.Option(
        "--record",
        metavar="DIR",
        help=(
            "Write the run to DIR as the wire saw it, for replay without "
            "QEMU or an image. Explicit, and never on by default: a busy "
            "twenty-minute run is a few hundred megabytes, and the size is "
            "reported on exit."
        ),
    ),
]


@app.command()
def serve(
    demo: Demo = None,
    host: DrivenHost = "127.0.0.1",
    port: Port = 8787,
    variant: Variant = None,
    verify: Verify = False,
    trace_history: TraceHistory = history.DEFAULT_CAPACITY,
    record: Record = None,
) -> None:
    """Serve the workbench UI against a live QEMU session."""
    target = session.Target(demo=demo, variant=variant, verify=verify) if demo else None
    code = server.serve(
        host=host, port=port, target=target, trace_history=trace_history, record=record
    )
    if code:
        raise typer.Exit(code)


RecordingDir = Annotated[
    Path,
    typer.Argument(metavar="DIR", help="A directory written by `serve --record`."),
]


@app.command()
def replay(
    directory: RecordingDir,
    host: Host = "127.0.0.1",
    port: Port = 8787,
) -> None:
    """Serve a recorded session — no QEMU, no image, no toolchain.

    The same UI answered by the same bridge code, so one run has one
    answer; a separate replay path would be free to differ from it.
    """
    code = server.replay(host=host, port=port, directory=directory)
    if code:
        raise typer.Exit(code)


Checked = Annotated[
    str,
    typer.Argument(
        metavar="[DEMO]",
        help="Demo ID or directory name for the page to run.",
        callback=_demo,
        autocompletion=manifest.demo_names,
    ),
]


@app.command()
def check(demo: Checked = webcheck.DEMO) -> None:
    """Hold the page to what a bridge really sends.

    The shipped page is run in Node against a live bridge, driven through a
    run of DEMO, then opened on that run's recording. It fails when a step
    never shows, or when the page read a field no frame held.
    """
    code = webcheck.check(demo)
    if code:
        raise typer.Exit(code)


Limit = Annotated[int, typer.Option(min=1, max=4096, help="How many of the newest records to print.")]
Follow = Annotated[
    bool,
    typer.Option("--follow", "-f", help="Keep printing records as they arrive."),
]
Since = Annotated[
    float,
    typer.Option(
        "--since",
        metavar="SECONDS",
        min=0.0,
        help=(
            "How far back to start, against a running bridge. A wider stretch "
            "than a terminal can list comes back as a count instead of lines. "
            "Ignored without a bridge: the rings hold only what they hold."
        ),
    ),
]


@app.command("trace")
def show_trace(limit: Limit = 40, follow: Follow = False, since: Since = 5.0) -> None:
    """Print a live session's trace records to the terminal.

    The CLI twin of the T layer, and — when a bridge runs the machine —
    a reader of the same history the browser draws from. Two consumers
    reading the firmware's rings with two cursors would answer
    differently about one run, and the rings hold seconds where the
    bridge holds minutes.

    A machine with no bridge is read off its rings, which is what
    makes this work with no browser and no image at all: the region
    describes its own geometry.
    """
    code = client.show(limit, follow, since)
    if code:
        raise typer.Exit(code)


Op = Annotated[
    str,
    typer.Argument(
        metavar="OP [ARG...]",
        help=(
            "One command as the run advertises it, arguments included: "
            "`stop 0`. The vocabulary comes from the page the machine "
            "published, so a build that carries no such op says so."
        ),
    ),
]
Wait = Annotated[
    float,
    typer.Option("--wait", metavar="SECONDS", min=0.1,
                 help="How long to wait for the verdict."),
]


@app.command("command")
def issue_command(op: Op, wait: Wait = 10.0) -> None:
    """Drive a running machine from the terminal.

    The hand-driven twin of a scenario's `command` step, and the way a
    CI failure is reproduced without a browser. It shares the step's
    handler, so the wait for the ring to be advertised and the reading
    of the verdict are the same code.

    It goes to the newest machine started by `nova demo run`. A ring has
    one write cursor, and a bridge or a verification holds that of its
    own machine; a second writer would not queue behind it, it would
    race it.
    """
    code = client.issue(op, wait)
    if code:
        raise typer.Exit(code)
