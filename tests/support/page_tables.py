"""One VM's page tables as a copy of memory, and banks published over it."""

from __future__ import annotations

import threading

from novakit.image import elfsym
from novakit.machine import observations, regimes, snapshot, translation


class Published:
    """A copy standing in for live memory, with banks published over it.

    A walk reads its tables and its root bank from one reader, so this offers both. Each look takes
    the next listed bank and the last repeats, which moves a root under a walk; tears are dealt on
    demand, for the wait a publisher's window needs.
    """

    period_us = round(1_000_000 / observations.PUBLISH_HZ)

    def __init__(
        self,
        tables,
        *looks: list[dict],
        stamp: int | None = None,
        tears: int = 0,
        hold: threading.Event | None = None,
    ):
        self._tables = tables
        self._looks = looks
        self._taken = 0
        self._stamp = stamp
        self.tears = tears
        # A reader stopped mid-walk, for putting a restart in the middle
        # of one. `reading` says it has arrived; `hold` lets it out.
        self._hold = hold
        self.reading = threading.Event()
        self.asked: list[tuple[str, ...]] = []  # the fields each look was for

    def read_bytes(self, pa: int, size: int) -> bytes:
        return self._tables.read_bytes(pa, size)

    def read(self, obs, *, live: bool = True, since: int | None = None):
        del live, since
        self.asked.append(obs.fields)
        self.reading.set()
        if self._hold is not None:
            self._hold.wait(timeout=5)
        if self.tears:
            self.tears -= 1
            raise elfsym.TornRead(f"{obs.topic}: the publisher is inside the window")
        banks = self._looks[min(self._taken, len(self._looks) - 1)]
        self._taken += 1
        return snapshot.Reading(banks, stamp=self._stamp)


class Walkable:
    """One VM's two Stage 2 translations and one guest's own, as a walkable topology.

    A mixin, so one page-table geometry serves both what the walk returns and what the bridge does
    with it; two copies could describe different machines.
    """

    GIB = translation.STAGE2.span(0)
    MIB2 = translation.STAGE2.span(1)
    ROOT = 0x4000_0000
    LEAF = 0x4000_1000
    DMA_ROOT = 0x4000_2000
    DMA_LEAF = 0x4000_3000
    # A guest's own Stage 1 tables. They live where the CPU's Stage 2
    # already maps the guest's first block — IPA 0 onto PA 0x80000000 —
    # so a walk that skipped the second translation would read the wrong
    # gigabyte and no mapping has to be added for them.
    GUEST_BLOCK = 0x8000_0000
    GUEST_L1 = 0x8010_0000
    GUEST_L2 = 0x8010_1000
    GUEST_L3 = 0x8010_2000

    def _regime(self, role: str, root: int) -> dict:
        return {
            "id": f"vm0.{role}",
            "label": f"VM 0 · {role.upper()}",
            "role": role,
            "vm": 0,
            "kind": "stage2",
            "root": f"{root:#x}",
            "tables": 6,
            "ground": regimes.CAPTURED,
            "space": "vm0.ipa",
        }

    def setUp(self):
        # Two Stage 2 table sets for one VM, overlapping but not equal:
        # the CPU reaches four 2 MiB blocks from zero, the device reaches
        # the first two and one block the CPU has no mapping for.
        block = 0x8000_0000 | 0x7FC | 0b01  # desc::kAttrNormalRwx, a block
        words = {
            f"{self.ROOT:#x}": f"{self.LEAF | 0b11:#x}",
            f"{self.DMA_ROOT:#x}": f"{self.DMA_LEAF | 0b11:#x}",
        }
        for slot in range(4):
            words[f"{self.LEAF + slot * 8:#x}"] = f"{block + slot * self.MIB2:#x}"
        for slot in (0, 1, 8):
            words[f"{self.DMA_LEAF + slot * 8:#x}"] = f"{block + slot * self.MIB2:#x}"
        # The guest's three levels, pointing at each other by IPA.
        words[f"{self.GUEST_L1:#x}"] = f"{self.ipa_of(self.GUEST_L2) | 0b11:#x}"
        words[f"{self.GUEST_L2:#x}"] = f"{self.ipa_of(self.GUEST_L3) | 0b11:#x}"
        words[f"{self.GUEST_L3 + 8:#x}"] = f"{0x0040_0000 | 0x7C0 | 0b11:#x}"  # VA 0x1000 -> IPA 0x400000
        self.captured = {
            "regimes": [self._regime("cpu", self.ROOT), self._regime("dma", self.DMA_ROOT)],
            "extents": [[f"{self.ROOT:#x}", 16384], [f"{self.GUEST_BLOCK:#x}", self.MIB2]],
            "words": words,
        }

    @classmethod
    def ipa_of(cls, pa: int) -> int:
        """The IPA the CPU's Stage 2 maps onto this address."""
        return pa - cls.GUEST_BLOCK

    def _guest(self, high: bool) -> dict:
        return {
            "id": f"vm0.v0.el1.{'high' if high else 'low'}",
            "label": "VM 0 · vCPU 0 · EL1",
            "role": f"el1.{'high' if high else 'low'}",
            "vm": 0,
            "vcpu": 0,
            "kind": f"guest-stage1-{'high' if high else 'low'}",
            "tables": 0,
            "ground": regimes.LIVE,
            "space": "vm0.v0.va",
        }

    # A bank as the S layer publishes one: hex words, MMU on, 4K over 32
    # bits so the fake memory can hold the tables.
    @property
    def BANK(self) -> list[dict]:  # noqa: N802 — a published bank, spelled as the wire does
        return [
            {
                "el1": {
                    "sctlr": "0x1",  # MMU on
                    "tcr": "0x803520",  # 4K over 32 bits, high half disabled
                    "ttbr0": f"{self.ipa_of(self.GUEST_L1):#x}",
                    "ttbr1": "0x0",
                    "mair": "0x40044ffff",  # Linux's: index 0 is Normal WB, where EL2's is a device
                }
            }
        ]

    def topology(self, *, high: bool = False) -> dict:
        """The captured tables plus one of the guest's halves, listed.

        The low half is the one this guest has enabled; the high one is
        listed to ask what happens when a regime exists on the topology
        and the register behind it says the guest turned it off.
        """
        return self.captured | {"regimes": [*self.captured["regimes"], self._guest(high=high)]}

    def live(self, *looks: list[dict], **held) -> Published:
        """This VM's memory and the banks rooting it, from one reader."""
        return Published(regimes.Tables.of(self.captured), *(looks or (self.BANK,)), **held)
