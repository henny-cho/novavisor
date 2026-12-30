"""Firmware constants, read from the headers that define them.

Reads `#define`s, C++ `inline constexpr`s and wire structs; the header is the definition. Guest specs are
validated here, so every entry point rejects an unsupported configuration the same way.
"""

from __future__ import annotations

import ast
import operator
import re
import struct
import sys
from pathlib import Path
from typing import NamedTuple

from ..core.config import REPO, component_dir
from . import inputs

GUEST_LAYOUT = REPO / "src" / "nova" / "abi" / "guest_layout.h"
IVC_RING = REPO / "src" / "nova" / "abi" / "ivc_ring.h"
TRACE_RING = REPO / "src" / "nova" / "abi" / "trace_ring.h"
COMMAND_RING = REPO / "src" / "nova" / "abi" / "command_ring.h"
TELEMETRY = REPO / "src" / "nova" / "abi" / "telemetry.h"
# The structs of the three wire formats, beside the #defines above.
TRACE = REPO / "src" / "nova" / "trace.hpp"
COMMAND = REPO / "src" / "nova" / "command.hpp"
TELEMETRY_WIRE = REPO / "src" / "nova" / "telemetry.hpp"
HVC_ABI = REPO / "src" / "nova" / "abi" / "hvc_abi.h"
HAL_PANIC = REPO / "src" / "hal" / "panic.hpp"
GUEST_CONSOLE = component_dir("guest_console") / "include" / "guest_console" / "guest_console.hpp"
TELEMETRY_COMPONENT = component_dir("telemetry") / "include" / "telemetry" / "telemetry.hpp"
DMA = REPO / "src" / "nova" / "abi" / "dma.hpp"
GRANULE_H = REPO / "src" / "nova" / "arch" / "granule.h"
GRANULE = REPO / "src" / "nova" / "arch" / "granule.hpp"
STAGE2_BUILDER = REPO / "src" / "nova" / "arch" / "vmsa" / "stage2_builder.hpp"
GIC_SPI = REPO / "src" / "nova" / "arch" / "gicv3" / "spi.hpp"
PCI_REGS = REPO / "src" / "nova" / "arch" / "pci" / "regs.h"


SRC = REPO / "src"
_INCLUDE = re.compile(r'^#include\s+"([^"]+)"[^\n]*$', re.MULTILINE)
# An integer #define: a literal, or an expression over the defines above it. A list such as a CPU
# affinity table is not one integer, so a family leaves it out and a request by name refuses it.
_DEFINE = re.compile(r"^#define\s+(\w+)[ \t]+(.+?)\s*$", re.MULTILINE)


def _text(path: Path) -> str:
    """Read a header, and remember that it was read.

    Every header this package reads passes through here, which is what
    lets a generator report its own inputs.
    """
    inputs.record(path)
    return path.read_text()


def _macro_text(path: Path, seen: frozenset[Path] = frozenset()) -> str:
    """A header with each project header it includes expanded in place.

    Macro readers follow project includes the way the preprocessor does,
    so a board_layout.h over its machine.h reads whole.
    """

    def expand(match: re.Match[str]) -> str:
        included = SRC / match.group(1)
        if not included.is_file() or included in seen or included == path:
            return match.group(0)
        return _macro_text(included, seen | {path})

    return _INCLUDE.sub(expand, _text(path))


def _define_values(path: Path) -> tuple[dict[str, int], dict[str, str]]:
    """Each #define that folds to one integer, and why each other one does not; the last definition wins."""
    # Spliced before matching, as the preprocessor does, so a format-wrapped macro reads whole.
    text = _COMMENT.sub("", _macro_text(path)).replace("\\\n", " ")
    values: dict[str, int] = {}
    refused: dict[str, str] = {}
    for name, expression in _DEFINE.findall(text):
        try:
            values[name] = _evaluate(expression, values, f"{path.name}: {name}")
            refused.pop(name, None)
        except _Unfoldable as error:
            values.pop(name, None)
            refused[name] = str(error)
    return values, refused


def read_defines(path: Path, wanted: list[str]) -> dict[str, int]:
    """Pull integer #define constants from a platform header."""
    values, refused = _define_values(path)
    if unfolded := [refused[name] for name in wanted if name in refused]:
        raise ValueError("; ".join(unfolded))
    missing = [name for name in wanted if name not in values]
    if missing:
        raise ValueError(f"{', '.join(missing)} not found in {path}")
    return {name: values[name] for name in wanted}


# The members a wire struct is made of: `std::uint32_t name = 0;`.
_MEMBER = re.compile(r"std::uint(8|16|32|64)_t\s+(\w+)\s*=\s*0;")
_CODE = {"8": "B", "16": "H", "32": "I", "64": "Q"}


class Wire(NamedTuple):
    """A wire struct as its C++ definition lays it out: its size, and each member's offset and struct code."""

    size: int
    members: dict[str, tuple[int, str]]

    def codec(self, *names: str) -> struct.Struct:
        """Packs `names`, given in layout order, as one whole struct; the members between them are padding."""
        spelled, end = "<", 0
        for name in names:
            at, code = self.members[name]
            if at < end:
                raise ValueError(f"{name} is at {at:#x}, before the member named ahead of it")
            spelled += f"{at - end}x{code}"
            end = at + struct.calcsize(code)
        return struct.Struct(f"{spelled}{self.size - end}x")


def read_struct(path: Path, name: str) -> Wire:
    """A struct of fixed-width members, naturally aligned; one with any other member raises ValueError."""
    found = re.search(rf"^struct {name} \{{\n(.*?)^\}};", _COMMENT.sub("", _text(path)), re.MULTILINE | re.DOTALL)
    if found is None:
        raise ValueError(f"no struct {name} in {path}")
    members, end, widest = {}, 0, 1
    for line in filter(None, map(str.strip, found[1].splitlines())):
        member = _MEMBER.fullmatch(line)
        if member is None:
            raise ValueError(f"{path.name}: {name}: {line!r} is no fixed-width member")
        width = int(member[1]) // 8
        at = -(-end // width) * width
        members[member[2]] = (at, _CODE[member[1]])
        end, widest = at + width, max(widest, width)
    return Wire(-(-end // widest) * widest, members)


def read_define(path: Path, name: str) -> int:
    return read_defines(path, [name])[name]


def read_define_family(path: Path, prefix: str) -> dict[str, int]:
    """Every integer #define whose name starts with `prefix`.

    A member added to the header is read without a second list to update.
    """
    return {name: value for name, value in _define_values(path)[0].items() if name.startswith(prefix)}


def read_names(path: Path, prefix: str) -> dict[int, str]:
    """A family whose members name codes, as code -> the member's name without its prefix, lowercased."""
    return {code: name[len(prefix) :].lower() for name, code in read_define_family(path, prefix).items()}


# An integer `inline constexpr` at file scope. The type spellings are a
# whitelist, so a constexpr of another kind is skipped rather than
# folded into a number it never was; a skipped name that mattered
# surfaces as a missing key at the caller.
_CONSTEXPR = re.compile(
    r"^inline constexpr\s+(?:std::)?(?:u?int(?:8|16|32|64)_t|size_t|unsigned|int)\s+"
    r"(\w+)\s*=\s*([^;]+);",
    re.MULTILINE,
)
_COMMENT = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
# C++ integer literals carry a width/sign suffix Python has no
# spelling for, and the names around them may be namespace-qualified.
_LITERAL = re.compile(r"\b(0[xX][0-9a-fA-F]+|0[bB][01]+|\d+)[uUlL]*\b")
_QUALIFIER = re.compile(r"\b\w+::")
# What a constant expression in these headers is made of. Bitwise NOT is
# absent on purpose: C++ complements a fixed width where Python's `~`
# goes negative, so the two would quietly disagree.
_OPERATORS = {
    ast.LShift: operator.lshift,
    ast.RShift: operator.rshift,
    ast.BitOr: operator.or_,
    ast.BitAnd: operator.and_,
    ast.Add: operator.add,
    ast.Sub: operator.sub,
    ast.Mult: operator.mul,
    # Division is the same on non-negative operands and only there: C++
    # truncates toward zero where Python floors. _fold() refuses the
    # operands on which the two part rather than leaving them out.
    ast.Div: operator.floordiv,
}


class _Unfoldable(ValueError):
    """An expression this reader cannot turn into a number."""


def _fold(node: ast.expr, known: dict[str, int], where: str) -> int:
    if isinstance(node, ast.Constant) and type(node.value) is int:
        return node.value
    if isinstance(node, ast.Name):
        if node.id not in known:
            raise _Unfoldable(f"{where}: {node.id} is not defined above it")
        return known[node.id]
    if isinstance(node, ast.BinOp) and type(node.op) in _OPERATORS:
        left, right = _fold(node.left, known, where), _fold(node.right, known, where)
        if type(node.op) is ast.Div and (left < 0 or right <= 0):
            raise _Unfoldable(f"{where}: {left} / {right} does not divide as C++ would")
        return _OPERATORS[type(node.op)](left, right)
    raise _Unfoldable(f"{where}: {ast.unparse(node)} is not an expression this evaluates")


def _evaluate(expression: str, known: dict[str, int], where: str) -> int:
    # One line, unqualified, Python-spelled: a C++ expression does not
    # otherwise parse, and across lines it is not an expression.
    flat = _QUALIFIER.sub("", " ".join(expression.split())).replace("'", "")
    try:
        tree = ast.parse(_LITERAL.sub(lambda match: match.group(1), flat), mode="eval")
    except SyntaxError:
        raise _Unfoldable(f"{where}: {flat} does not parse") from None
    return _fold(tree.body, known, where)


def read_constexprs(
    path: Path, known: dict[str, int] | None = None, wanted: set[str] | None = None
) -> dict[str, int]:
    """Every integer `inline constexpr` in a C++ header, in file order, folded against those above.

    `known` seeds names from elsewhere; `wanted` narrows the result to names that must all exist.
    Exits on a requested constant that cannot fold rather than guess a number.
    """
    values = dict(known or {})
    read: dict[str, int] = {}
    for name, expression in _CONSTEXPR.findall(_COMMENT.sub("", _text(path))):
        asked = wanted is None or name in wanted
        try:
            values[name] = _evaluate(expression, values, f"{path.name}: {name}")
        except _Unfoldable as error:
            if asked:
                raise SystemExit(str(error)) from None
            continue
        if asked:
            read[name] = values[name]
    missing = set(wanted or ()) - set(read)
    if missing:
        raise SystemExit(f"{path.name}: no constexpr named {sorted(missing)}")
    return read


def read_string_define(path: Path, name: str) -> str:
    """A string constant, in whichever form its header defines it.

    Assembler-visible headers spell one as a #define; a C++-only header
    as an inline constexpr string_view. Both are the definition, and a
    reader that knew only one would send its caller to copy the other.
    """
    match = re.search(
        rf'^\s*(?:#define\s+{re.escape(name)}\s+'
        rf'|inline constexpr std::string_view\s+{re.escape(name)}\s*=\s*)"([^"]*)"',
        _text(path),
        re.MULTILINE,
    )
    if match is None:
        raise ValueError(f"{name} not found in {path}")
    return match.group(1)


LIMITS = read_defines(
    GUEST_LAYOUT,
    ["NOVA_MAX_GUESTS", "NOVA_MAX_VCPUS_PER_VM", "NOVA_GUEST_IPA_BASE"],
)
MAX_GUESTS = LIMITS["NOVA_MAX_GUESTS"]
MAX_VCPUS_PER_VM = LIMITS["NOVA_MAX_VCPUS_PER_VM"]
# Every guest links against this window; its backing PA differs by slot.
GUEST_IPA_BASE = LIMITS["NOVA_GUEST_IPA_BASE"]
UART_KINDS = ("none", "vuart")  # UartKind (nova/abi/guest.hpp)
# The translation granule of every regime: page alignment and the smallest mapping.
PAGE_SIZE = read_define(GRANULE_H, "NOVA_PAGE_SIZE")
# Where shared peripheral interrupts start, and the special INTIDs that end them.
_SPI = read_constexprs(GIC_SPI, wanted={"kSpiIntidBase", "kSpecialIntidBase"})
SPI_INTID_BASE = _SPI["kSpiIntidBase"]
SPECIAL_INTID_BASE = _SPI["kSpecialIntidBase"]

# What the firmware prints when it has failed, and when a guest exits.
# Read here so a verifier, a console classifier and the firmware cannot
# hold three spellings of one string.
PANIC_PREFIX = read_string_define(HAL_PANIC, "kPrefix")
DEMO_EXIT_LOG = read_string_define(GUEST_CONSOLE, "kExitLog")


def validate_guest(where: str, spec: dict) -> int:
    """Reject a guest spec the ABI cannot honour; return its vCPU count. `where` names it in the diagnostic."""
    requested = spec.get("vcpus", 1)
    try:
        vcpus = int(requested)
    except (TypeError, ValueError):
        sys.exit(f"{where}: vcpus must be an integer (got {requested!r})")
    if not 1 <= vcpus <= MAX_VCPUS_PER_VM:
        sys.exit(f"{where}: vcpus {vcpus} (supported: 1..{MAX_VCPUS_PER_VM})")

    uart = spec.get("uart", "none")
    if uart not in UART_KINDS:
        sys.exit(f"{where}: uart '{uart}' (supported: {', '.join(UART_KINDS)})")
    return vcpus
