"""Event vocabulary, owned in exactly one place.

The bridge classifies with these names and the UI renders them verbatim from the `topo` snapshot; a
contract test holds every firmware log tag to a badge.
"""

from __future__ import annotations

from enum import StrEnum


class Layer(StrEnum):
    """Whose work something is, by the layer of the board it is drawn in. The UI gives each one colour."""

    EL2 = "el2"
    PE = "pe"
    IC = "ic"
    DEV = "dev"


class Badge(StrEnum):
    """Subsystem label attached to every classified console event."""

    TRAP = "TRAP"
    IRQ = "IRQ"
    VGIC = "VGIC"
    GIC = "GIC"
    SCHED = "SCHED"
    SMP = "SMP"
    PSCI = "PSCI"
    DMA = "DMA"
    SMMU = "SMMU"
    WDG = "WDG"
    BOOT = "BOOT"
    MUX = "MUX"
    VUART = "VUART"
    FAULT = "FAULT"


# BOOT and FAULT are about the whole run, so they belong to no layer.
LAYER_OF: dict[Badge, Layer] = {
    Badge.TRAP: Layer.EL2,
    Badge.IRQ: Layer.IC,
    Badge.VGIC: Layer.EL2,
    Badge.GIC: Layer.IC,
    Badge.SCHED: Layer.EL2,
    Badge.SMP: Layer.PE,
    Badge.PSCI: Layer.EL2,
    Badge.DMA: Layer.DEV,
    Badge.SMMU: Layer.IC,
    Badge.WDG: Layer.EL2,
    Badge.MUX: Layer.EL2,
    Badge.VUART: Layer.EL2,
}


class Severity(StrEnum):
    INFO = "INFO"
    WARN = "WARN"
    CRIT = "CRIT"


def vocabulary() -> dict[str, list[dict[str, str]]]:
    """The vocabulary shipped to the UI inside the `topo` snapshot.

    Badges only: every event carries its own severity, so listing them
    here would be a second copy nothing reads."""
    return {"badges": [{"name": badge.value, "layer": LAYER_OF.get(badge, "")} for badge in Badge]}
