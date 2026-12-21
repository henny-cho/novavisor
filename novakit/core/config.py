"""Repository paths, pinned tool versions, and command environments."""

from __future__ import annotations

import os
import re
from pathlib import Path

PACKAGE = Path(__file__).resolve().parents[1]
REPO = PACKAGE.parent
BUILD_ROOT = REPO / "build"
DEMO_DIR = REPO / "demo"
DEMO_BUILD_DIR = BUILD_ROOT / "demo"
DEFAULT_CONFIG = REPO / "configs" / "default.yml"
DEFAULT_PAYLOADS = REPO / "configs" / "payloads.yml"
VERSION_SOURCE = PACKAGE / "tool-versions.env"
HV_PRESET = os.environ.get("NOVA_HV_PRESET", "aarch64-debug")
WEB_DIR = REPO / "web"
WORKBENCH_UI_DIR = WEB_DIR / "workbench"


def component_dir(name: str) -> Path:
    """The component's directory, found by name the way the build finds it: src/components/<group>/<name>."""
    matches = sorted((REPO / "src" / "components").glob(f"*/{name}/CMakeLists.txt"))
    if len(matches) != 1:
        raise RuntimeError(f"component {name!r}: expected one src/components/<group>/{name}, found {len(matches)}")
    return matches[0].parent


BOARD_DIR = REPO / "src" / "hal" / "board"
_VARIANT_OF = re.compile(r'^set\(NOVA_BOARD_VARIANT_OF\s+"?(\w+)"?\)', re.MULTILINE)


def board_machine_dir(board: str) -> Path:
    """The board whose machine this one runs, the way the build resolves it: board.cmake's
    NOVA_BOARD_VARIANT_OF, else the board itself."""
    variant = _VARIANT_OF.search((BOARD_DIR / board / "board.cmake").read_text())
    return BOARD_DIR / (variant.group(1) if variant else board)


# A version, a digest, a tag, a commit. Deliberately narrower than what
# bash would accept: `$(…)`, backticks and `${…}` are all ordinary
# characters to this file's own grammar but commands to the shell that
# sources it, so the charset is the guard rather than a list of
# forbidden shapes.
_ENTRY = re.compile(r"([A-Z][A-Z0-9_]*)=([A-Za-z0-9_.:/+-]+)")
_SHA256 = re.compile(r"[0-9a-f]{64}")


def tool_versions() -> dict[str, str]:
    """Every pinned version, read the way bash reads the same file.

    The file is sourced by the bootstrap script before any Python exists,
    so it must stay assignments of literal text and nothing else.
    Anything the shell would expand or run, or a digest too short to
    identify an archive, is refused here rather than trusted downstream.
    """
    entries: dict[str, str] = {}
    for raw in VERSION_SOURCE.read_text().splitlines():
        # A stray carriage return would reach bash as part of the value
        # and Python as nothing, which is one file with two readings.
        if raw.endswith("\r"):
            raise RuntimeError(f"{VERSION_SOURCE}: CRLF line ending: {raw!r}")
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        match = _ENTRY.fullmatch(line)
        if match is None:
            raise RuntimeError(f"{VERSION_SOURCE}: not a plain assignment: {raw!r}")
        name, value = match.groups()
        if "SHA256" in name and not _SHA256.fullmatch(value):
            raise RuntimeError(f"{VERSION_SOURCE}: {name} is not a sha256 digest")
        entries[name] = value
    return entries


def tool_version(name: str) -> str:
    override = os.environ.get(name)
    if override:
        return override
    versions = tool_versions()
    if name not in versions:
        raise RuntimeError(f"missing {name} in {VERSION_SOURCE}")
    return versions[name]


def command_env() -> dict[str, str]:
    env = os.environ.copy()
    toolchain = REPO / ".toolchain" / "current" / "bin"
    if toolchain.is_dir():
        path = env.get("PATH", "")
        entries = path.split(os.pathsep)
        if str(toolchain) not in entries:
            env["PATH"] = f"{toolchain}{os.pathsep}{path}"
    env.setdefault("CPM_SOURCE_CACHE", str(REPO / "external" / "cache" / "cpm"))
    return env
