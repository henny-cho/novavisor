"""Shared-memory regions as EL2 lays them out.

Written field by field at the offsets of the ABI headers, not with the reader's own structs, so a
reader that puts a field elsewhere fails its tests instead of agreeing with its own fixture.
"""

from __future__ import annotations

from collections.abc import Sequence

from novakit.image import abi
from novakit.services.workbench import commands, trace

_TRACE = abi.read_define_family(abi.TRACE_RING, "NOVA_TRACE_")
_CMD = abi.read_define_family(abi.COMMAND_RING, "NOVA_CMD_")


def _put(buffer, at: int, value: int, size: int = 4) -> None:
    buffer[at : at + size] = value.to_bytes(size, "little")


def trace_region(
    buffer,
    offset: int,
    *,
    rings: int,
    capacity: int,
    freq_hz: int,
    early: int = 0,
    magic: int = trace.MAGIC,
    version: int = trace.VERSION,
    stride: int | None = None,
    header_rings: int | None = None,
) -> None:
    """A trace region's header. The last four can say what no firmware would, for vetting to refuse."""
    _put(buffer, offset + _TRACE["NOVA_TRACE_MAGIC_OFF"], magic, 8)
    for name, value in (
        ("VERSION", version),
        ("RECSIZE", trace.REC_SIZE),
        ("STRIDE", trace.stride_for(capacity) if stride is None else stride),
        ("RINGS", rings if header_rings is None else header_rings),
        ("CAP", capacity),
        ("FREQ", freq_hz),
        ("EARLY", early),
    ):
        _put(buffer, offset + _TRACE[f"NOVA_TRACE_{name}_OFF"], value)


def command_page(
    buffer, offset: int, *, period_us: int, ops: Sequence[commands.Op] = (), version: int = commands.VERSION
) -> None:
    """A command page with one row per op this machine takes."""
    _put(buffer, offset + _CMD["NOVA_CMD_MAGIC_OFF"], commands.MAGIC, 8)
    for name, value in (
        ("VERSION", version),
        ("RECSIZE", commands.REC_SIZE),
        ("SLOTS", commands.SLOTS),
        ("PERIOD", period_us),
        ("NROWS", len(ops)),
        ("ROWSZ", commands.OPS_ROW),
    ):
        _put(buffer, offset + _CMD[f"NOVA_CMD_{name}_OFF"], value)
    for index, op in enumerate(ops):
        row = offset + _CMD["NOVA_CMD_OPS_OFF"] + index * commands.OPS_ROW
        _put(buffer, row + _CMD["NOVA_CMD_ROW_OP_OFF"], op.code, 2)
        _put(buffer, row + _CMD["NOVA_CMD_ROW_WORDS_OFF"], op.words, 1)
        for word, band in (("A", op.a), ("B", op.b)):
            _put(buffer, row + _CMD[f"NOVA_CMD_ROW_{word}KIND_OFF"], band.kind, 1)
            for place, value in enumerate((band.lo, band.hi, band.default)):
                _put(buffer, row + _CMD[f"NOVA_CMD_ROW_{word}_OFF"] + 4 * place, value)
