"""A RAM file with a command page in it, for the writer's tests and the bridge's."""

from __future__ import annotations

import struct
from pathlib import Path

from novakit.image import abi
from novakit.machine import commands
from tests.support.regions import command_page

_OFFSETS = abi.read_defines(
    abi.COMMAND_RING,
    ["NOVA_CMD_WIDX_OFF", "NOVA_CMD_RIDX_OFF", "NOVA_CMD_RECORDS_OFF", "NOVA_CMD_NROWS_OFF"],
)
WIDX_OFF = _OFFSETS["NOVA_CMD_WIDX_OFF"]
RIDX_OFF = _OFFSETS["NOVA_CMD_RIDX_OFF"]
RECORDS_OFF = _OFFSETS["NOVA_CMD_RECORDS_OFF"]
NROWS_OFF = _OFFSETS["NOVA_CMD_NROWS_OFF"]
RAM_BASE = 0x4000_0000
PERIOD_US = 10_000
# What a machine of this shape would publish: one op with two bounded
# arguments, one with a bounded duration, one with a free tag. Built
# from the header's vocabulary so a renamed opcode fails here.
OPS = (
    commands.Op(
        code=commands.OPS["spi"],
        words=2,
        a=commands.Band(kind=commands.ARGS["vm"], lo=0, hi=1),
        b=commands.Band(kind=commands.ARGS["plain"], lo=32, hi=63, default=32),
    ),
    commands.Op(
        code=commands.OPS["slice"],
        words=1,
        a=commands.Band(kind=commands.ARGS["micros"], lo=500, hi=50_000, default=5_000),
    ),
    commands.Op(code=commands.OPS["mark"], words=1),
)
# A machine that answers to the whole vocabulary, for the join that asks
# whether every opcode the header defines can be drawn as a control.
ALL_OPS = tuple(commands.Op(code=code, words=1) for code in commands.OPS.values())


class Machine:
    """A RAM file with a command page in it, standing in for EL2.

    The page is laid out by the same packer the bridge reads back, so
    what a machine would place and what these tests place cannot differ
    in spelling — only in the values a reader has to judge.
    """

    def __init__(
        self,
        directory: str,
        *,
        version: int = commands.VERSION,
        placed: bool = True,
        ops=OPS,
    ):
        self.path = Path(directory) / "guest-ram"
        # Two pages of slack after it, so a writer that mapped more than
        # it should would find room rather than an error.
        self.page_pa = RAM_BASE + commands.PAGE
        raw = bytearray(commands.PAGE * 4)
        if placed:
            command_page(
                raw,
                commands.PAGE,
                version=version,
                period_us=PERIOD_US,
                ops=ops,
            )
        self.path.write_bytes(raw)

    def writer(self, page_bytes: int = commands.PAGE) -> commands.Writer:
        return commands.Writer(self.path, RAM_BASE, self.page_pa, page_bytes)

    def _at(self, offset: int) -> int:
        return struct.unpack_from("<Q", self.path.read_bytes(), commands.PAGE + offset)[0]

    @property
    def widx(self) -> int:
        return self._at(WIDX_OFF)

    def take(self, count: int) -> None:
        """What EL2's drain does to the page: free the slots."""
        raw = bytearray(self.path.read_bytes())
        struct.pack_into("<Q", raw, commands.PAGE + RIDX_OFF, count)
        self.path.write_bytes(raw)

    def slot(self, index: int) -> tuple[int, int, int]:
        offset = commands.PAGE + RECORDS_OFF + (index % commands.SLOTS) * commands.REC_SIZE
        return struct.unpack_from("<QQQ", self.path.read_bytes(), offset)
