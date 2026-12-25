"""The event catalogue: where the machine can be stopped, and what each stop means.

One entry serves both the halt layer (break on `symbol`) and the trace ring (`code`). `edge` names the
path a hit is evidence for; `args` names the AAPCS64 argument registers in order, "" skipping one.
"""

from __future__ import annotations

from dataclasses import KW_ONLY, dataclass, field
from functools import cached_property
from pathlib import Path
from typing import NamedTuple

from ...image import abi
from . import paths
from .taxonomy import Layer

# The firmware's numbering for the same moments. Read from the ABI
# header both sides compile against, so a renumbered event cannot mean
# one thing to the ring writer and another to this reader.
_CODES = abi.read_define_family(abi.TRACE_RING, "NOVA_TRACE_EV_")
# Codes the host writes into the same stream. A separate family, not a
# continuation: the list above is "what the firmware emits", and this
# one inside it would read as a hook nobody implemented.
_HOST_CODES = abi.read_define_family(abi.TRACE_RING, "NOVA_TRACE_HOST_EV_")
_LAYOUT = abi.read_defines(
    abi.TRACE_RING,
    ["NOVA_TRACE_NO_VCPU", "NOVA_TRACE_PAIR_A_SHIFT", "NOVA_TRACE_PAIR_A_MASK",
     "NOVA_TRACE_PAIR_SHIFT", "NOVA_TRACE_PAIR_MASK"],
)
_NO_VCPU = _LAYOUT["NOVA_TRACE_NO_VCPU"]


class Place(NamedTuple):
    """Where a record keeps one named value: which of its three words, and which bits of it."""

    word: int
    shift: int
    mask: int

    def of(self, record) -> int:
        return (record.a, record.b, record.c)[self.word] >> self.shift & self.mask


_WHOLE = (1 << 64) - 1
_PAIR_A = (_LAYOUT["NOVA_TRACE_PAIR_A_SHIFT"], _LAYOUT["NOVA_TRACE_PAIR_A_MASK"])
_PAIR = (_LAYOUT["NOVA_TRACE_PAIR_SHIFT"], _LAYOUT["NOVA_TRACE_PAIR_MASK"])


@dataclass(frozen=True)
class Event:
    id: str
    symbol: str
    edge: str = ""
    args: tuple[str, ...] = field(default_factory=tuple)
    label: str = ""
    # Keyword-only from here: `args` and `fields` are adjacent string tuples, and
    # a positional swap would read plausibly wrong at both the stop and the mark.
    _: KW_ONLY
    # The record type the firmware writes for this moment. A stop point
    # and a trace hook are one fact, so they share an entry rather than
    # two tables free to disagree.
    code: int = 0
    # Whose work a moment on no path is, None where nobody's; one on a path takes the path's.
    layer: Layer | None = None
    # What the record's three argument words hold, in order (a stop reads `args`).
    # A word carrying two values is spelled `low|high`; `places` says where each is.
    fields: tuple[str, str, str] = ("", "", "")
    # Which of `fields` travel as hex strings: addresses and bit
    # patterns, which read as nothing in decimal (the pair of Policy.hex).
    hex: tuple[str, ...] = ()
    # Which word holds the end of the stretch this record covers, "" for
    # an instant and "ts" when the record was written at the end. A
    # measured end is an argument: the stamp stays the moment EL2 wrote
    # the record, or the ring it sits in stops being sorted.
    span: str = ""
    # Whether the record answers something the host asked for, rather
    # than reporting something the machine did. The control that issued
    # it needs it back, and knowing which entry that is belongs here
    # with every other per-event fact.
    reply: bool = False
    # Which value a run's totals break down by, when one count per event is
    # too coarse to act on. Named rather than indexed, so it cannot drift from `fields`.
    group: str = ""
    # For a field that holds a code, the ABI header and define prefix whose family
    # names it: decode() reports the member's name, not the number.
    names: dict[str, tuple[Path, str]] = field(default_factory=dict)
    # For a field only the image can name, the table of `trace.image_names` that does: which timer an address
    # is, or what the build calls a member of one of its enums.
    image: dict[str, str] = field(default_factory=dict)
    # For a field that may hold nothing, the value the firmware writes for that: decode() reports null.
    empty: dict[str, int] = field(default_factory=dict)

    def __post_init__(self) -> None:
        if self.edge and self.layer:
            raise ValueError(f"{self.id}: its layer is that of the path {self.edge!r}")
        if self.span and self.span != "ts" and self.span not in self.places:
            raise ValueError(
                f"{self.id}: a span ending at {self.span!r} names neither the stamp "
                f"('ts') nor one of the values it holds, {tuple(self.places)}"
            )
        if self.span and "|" in self.fields[1]:
            raise ValueError(f"{self.id}: a span begins at the whole of its second word, not at {self.fields[1]!r}")
        # A pair counted or named whole would be its packing, so what these name is one value each.
        single = [self.group] if self.group else []
        for name in (*self.hex, *self.names, *self.image, *self.empty, *single):
            if name not in self.places:
                raise ValueError(f"{self.id}: {name!r} is not one of the values it holds, {tuple(self.places)}")

    @cached_property
    def places(self) -> dict[str, Place]:
        """Where each named value is: the one reading of `fields`, whoever wants a value."""
        found = {}
        for word, name in enumerate(self.fields):
            low, paired, high = name.partition("|")
            shift, mask = _PAIR_A if word == 0 else _PAIR
            if low:
                found[low] = Place(word, 0, mask if paired else _WHOLE)
            if high:
                found[high] = Place(word, shift, mask)
        return found

    def span_start(self, record) -> int | None:
        """When the stretch this record covers began, None when it opened before anything was recorded."""
        return record.b or None

    def span_end(self, record) -> int:
        """When the stretch this record covers ended.

        Every reader of a span asks here, so an end that is not the
        stamp is this entry's business rather than each reader's.
        """
        if self.span == "ts":
            return record.ts
        return self.places[self.span].of(record)

    @property
    def drawn_in(self) -> Layer | None:
        """The layer this moment is drawn in."""
        return paths.BY_ID[self.edge].layer if self.edge else self.layer

    @property
    def stop(self) -> bool:
        """Whether the machine can be halted here: the entry names a function to break on.

        Host-written records and header-template moments such as `panic` have none.
        """
        return bool(self.symbol)


# Ordered by the injection path they sit on: a physical interrupt is
# bound to a virtual one, refilled into a list register, and finally
# EoI'd. Stopping at each in turn walks that path a hop at a time.
EVENTS: tuple[Event, ...] = (
    Event(
        "vgic.bind",
        "nova::vgic::post_spi_tracked",
        paths.EDGE_POST,
        ("vm", "vintid", "pintid", "generation"),
        "물리 SPI를 가상 INTID에 결속",
        code=_CODES["NOVA_TRACE_EV_VGIC_BIND"],
        fields=("vm", "vintid|pintid", "generation"),
    ),
    Event("vgic.spi", "nova::vgic::post_spi", paths.EDGE_POST, ("vm", "vintid"),
          "하이퍼바이저가 SPI 생성", code=_CODES["NOVA_TRACE_EV_VGIC_POST"],
          fields=("vm", "vintid", "")),
    Event("vgic.private", "nova::vgic::post_private", paths.EDGE_POST, ("slot", "vintid"),
          "하이퍼바이저가 PPI/SGI 생성", code=_CODES["NOVA_TRACE_EV_VGIC_PRIVATE"],
          fields=("slot", "vintid", "")),
    Event("vgic.inject", "nova::vgic::refill", paths.EDGE_INJECT, (),
          "대기 인터럽트를 리스트 레지스터로", code=_CODES["NOVA_TRACE_EV_VGIC_INJECT"],
          fields=("slot", "vintid|lr", "generation")),
    Event("vgic.eoi", "nova::vgic::(anonymous)::drain_eois", paths.EDGE_INJECT, ("slot",),
          "게스트가 인터럽트 완료", code=_CODES["NOVA_TRACE_EV_VGIC_EOI"],
          fields=("slot", "vintid|pintid", "generation")),
    Event("trap", "nova::trap::route_lower_sync", paths.EDGE_TRAP, (),
          "EL1에서 EL2로 동기 예외", code=_CODES["NOVA_TRACE_EV_TRAP"],
          fields=("ec|slot", "esr", "far"), hex=("esr", "far"), group="ec", image={"ec": "esr_ec"}),
    # No edge: a path that ended in a fault is no evidence that it works.
    Event("guest.fault", "nova::vcpu::handle_guest_fault", "", ("", "slot"),
          "게스트 폴트", layer=Layer.EL2, code=_CODES["NOVA_TRACE_EV_GUEST_FAULT"],
          fields=("slot|ec", "elr", "far"), hex=("elr", "far"), image={"ec": "esr_ec"}),
    Event("mmio", "nova::trap::dispatch_data_abort", paths.EDGE_MMIO, (),
          "게스트 MMIO 접근 트랩", code=_CODES["NOVA_TRACE_EV_MMIO"],
          fields=("access|slot", "ipa", "value"), hex=("ipa", "value")),
    # The record is the outgoing vCPU's residency, so a run reads as a
    # gantt of who held which core. The first residency on a core has a
    # start like every other: enter_cpu stamps it on the first entry.
    Event("sched.switch", "nova::vcpu::(anonymous)::switch_to", "", ("", "next"),
          "vCPU 전환", layer=Layer.EL2, code=_CODES["NOVA_TRACE_EV_SCHED_SWITCH"],
          fields=("next", "since", "prev"), span="ts", empty={"prev": _NO_VCPU}),
    # Between two residencies of a vCPU, or within one: a waiting vCPU keeps its core until another wants it.
    Event("vcpu.wait", "nova::vcpu::end_wait", "", ("slot", "end"),
          "vCPU 대기 종료", layer=Layer.EL2, code=_CODES["NOVA_TRACE_EV_VCPU_WAIT"],
          fields=("slot|end", "since", ""), span="ts", group="slot",
          names={"end": (abi.TRACE_RING, "NOVA_TRACE_WAIT_")}),
    # Moments EL2 records itself rather than ones read off console text or
    # a snapshot delta. Each sits on the normal path, not on an error
    # branch: an edge whose evidence only appears when something breaks
    # would claim certainty for the ordinary case it never watched.
    Event("gic.ack", "nova::core_gic::drain", "phys", ("intid",),
          "물리 IRQ를 EL2가 수신", code=_CODES["NOVA_TRACE_EV_GIC_ACK"],
          fields=("intid", "", ""), group="intid"),
    Event("smp.cross", "nova::smp::submit", "cross", ("owner",),
          "다른 코어에 호출 전달", code=_CODES["NOVA_TRACE_EV_CROSS_CALL"],
          fields=("from", "owner", "")),
    Event("ivc.doorbell", "nova::ivc_component::handle_hvc", "ivc", ("vm", "vintid"),
          "게스트가 IVC 초인종을 울림", code=_CODES["NOVA_TRACE_EV_IVC_DOORBELL"],
          fields=("vm", "vintid", "")),
    Event("psci.call", "nova::psci_component::handle_hvc", "psci", ("func", "arg"),
          "게스트 전원 제어 호출", code=_CODES["NOVA_TRACE_EV_PSCI"],
          fields=("func", "arg", "action"), hex=("func", "arg")),
    Event("uart.line", "nova::console_mux::(anonymous)::emit", "uart", ("slot", "bytes"),
          "게스트 콘솔 한 줄 방출", code=_CODES["NOVA_TRACE_EV_UART_LINE"],
          fields=("slot", "bytes", "")),
    # No edge on purpose. A DMA fault is worth a lane of its own, and it
    # is not evidence about the path a working translation takes — see
    # the grade rule at the top of paths.py.
    Event("smmu.fault", "nova::smmu::(anonymous)::dispatch_faults", "", ("stream", "vm"),
          "SMMU 변환 폴트", layer=Layer.IC, code=_CODES["NOVA_TRACE_EV_SMMU_FAULT"],
          fields=("stream|type", "address", "vm|generation"), hex=("type", "address")),
    # The DMA and SMMU-walk edges. The walk runs in SMMU hardware with nothing to
    # break on, so its witness is the moment the route is established.
    Event("dma.start", "nova::dma_device::start_dma", paths.EDGE_DMA,
          ("vm", "generation", "source"),
          "장치가 전송을 시작", code=_CODES["NOVA_TRACE_EV_DMA_START"],
          fields=("vm", "address", "bytes"), hex=("address",)),
    Event("smmu.attach", "nova::smmu::(anonymous)::install_stream", paths.EDGE_WALK,
          ("stream",),
          "스트림을 VM의 Stage 2 테이블에 결속", code=_CODES["NOVA_TRACE_EV_SMMU_ATTACH"],
          fields=("stream", "root", "vmid"), hex=("root",)),
    # The table's other runtime writer: a quarantine after a fault, or a
    # detach. No edge, like smmu.fault — a stream being shut is not
    # evidence about the path a working translation takes.
    Event("smmu.abort", "nova::smmu::(anonymous)::abort_stream", "", ("stream", "vmid"),
          "스트림을 차단 STE로", layer=Layer.IC, code=_CODES["NOVA_TRACE_EV_SMMU_ABORT"],
          fields=("stream", "vmid", "")),
    # EL2 acknowledges a command by emitting this and nothing else,
    # which puts an instruction and its consequences on one axis in one
    # clock and makes a refusal as visible as an acceptance.
    Event("command", "nova::command::execute", "", (),
          "호스트 명령을 EL2가 실행", layer=Layer.EL2, code=_CODES["NOVA_TRACE_EV_COMMAND"],
          fields=("op|result", "a", "b"), reply=True,
          names={"op": (abi.COMMAND_RING, "NOVA_CMD_OP_"), "result": (abi.COMMAND_RING, "NOVA_CMD_RESULT_")}),
    # A latency sample. The band the UI draws from `b` to `ts` is how late
    # the timer was serviced, and the totals break it down per timer so a
    # late slice is told apart from a late watchdog.
    Event("timer.late", "nova::soft_timer::(anonymous)::drain_expired", "", (),
          "소프트 타이머 지연 처리", layer=Layer.EL2, code=_CODES["NOVA_TRACE_EV_TIMER_LATE"],
          fields=("", "deadline", "timer"), hex=("timer",), span="ts", group="timer",
          image={"timer": "timers"}),
    # The one span the firmware does not write at the end of: both ends
    # are the guest's own counter reads, and the stamp is the hypercall
    # that carried them out. Grouped by vINTID, because two timers on one
    # guest are two lines to hold to the SLO, not one pool.
    Event("irq.latency", "nova::diag_hvc_component::record_irq_sample", "", (),
          "게스트 IRQ 진입 지연", layer=Layer.IC, code=_CODES["NOVA_TRACE_EV_IRQ_LATENCY"],
          fields=("vintid", "deadline", "entry"), span="entry", group="vintid"),
    # How a VM lifecycle ended and who asked for it; its width is how long a reset
    # or stop kept the VM out, or how long a start took. No edge: a terminal lights no path.
    Event("vm.lifecycle", "nova::vm_power::(anonymous)::record_lifecycle_end", "", ("vm", "outcome", "by"),
          "VM 수명주기 종결", layer=Layer.EL2, code=_CODES["NOVA_TRACE_EV_VM_LIFECYCLE"],
          fields=("vm|by", "since", "outcome|generation"), span="ts", group="vm",
          names={"outcome": (abi.TRACE_RING, "NOVA_TRACE_LC_"), "by": (abi.TRACE_RING, "NOVA_TRACE_BY_")}),
    # The first failure. Console text and the ring cannot be ordered
    # against each other, so this is what says which records the machine
    # wrote before it died. No symbol: announce() is a header template
    # whose only instantiations carry template arguments, so no stop.
    Event("panic", "", "", (), "EL2 패닉", layer=Layer.EL2, code=_CODES["NOVA_TRACE_EV_PANIC"],
          fields=("", "caller", ""), hex=("caller",)),
    # Written by the reader where unrecoverable records would have been. No symbol,
    # so never a stop; no edge, since an unwatched stretch is evidence for no path.
    Event("trace.gap", "", "", label="관측되지 않은 구간",
          code=_HOST_CODES["NOVA_TRACE_HOST_EV_GAP"],
          fields=("count", "from", ""), span="ts"),
)

# Where the machine can actually be stopped. The catalogue is one list
# because a stop point and a trace hook are one fact, and the entries
# that are only a record kind are the exception this names once.
STOPS: tuple[Event, ...] = tuple(event for event in EVENTS if event.stop)

BY_ID = {event.id: event for event in EVENTS}
BY_CODE = {event.code: event for event in EVENTS if event.code}


def carries(symbols, event: Event) -> bool:
    """Whether this image has an entry to stop at for the event; None (no image read yet) has none.

    A tier leaves components out and -O3 folds single-caller functions into their caller, so an
    absent stop is the image's answer, not a catalogue fault.
    """
    return event.stop and symbols is not None and symbols.has_function(event.symbol)


def stops_in(symbols) -> dict[str, int]:
    """Each stop this image carries, at its entry address."""
    return {event.id: symbols.address_of(event.symbol) for event in STOPS if carries(symbols, event)}


def observable(symbols, tracing: bool) -> set[str]:
    """Return the paths this run can produce direct evidence for.

    A path counts when tracing is on and its event has a ring code, or when the image carries the event's
    stop; `symbols` None (image not read yet) rules no stop in.
    """
    out = set()
    for event in EVENTS:
        if not event.edge:
            continue
        if tracing and event.code:
            out.add(event.edge)
        elif carries(symbols, event):
            out.add(event.edge)
    return out


def catalogue(symbols) -> list[dict]:
    """What the UI needs to offer the reader a choice of stop points.

    Addresses are deliberately absent: they change with every build, and
    the UI has no use for one. The bridge resolves them per run.
    """
    return [
        {
            "id": event.id,
            "edge": event.edge,
            "label": event.label,
            "layer": event.drawn_in or "",
            # Column-encoded records carry the firmware's number, so the
            # UI needs the same mapping the ring writer used.
            "code": event.code,
            # Whether this image can be stopped here, and whether its records
            # cover a stretch. The UI builds a picker and a lane from one
            # list, and these are what let it do both without a copy of the
            # catalogue's exceptions.
            "stop": carries(symbols, event),
            "span": bool(event.span),
        }
        for event in EVENTS
    ]
