"""A walk asked of the bridge while its run goes on."""

from __future__ import annotations

import asyncio
import json
import threading
import unittest

from tests.support import bridge as support
from tests.support.page_tables import Walkable


class BridgeProbeTest(Walkable, unittest.IsolatedAsyncioTestCase):
    """The walk, reached the way a client reaches it.

    The probe uplink has no precondition, so the dispatch test, which walks only handlers that have
    one, never reaches this seam. That a second reader does not starve the first, and a stamp stays
    with its reading, are facts of the published region, checked against a real layout elsewhere.
    """

    def bridge(self, live=None, topology: dict | None = None):
        bridge = support.bridge()
        if topology is not None:
            bridge.session.adopt_memory_map(topology)
        bridge._poller_service.provider = live
        bridge.store.drain()
        return bridge

    @staticmethod
    def _ask(bridge, **data) -> None:
        support.ask(bridge, json.dumps({"topic": "probe", "data": data, "request_id": "probe:1"}))

    async def answered(self, bridge, **data) -> dict:
        self._ask(bridge, **data)
        await bridge.settled()
        found = [f["data"] for f in support.heard(bridge) if f["topic"] == "probe"]
        self.assertEqual(len(found), 1, f"expected one answer, got {found}")
        return found[0]

    async def refused(self, bridge, **data) -> str:
        self._ask(bridge, **data)
        await bridge.settled()
        said = [
            f["data"]["reason"]
            for f in support.heard(bridge)
            if f["data"].get("event") == "uplink-rejected"
        ]
        self.assertEqual(len(said), 1, f"expected one refusal, got {said}")
        self.assertTrue(said[0].startswith("probe: "), said[0])
        return said[0]

    async def test_the_bridge_closes_a_guest_address_to_a_physical_one(self):
        """The whole chain in one answer: the guest's own tables give an
        IPA, and the translation beneath says where that physically is.
        Held apart, the reader would be doing the second walk."""
        bridge = self.bridge(self.live(), self.topology())
        answer = await self.answered(bridge, regime="vm0.v0.el1.low", address="0x1000")
        self.assertEqual(answer["probe"]["output"], "0x400000")
        self.assertEqual(answer["through"]["regime"], "vm0.cpu")
        self.assertEqual(answer["through"]["probe"]["output"], f"{self.GUEST_BLOCK + 0x400000:#x}")

    async def test_a_run_with_no_tables_published_is_refused(self):
        reason = await self.refused(self.bridge(self.live()), regime="vm0.cpu")
        self.assertIn("no page tables", reason)

    async def test_a_replay_is_told_which_half_it_is_missing(self):
        """A recording holds the tables EL2 built. It does not hold the
        register a guest's own walk starts from, because that moves."""
        bridge = self.bridge(None, self.topology())
        self.assertIn("nothing publishes it here", await self.refused(bridge, regime="vm0.v0.el1.low"))

    async def test_a_half_the_guest_turned_off_is_refused_by_name(self):
        bridge = self.bridge(self.live(), self.topology(high=True))
        reason = await self.refused(bridge, regime="vm0.v0.el1.high")
        self.assertIn("not translating now", reason)

    async def test_a_bank_torn_past_a_whole_turn_is_refused_not_answered(self):
        """An observation's limit, said as one. A fault is the machine's
        answer and travels inside the probe; this is the bridge saying
        it could not take a reading."""
        bridge = self.bridge(self.live(tears=1 << 30), self.topology())
        reason = await self.refused(bridge, regime="vm0.v0.el1.low")
        self.assertIn("publisher is inside the window", reason)

    async def test_an_answer_for_a_run_that_has_ended_is_dropped(self):
        """The map is of addresses that machine held. Published after a
        restart it describes one that no longer exists, and nothing on
        the screen would say so."""
        hold = threading.Event()
        live = self.live(hold=hold)
        bridge = self.bridge(live, self.topology())
        support.stand_running(bridge)
        self._ask(bridge, regime="vm0.v0.el1.low", address="0x1000")
        loop = asyncio.get_running_loop()
        await loop.run_in_executor(None, live.reading.wait, 5)
        support.stand_running(bridge, 2)
        hold.set()
        await bridge.settled()
        self.assertEqual([f for f in support.heard(bridge) if f["topic"] == "probe"], [])
