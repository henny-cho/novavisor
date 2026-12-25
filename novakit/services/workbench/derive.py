"""Firmware bit encodings, decoded once on the bridge before they reach the wire.

An observation opts in through `Obs.shape`, since only it knows whether all-bits-set means "none" or "all".
"""

from __future__ import annotations

from collections.abc import Callable

from ...core import config
from ...image import abi, elfsym, observe
from . import translation

Shape = Callable[[object, elfsym.TypeInfo], object]

# ICH_LR<n>_EL2 and ICH_VMCR_EL2 field positions, from the GICv3 register
# header the firmware's delivery logic compiles against. One definition, so
# there is nothing for a test to keep equal — a rename fails here on import.
_GICV3 = config.REPO / "src" / "nova" / "arch" / "gicv3" / "regs.h"
_VMCR = abi.read_defines(
    _GICV3, ["NOVA_ICH_VMCR_VENG1", "NOVA_ICH_VMCR_VPMR_SHIFT", "NOVA_ICH_VMCR_VPMR_MASK"]
)
_LR = abi.read_defines(
    _GICV3,
    [
        "NOVA_ICH_LR_STATE_MASK",
        "NOVA_ICH_LR_GROUP1",
        "NOVA_ICH_LR_EOI",
        "NOVA_ICH_LR_PRIORITY_SHIFT",
        "NOVA_ICH_LR_VINTID_MASK",
    ],
)
_STATE_SHIFT = (_LR["NOVA_ICH_LR_STATE_MASK"] & -_LR["NOVA_ICH_LR_STATE_MASK"]).bit_length() - 1
_STATE = {0: None, 1: "pending", 2: "active", 3: "pending+active"}

# ESR_EL2 field positions, from the header esr.hpp derives its own
# constants from. The class *names* are not here: they come from that
# header's enum through DWARF, which the bridge can already read.
_ESR = abi.read_defines(
    config.REPO / "src" / "nova" / "arch" / "esr_fields.h",
    ["NOVA_ESR_EC_SHIFT", "NOVA_ESR_EC_MASK", "NOVA_ESR_IL_SHIFT", "NOVA_ESR_ISS_MASK"],
)

# Where SPI numbering starts: bit 0 of every SPI word in the emulated
# distributor is this INTID (vgic::kNumPrivate is the same constant).
_SPI_BASE = abi.SPI_INTID_BASE


def none_if_unset(value: object, info: elfsym.TypeInfo) -> object:
    """Turn the firmware's all-bits-set "none" sentinel into null, in a scalar or each entry of an array.

    The sentinel's width comes from the DWARF type, so no constant is read twice.
    """
    if info.kind == "array":
        return [none_if_unset(item, info.element) for item in value]
    if info.kind in ("uint", "pointer") and value == (1 << (info.size * 8)) - 1:
        return None
    return value


def _binding(token: object) -> dict:
    """Return the physical interrupt an EoI token holds open, or no fields at all when it holds none.

    Omitted rather than nulled, so "no physical origin" never looks like "origin unknown".
    """
    if not isinstance(token, dict) or not token.get("generation"):
        return {}
    return {"pintid": token["physical_intid"], "generation": token["generation"]}


def vgic_inflight(value: object, info: elfsym.TypeInfo) -> object:
    """Return, per vCPU, the list registers carrying an interrupt, each joined with its EoI token's binding."""
    del info  # the shape is fixed by the register, not by the type
    per_vcpu = []
    for cpu in value:
        live = []
        tokens = cpu.get("lr_token") or []
        for slot, raw in enumerate(cpu["lr"]):
            state = _STATE[(raw & _LR["NOVA_ICH_LR_STATE_MASK"]) >> _STATE_SHIFT]
            if state is None:  # 00: the entry holds nothing
                continue
            live.append(
                {
                    "slot": slot,
                    "vintid": raw & _LR["NOVA_ICH_LR_VINTID_MASK"],
                    "state": state,
                    "group1": bool(raw & _LR["NOVA_ICH_LR_GROUP1"]),
                    "prio": (raw >> _LR["NOVA_ICH_LR_PRIORITY_SHIFT"]) & 0xFF,
                    "eoi": bool(raw & _LR["NOVA_ICH_LR_EOI"]),
                }
                | _binding(tokens[slot] if slot < len(tokens) else None)
            )
        per_vcpu.append(live)
    return per_vcpu


def vgic_posted(value: object, info: elfsym.TypeInfo) -> object:
    """Return, per VM, the SPI tokens bound but not yet moved into a list register.

    `refill()` moves a token into `lr_token` and clears it here, so a valid token is in exactly one place.
    """
    del info
    return [
        [
            {
                "spi": index,
                "vintid": token["virtual_intid"],
                "pintid": token["physical_intid"],
                "generation": token["generation"],
            }
            for index, token in enumerate(vm)
            if token.get("generation")
        ]
        for vm in value
    ]


def _spi_intids(word: int) -> list[int]:
    """The interrupts a one-word SPI bitmap names."""
    return [_SPI_BASE + bit for bit in range(word.bit_length()) if word >> bit & 1]


def vgic_dist(value: object, info: elfsym.TypeInfo) -> object:
    """The emulated distributor as the interrupts its bitmaps name.

    Only set bits travel, as the INTIDs a guest sees, so no reader needs
    the SPI base or which word is which — the timer queue's idiom."""
    del info
    return [
        {
            # A control register is a bit pattern, so it reads as one.
            "ctlr": f"{vm['ctlr']:#x}",
            "group1": _spi_intids(vm["spi_group"]),
            "enabled": _spi_intids(vm["spi_enabled"]),
            "pending": _spi_intids(vm["spi_pending"]),
        }
        for vm in value
    ]


def _held(pending: int, enabled: int, prio: list[int], first: int) -> list[dict]:
    """The interrupts a bank's pending word names, each with what the guest set for it."""
    return [
        {"intid": first + bit, "enabled": bool(enabled >> bit & 1), "prio": prio[bit]}
        for bit in range(pending.bit_length())
        if pending >> bit & 1
    ]


def vgic_held_spis(value: object, info: elfsym.TypeInfo) -> object:
    """Per VM, the SPIs pending outside the list registers, with the route the guest wrote for each."""
    del info
    return [
        [
            held | {"route": vm["spi_route"][held["intid"] - _SPI_BASE]}
            for held in _held(vm["spi_pending"], vm["spi_enabled"], vm["spi_prio"], _SPI_BASE)
        ]
        for vm in value
    ]


def vgic_held_privates(value: object, info: elfsym.TypeInfo) -> object:
    """Per vCPU slot, the SGIs and PPIs pending outside the list registers."""
    del info
    banks = [cpu["redist"] for cpu in value]
    return [_held(bank["pending"], bank["isenabler0"], bank["prio"], 0) for bank in banks]


def vgic_mask(value: object, info: elfsym.TypeInfo) -> object:
    """What each vCPU lets through once an interrupt is in a list register: the priority it must be below, and
    whether its group is enabled at all."""
    del info
    return [
        {
            "mask": cpu["vmcr"] >> _VMCR["NOVA_ICH_VMCR_VPMR_SHIFT"] & _VMCR["NOVA_ICH_VMCR_VPMR_MASK"],
            "group1": bool(cpu["vmcr"] & _VMCR["NOVA_ICH_VMCR_VENG1"]),
        }
        for cpu in value
    ]


def trap_syndrome(value: object, info: elfsym.TypeInfo) -> object:
    """Return each vCPU's last trap as ESR, decoded EC/IL/ISS, FAR and ELR, or None before any trap.

    The EC travels as a number the topology names; a latched sample says what happened, never how often.
    """
    del info
    out = []
    for slot in value:
        context = slot.get("ctx") if isinstance(slot, dict) else None
        raw = int(context.get("esr", 0)) if context else 0
        if not raw:  # nothing has trapped on this slot yet
            out.append(None)
            continue
        out.append(
            {
                "esr": f"{raw:#x}",
                "ec": (raw >> _ESR["NOVA_ESR_EC_SHIFT"]) & _ESR["NOVA_ESR_EC_MASK"],
                "il": (raw >> _ESR["NOVA_ESR_IL_SHIFT"]) & 1,
                "iss": f"{raw & _ESR['NOVA_ESR_ISS_MASK']:#x}",
                "far": f"{int(context.get('far', 0)):#x}",
                "elr": f"{int(context.get('elr', 0)):#x}",
            }
        )
    return out


# The VM power-state word's fields, from the header whose pure transitions are the only writers.
_CLAIM = abi.read_constexprs(
    config.component_dir("vm_power") / "include" / "vm_power" / "claim_model.hpp",
    wanted={"kPhaseShift", "kStopBit", "kOnBit", "kOriginShift", "kOriginMask", "kEpochMask"},
)
# How many warm resets a VM may spend between cold starts, which `smp.budget` counts up to.
MAX_RESTARTS = abi.read_constexprs(
    config.component_dir("vm_power") / "include" / "vm_power" / "lifecycle_model.hpp", wanted={"kMaxRestarts"}
)["kMaxRestarts"]
_ORIGINS = abi.read_names(abi.TRACE_RING, "NOVA_TRACE_BY_")


def claim_words(value: object, info: elfsym.TypeInfo) -> object:
    """Each VM's power state as its fields: the phase number (named by the topology), stop, on, epoch, and who
    asked for the lifecycle it is in or last went through, None before the first."""
    del info
    return [
        {
            "phase": word >> _CLAIM["kPhaseShift"],
            "stop": bool(word & _CLAIM["kStopBit"]),
            "on": bool(word & _CLAIM["kOnBit"]),
            "epoch": word & _CLAIM["kEpochMask"],
            "by": _ORIGINS[origin] if (origin := word >> _CLAIM["kOriginShift"] & _CLAIM["kOriginMask"]) else None,
        }
        for word in value
    ]


def enum_vocabulary(view: observe.View | None) -> dict[str, dict[int, str]]:
    """Return names for the coded fields the board shows (`esr_ec`, `lifecycle_phase`) from the build's view.

    No image, or an enum optimized out of the DWARF, yields no names rather than failing.
    """
    if view is None:
        return {}
    keys = {"esr_ec": observe.EC_ENUM, "lifecycle_phase": observe.PHASE_ENUM}
    return {key: view.enums[enum] for key, enum in keys.items() if view.enums.get(enum)}


def guest_table(value: object, info: elfsym.TypeInfo) -> object:
    """Return the guest table, keeping only what places a guest."""
    del info
    return [
        {
            "vm": index,
            "vmid": entry["vmid"],
            # In hex, as every other address is, and the length that goes with them.
            "ipa": f"{entry['ipa_base']:#x}",
            "pa": f"{entry['load_pa']:#x}",
            "size": f"{entry['ipa_size']:#x}",
            "vcpus": entry["vcpus"],
            "cpu": entry["cpu"],
            "uart": entry["uart"],
            "auto_start": entry["auto_start"],
        }
        for index, entry in enumerate(value)
    ]


def ivc_rings(value: object, info: elfsym.TypeInfo) -> object:
    """Each ring's indices as they run, how many slots lie between them, and the slot read next.

    The indices are guest memory and wrap at 32 bits. Further apart than the ring has slots, they are no ring's: the
    guests keep something else in the page, or broke it. Nothing is said to be held then.
    """
    del info
    rings = {}
    for name, ring in value.items():
        apart = (ring["widx"] - ring["ridx"]) & 0xFFFF_FFFF
        rings[name] = {
            "widx": f"{ring['widx']:#x}",
            "ridx": f"{ring['ridx']:#x}",
            "used": apart if apart <= len(ring["slots"]) else None,
            "tail": ring["ridx"] % len(ring["slots"]),
            "slots": [f"{word:#x}" for word in ring["slots"]],
        }
    return rings


def timer_heads(value: object, info: elfsym.TypeInfo) -> object:
    """Each core's queue as the timer it will fire next, by address, or None when nothing is armed.

    The address is what the topology's `timers` table names, so the
    owner travels once rather than with every snapshot.
    """
    del info
    return [f"{head:#x}" if head else None for head in value]


def armed_deadlines(value: object, info: elfsym.TypeInfo) -> object:
    """Each timer as the deadline it will fire at, None where it will not: no queue holds it, though it keeps its last
    one, or it is armed for never."""
    deadline = next(field.type for field in info.element.fields if field.name == "deadline_")
    return [none_if_unset(timer["deadline_"], deadline) if timer["queue_"] else None for timer in value]


def smmu_streams(value: object, info: elfsym.TypeInfo) -> object:
    """Return each configured stream table entry as what it lets a device do.

    `translate` with its VMID and Stage 2 root, `abort` (every transaction refused), or `config:<bits>`
    for any other configuration; unconfigured streams are omitted.
    """
    del info
    ste = translation.STE
    streams = []
    for stream_id, words in enumerate(value):
        if not words[0] & ste["kValid"]:
            continue
        config = (words[0] & ste["kConfigMask"]) >> ste["kConfigShift"]
        entry = {"stream": stream_id}
        if config == ste["kStage2Only"]:
            # Hex: a root is an address, and past 2^53 a JSON number is
            # no longer the one that was sent.
            entry |= {
                "state": "translate",
                "vmid": words[2] & ste["kVmidMask"],
                "root": f"{words[3] & ste['kS2ttbMask']:#x}",
            }
        elif config == 0:
            # Valid and translating nothing: every transaction refused.
            # What a quarantine after a fault leaves behind.
            entry["state"] = "abort"
        else:
            entry["state"] = f"config:{config:#05b}"
        streams.append(entry)
    return streams
