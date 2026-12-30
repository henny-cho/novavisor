"""A manifest turned into the artifacts a run needs.

The guest binaries, the hypervisor ELF that carries them, the QEMU argv — and
the scenario that ties them to what the run must print.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

from ..core import board, config, cpu_profiles
from ..image import observe
from . import cmake, expect
from . import manifest as manifests

GUESTS = "the demo guests"  # what a failed build of them is called


def build_demos() -> Path:
    # Configure once; rebuild is cheap.
    demo_build = config.DEMO_BUILD_DIR
    with cmake.sole_builder():
        if not (demo_build / "build.ninja").exists():
            demo_build.mkdir(parents=True, exist_ok=True)
            cmake.step(
                GUESTS,
                [
                    "cmake",
                    "-S",
                    str(config.DEMO_DIR),
                    "-B",
                    str(demo_build),
                    "-G",
                    "Ninja",
                    "-DCMAKE_C_COMPILER=aarch64-none-elf-gcc",
                    "-DCMAKE_ASM_COMPILER=aarch64-none-elf-gcc",
                    "-DCMAKE_SYSTEM_NAME=Generic",
                    "-DCMAKE_SYSTEM_PROCESSOR=aarch64",
                    "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY",
                ],
            )
        cmake.step(GUESTS, ["cmake", "--build", str(demo_build)])
    return demo_build


def resolve_guest_binary(demo_name: str, demo_build: Path, binary: str) -> Path:
    # Search order: custom-built demo artifacts, then external cache for
    # prebuilt/reference images (Zephyr, Linux).
    candidates = [
        demo_build / demo_name / binary,
        config.REPO / "external" / "cache" / "guests" / demo_name / binary,
    ]
    for c in candidates:
        if c.exists():
            return c
    # External images are fetched explicitly, never as a run side effect.
    hint = (
        f"\nRun: ./nova demo fetch {manifests.demo_id(demo_name)}"
        if manifests.fetch_script(demo_name) is not None
        else ""
    )
    sys.exit(
        f"nova demo: guest binary not found for '{demo_name}': "
        f"tried {', '.join(str(c) for c in candidates)}{hint}"
    )


def prepare_payload_manifest(demo_name: str, demo_build: Path, manifest: dict) -> Path:
    """The manifest's guests, each binary where this build has it."""
    path = config.BUILD_ROOT / "payload-manifests" / f"{demo_name}.yml"
    write_payload_manifest(path, {
        vm: resolve_guest_binary(demo_name, demo_build, binary) for vm, binary in manifest.get("guests", {}).items()
    })
    return path


def write_payload_manifest(path: Path, binaries: dict[str, Path]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    payloads = {vm: str(binary.resolve()) for vm, binary in binaries.items()}
    content = f"{json.dumps({'payloads': payloads}, indent=2)}\n"
    if not path.exists() or path.read_text() != content:
        path.write_text(content)


def build_qemu_cmd(
    elf: Path,
    guest_config: Path,
) -> list[str]:
    return board.command(kernel=elf, cpu_model=runtime_cpu(elf), guest_config=guest_config)


def runtime_cpu(elf: Path) -> str:
    """The QEMU CPU model this image was configured to run on, read from its own view.

    A missing or stale view fails by name rather than falling back to the baseline core.
    """
    return cpu_profiles.runtime_profile(observe.view_of(elf).runtime_cpu).qemu


def scenario_for(
    name: str,
    demo_manifest: dict,
    variant: dict,
    *,
    into: Path | None,
    demo_build: Path | None = None,
) -> expect.Scenario:
    """Build everything the variant needs, its image kept at `into`, and state what its run must do."""
    forbidden = manifests.manifest_pattern_list(demo_manifest, "forbid")
    steps = tuple(variant.get("steps", []))
    if forbidden and not steps:
        raise SystemExit("[nova demo] manifest 'forbid' requires steps")

    if demo_build is None:
        demo_build = build_demos()
    payloads = prepare_payload_manifest(name, demo_build, demo_manifest)
    spec = cmake.BuildSpec.of(
        preset=manifests.variant_preset(variant),
        config_path=manifests.variant_config(variant),
        payloads_path=payloads,
    )
    elf = cmake.build(spec, into)

    return expect.Scenario(
        label=name if "name" not in variant else f"{name}[{variant['name']}]",
        phase=demo_manifest.get("phase"),
        command=tuple(build_qemu_cmd(elf, spec.config_path)),
        timeout_seconds=int(demo_manifest.get("timeout_seconds", 30)),
        steps=steps,
        forbidden_patterns=forbidden,
        elf=elf,
        expects_panic=bool(variant.get("expects_panic", demo_manifest.get("expects_panic", False))),
    )
