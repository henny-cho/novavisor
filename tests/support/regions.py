"""Shared-memory regions as EL2 lays them out.

Written member by member, not with the reader's own codecs, so a reader that unpacks a member as another fails
its tests. Where members are is `abi.read_struct`'s answer for both, which the image's own DWARF is held to.
"""

from __future__ import annotations

import struct
from collections.abc import Sequence

from novakit.image import abi
from novakit.machine import commands, trace

_OPS_OFF = abi.read_define(abi.COMMAND_RING, "NOVA_CMD_OPS_OFF")


def put(buffer, offset: int, wire: abi.Wire, **values: int) -> None:
    """Members of one wire struct at `offset`, the rest of it left as it is."""
    for name, value in values.items():
        at, code = wire.members[name]
        struct.pack_into(f"<{code}", buffer, offset + at, value)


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
    put(
        buffer, offset, abi.read_struct(abi.TRACE, "Header"),
        magic=magic, version=version, record_size=trace.REC_SIZE,
        stride=trace.stride_for(capacity) if stride is None else stride,
        rings=rings if header_rings is None else header_rings, capacity=capacity, freq_hz=freq_hz, early=early,
    )


def command_page(
    buffer, offset: int, *, period_us: int, ops: Sequence[commands.Op] = (), version: int = commands.VERSION
) -> None:
    """A command page with one row per op this machine takes."""
    put(
        buffer, offset, abi.read_struct(abi.COMMAND, "Header"),
        magic=commands.MAGIC, version=version, record_size=commands.REC_SIZE, slots=commands.SLOTS,
        period_us=period_us, rows=len(ops), row_size=commands.OPS_ROW,
    )
    row = abi.read_struct(abi.COMMAND, "Row")
    for index, op in enumerate(ops):
        put(
            buffer, offset + _OPS_OFF + index * commands.OPS_ROW, row,
            op=op.code, words=op.words, a_kind=op.a.kind, b_kind=op.b.kind,
            a_lo=op.a.lo, a_hi=op.a.hi, a_def=op.a.default, b_lo=op.b.lo, b_hi=op.b.hi, b_def=op.b.default,
        )
