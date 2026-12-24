"""Paths through the machine, and the grade of evidence that can light each one.

A grade fixes how the UI strokes an edge and what its tooltip may claim; an unwatched path is still
published, graded `none`. The UI falls back to the edge id when there is no label.
"""

from __future__ import annotations

from collections.abc import Iterable
from dataclasses import dataclass

from .taxonomy import Badge, Layer

# Privilege bands the UI stacks. An endpoint names one when the path
# belongs to a whole layer: every guest traps, and eight lines saying so
# hide the one thing they have in common.
BAND_EL1 = "band:el1"
BAND_PE = f"band:{Layer.PE}"
BAND_DEV = f"band:{Layer.DEV}"
BANDS = (BAND_EL1, BAND_PE, BAND_DEV)

# EL2 is drawn as named chips rather than one block, so a path into the
# hypervisor can say which part of it.
CHIPS = ("trap", "sched", "timer", "vgic", "vuart", "ivc")
# Anchors on the address strip.
SEGMENTS = ("mem", "pa:shared")

GRADE_DIRECT = "direct"  # a record or a stop witnessed it — the moment itself
GRADE_CONSOLE = "console"  # a classified log line — exact in time
GRADE_POLL = "poll"  # a snapshot delta — quantised to the sample
GRADE_NONE = "none"  # structure, with nothing watching it

# Edge names other modules refer to. The event catalogue says which path
# a stop is evidence for, and a literal there would let a rename here
# leave it pointing at nothing.
EDGE_TRAP = "trap"
EDGE_POST = "post"
EDGE_INJECT = "inject"
EDGE_MMIO = "mmio"
EDGE_DMA = "dma"
EDGE_WALK = "walk"

# Expansion groups. A path between two instances of the same thing names
# the group, because how many there are is the machine's answer.
PAIR_CORES = "cores"


@dataclass(frozen=True)
class Edge:
    id: str
    source: str
    target: str
    # Whose work the path is, which is the colour it is drawn in.
    layer: Layer
    grade: str
    topic: str = ""
    badges: tuple[Badge, ...] = ()
    pair: str = ""
    label: str = ""


EDGES: tuple[Edge, ...] = (
    Edge(EDGE_TRAP, BAND_EL1, "trap", Layer.EL2, GRADE_POLL, "ctx.syndrome", (Badge.TRAP,), label="게스트 트랩 → EL2"),
    Edge("phys", "gicd", BAND_PE, Layer.IC, GRADE_CONSOLE, badges=(Badge.IRQ, Badge.GIC), label="물리 IRQ → PE"),
    Edge(EDGE_POST, "gicd", "vgic", Layer.IC, GRADE_POLL, "vgic.token", label="장치 SPI → 분배기"),
    Edge(EDGE_INJECT, "vgic", BAND_EL1, Layer.EL2, GRADE_POLL, "vgic.lr", label="vIRQ 주입 → 게스트"),
    Edge(EDGE_MMIO, BAND_EL1, "vgic", Layer.EL2, GRADE_CONSOLE, badges=(Badge.VGIC,), label="MMIO 트랩 → 에뮬레이션"),
    Edge(EDGE_DMA, BAND_DEV, "smmu", Layer.DEV, GRADE_POLL, "dev.dma", (Badge.DMA,), label="장치 DMA → SMMU"),
    Edge(EDGE_WALK, "smmu", "mem", Layer.IC, GRADE_CONSOLE, badges=(Badge.SMMU,), label="SMMU 변환 → 메모리"),
    Edge("cross", "", "", Layer.PE, GRADE_POLL, "smp.mail", (Badge.SMP,), pair=PAIR_CORES, label="코어 간 크로스콜"),
    Edge("ivc", "ivc", "pa:shared", Layer.EL2, GRADE_POLL, "ivc.page", label="IVC 도어벨 → 공유 페이지"),
    Edge("psci", "sched", BAND_PE, Layer.EL2, GRADE_CONSOLE, badges=(Badge.PSCI,), label="PSCI 기동 → PE"),
    Edge("uart", "vuart", "uart0", Layer.EL2, GRADE_POLL, "dev.uart", (Badge.VUART, Badge.MUX), label="vuart → 물리 UART"),
)


BY_ID = {edge.id: edge for edge in EDGES}


def _expand(edge: Edge, cpus: int) -> list[tuple[str, str]]:
    if edge.pair == PAIR_CORES:
        return [(f"core{cpu - 1}", f"core{cpu}") for cpu in range(1, cpus)]
    return [(edge.source, edge.target)]


def edges(cpus: int, blocks: Iterable[str], direct: Iterable[str] = ()) -> list[dict]:
    """Return one board's concrete paths as a flat list, dropping any with an endpoint the board lacks.

    Paths named in `direct` (witnessed directly this run, see `events.observable`) are graded `direct`.
    """
    known = set(blocks) | set(BANDS) | set(CHIPS) | set(SEGMENTS)
    known |= {f"core{cpu}" for cpu in range(cpus)}
    observable = set(direct)
    out = []
    for edge in EDGES:
        for index, (source, target) in enumerate(_expand(edge, cpus)):
            if source not in known or target not in known:
                continue
            out.append({
                "id": edge.id if index == 0 else f"{edge.id}{index}",
                "from": source,
                "to": target,
                "layer": edge.layer,
                "grade": GRADE_DIRECT if edge.id in observable else edge.grade,
                "topic": edge.topic,
                "badges": [badge.value for badge in edge.badges],
                "label": edge.label,
            })
    return out
