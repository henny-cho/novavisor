"""Firmware encodings decoded on the bridge."""

from __future__ import annotations

import unittest

from novakit.image import elfsym
from novakit.services.workbench import derive, translation
from novakit.services.workbench.observations import OBSERVATIONS, POLICY

# The STE field positions, from the header the encoder compiles against.
# Spelled out here they would be the copy the shape exists to avoid.
STE = translation.STE

U8 = elfsym.TypeInfo("uint", 1)
U64 = elfsym.TypeInfo("uint", 8)
BOOL = elfsym.TypeInfo("bool", 1)


class NoneIfUnsetTest(unittest.TestCase):
    def test_all_bits_set_becomes_null_at_any_width(self):
        # A sentinel such as kNoDeadline is ~0 of its own type, so the
        # width comes from the DWARF and no constant is read twice.
        self.assertIsNone(derive.none_if_unset((1 << 64) - 1, U64))
        self.assertIsNone(derive.none_if_unset(0xFF, U8))

    def test_a_real_value_is_untouched(self):
        self.assertEqual(derive.none_if_unset(0, U64), 0)
        self.assertEqual(derive.none_if_unset((1 << 64) - 2, U64), (1 << 64) - 2)
        # 0xFF is "none" for a byte and an ordinary number for a word.
        self.assertEqual(derive.none_if_unset(0xFF, U64), 0xFF)

    def test_it_walks_arrays_and_leaves_other_kinds_alone(self):
        array = elfsym.TypeInfo("array", 16, element=U64, count=2)
        self.assertEqual(derive.none_if_unset([(1 << 64) - 1, 0], array), [None, 0])
        self.assertIs(derive.none_if_unset(True, BOOL), True)

    def test_it_is_opt_in_per_observation(self):
        # A bitmap with every bit set means "all", not "none". Only the
        # observation knows which it holds, so nothing applies this
        # decoding to a topic that did not ask for it.
        wearing = {obs.topic for obs in OBSERVATIONS if obs.shape is derive.none_if_unset}
        self.assertTrue(wearing)
        for topic in ("sched.affinity", "vgic.dist", "ivc.page"):
            self.assertNotIn(topic, wearing)


class IvcRingsTest(unittest.TestCase):
    """How full a ring is, counted once for every place that says it."""

    def ring(self, widx: int, ridx: int) -> dict:
        page = {"ring0": {"widx": widx, "ridx": ridx, "slots": [0, 0xAB, 0, 0]}}
        return derive.ivc_rings(page, elfsym.TypeInfo("struct", 0))["ring0"]

    def test_the_indices_keep_running_and_what_lies_between_them_is_what_is_held(self):
        self.assertEqual(self.ring(6, 6)["used"], 0)
        self.assertEqual(self.ring(7, 3)["used"], 4)
        self.assertEqual(
            self.ring(7, 5), {"widx": "0x7", "ridx": "0x5", "used": 2, "tail": 1, "slots": ["0x0", "0xab", "0x0", "0x0"]}
        )

    def test_a_write_index_that_wrapped_is_still_ahead(self):
        self.assertEqual(self.ring(1, 0xFFFF_FFFF)["used"], 2)

    def test_a_pair_no_ring_can_hold_holds_nothing_and_keeps_its_indices(self):
        """A guest writes them: a mailbox in the same page, say, whose round count sits where a write index would."""
        self.assertEqual(self.ring(5, 1)["used"], 4, "a full ring is still one")
        self.assertIsNone(self.ring(6, 1)["used"])
        self.assertEqual(self.ring(689, 0)["widx"], "0x2b1")


class TimerHeadsTest(unittest.TestCase):
    """Each core's queue as the timer it fires next."""

    QUEUE = elfsym.TypeInfo("array", 0, element=elfsym.TypeInfo("pointer", 8, stride=64), count=2)

    def test_a_head_travels_as_the_address_the_topology_names(self):
        self.assertEqual(derive.timer_heads([0x4008_0040, 0], self.QUEUE), ["0x40080040", None])

    def test_an_idle_machine_reads_as_nothing_armed(self):
        self.assertEqual(derive.timer_heads([0, 0], self.QUEUE), [None, None])


class ArmedDeadlinesTest(unittest.TestCase):
    """A timer as the moment it will fire, if it will."""

    TIMER = elfsym.TypeInfo("struct", 64, fields=(elfsym.Field("deadline_", 8, U64),))

    def test_only_a_timer_that_will_fire_has_a_deadline(self):
        # A cancelled one keeps its last, and one armed past the end of the clock never comes due.
        timers = [{"queue_": 0x4008_0000, "deadline_": 900}, {"queue_": 0, "deadline_": 700},
                  {"queue_": 0x4008_0000, "deadline_": (1 << 64) - 1}]
        bank = elfsym.TypeInfo("array", 0, element=self.TIMER, count=3)
        self.assertEqual(derive.armed_deadlines(timers, bank), [900, None, None])


class ClaimWordsTest(unittest.TestCase):
    """A VM's power-state word as the facts it packs."""

    WORDS = elfsym.TypeInfo("array", 0, element=U64, count=2)

    def test_its_fields_come_apart(self):
        running = (1 << 59) | (5 << 56) | 3  # idle, on, last asked for by the watchdog, epoch 3
        stopping = (2 << 61) | (1 << 60) | (4 << 56) | 7  # quiescing, stop marked by the guest, epoch 7
        self.assertEqual(
            derive.claim_words([running, stopping, 0], self.WORDS),
            [
                {"phase": 0, "stop": False, "on": True, "epoch": 3, "by": "watchdog"},
                {"phase": 2, "stop": True, "on": False, "epoch": 7, "by": "guest"},
                {"phase": 0, "stop": False, "on": False, "epoch": 0, "by": None},
            ],
        )


class VgicInflightTest(unittest.TestCase):
    """A list register decoded as the interrupt it is carrying."""

    # Built the way the firmware builds one (make_lr, vgic_delivery.hpp),
    # from the same header, so the test states meaning and not bits.
    @staticmethod
    def lr(vintid, state, priority=0xA0, group1=True, eoi=False):
        raw = state << derive._STATE_SHIFT | vintid
        raw |= priority << derive._LR["NOVA_ICH_LR_PRIORITY_SHIFT"]
        if group1:
            raw |= derive._LR["NOVA_ICH_LR_GROUP1"]
        if eoi:
            raw |= derive._LR["NOVA_ICH_LR_EOI"]
        return raw

    @staticmethod
    def token(vintid, pintid, generation=1):
        return {"virtual_intid": vintid, "physical_intid": pintid, "generation": generation}

    #: An untracked slot: what post_private and post_spi leave behind.
    BARE = {"virtual_intid": 0, "physical_intid": 0, "generation": 0}

    def shadow(self, *rows, tokens=None):
        array = elfsym.TypeInfo("array", 8 * 16, element=U64, count=16)
        cpus = []
        for at, row in enumerate(rows):
            held = (tokens or {}).get(at, {})
            cpus.append({
                "lr": list(row) + [0] * (16 - len(row)),
                "lr_token": [held.get(slot, self.BARE) for slot in range(16)],
            })
        return derive.vgic_inflight(cpus, array)

    def test_only_entries_in_flight_travel(self):
        # The shadow is sized for the architectural 16 while the machine
        # reports four; sending it whole is 128 mostly-zero words.
        (live,) = self.shadow([self.lr(27, 1), 0, self.lr(33, 2), 0])
        self.assertEqual([entry["slot"] for entry in live], [0, 2])
        self.assertEqual([entry["vintid"] for entry in live], [27, 33])

    def test_every_state_encoding_is_named(self):
        (live,) = self.shadow([self.lr(1, 1), self.lr(2, 2), self.lr(3, 3)])
        self.assertEqual(
            [entry["state"] for entry in live], ["pending", "active", "pending+active"]
        )
        self.assertEqual(self.shadow([self.lr(4, 0)]), [[]])  # 00 holds nothing

    def test_the_fields_land_where_the_register_puts_them(self):
        (live,) = self.shadow([self.lr(27, 1, priority=0x80, group1=True, eoi=True)])
        self.assertEqual(
            live[0],
            {
                "slot": 0,
                "vintid": 27,
                "state": "pending",
                "group1": True,
                "prio": 0x80,
                "eoi": True,
            },
        )

    def test_each_vcpu_keeps_its_own_list(self):
        idle, busy = self.shadow([], [self.lr(30, 1)])
        self.assertEqual(idle, [])
        self.assertEqual([entry["vintid"] for entry in busy], [30])

    def test_a_tracked_interrupt_carries_the_silicon_it_came_from(self):
        # The whole point of the passthrough demos: which physical SPI is
        # behind the number the guest sees.
        (live,) = self.shadow([self.lr(37, 1)], tokens={0: {0: self.token(37, 106, 4)}})
        self.assertEqual(live[0]["vintid"], 37)
        self.assertEqual(live[0]["pintid"], 106)
        self.assertEqual(live[0]["generation"], 4)

    def test_an_untracked_interrupt_says_nothing_rather_than_null(self):
        # post_private and post_spi bind no token because there is no
        # physical interrupt behind them. Absent and null would read the
        # same on the wire, and they are not the same fact: one is "the
        # hypervisor made this", the other "we do not know".
        (live,) = self.shadow([self.lr(27, 1)])
        self.assertNotIn("pintid", live[0])
        self.assertNotIn("generation", live[0])

    def test_the_token_is_read_from_the_slot_it_belongs_to(self):
        # Tokens are indexed by list register, not by position in the
        # in-flight list. Reading them in order would attach the wrong
        # physical interrupt to the wrong virtual one.
        (live,) = self.shadow(
            [0, self.lr(37, 1), 0, self.lr(38, 2)],
            tokens={0: {1: self.token(37, 106), 3: self.token(38, 108)}},
        )
        self.assertEqual([(e["vintid"], e["pintid"]) for e in live], [(37, 106), (38, 108)])

    def test_a_shadow_with_no_token_array_still_decodes(self):
        # The manifest asks for both fields, but a decode that hard-fails
        # on a missing one turns a firmware rename into a blank panel
        # instead of a caught error.
        array = elfsym.TypeInfo("array", 8 * 16, element=U64, count=16)
        (live,) = derive.vgic_inflight([{"lr": [self.lr(27, 1)]}], array)
        self.assertEqual(live[0]["vintid"], 27)
        self.assertNotIn("pintid", live[0])


class VgicPostedTest(unittest.TestCase):
    """The hop before a list register: posted, not yet refilled."""

    SPIS = elfsym.TypeInfo("array", 0, element=U64, count=32)

    @staticmethod
    def bank(**bound):
        empty = {"virtual_intid": 0, "physical_intid": 0, "generation": 0}
        return [
            bound.get(f"s{spi}", empty)
            for spi in range(32)
        ]

    def test_only_bound_tokens_travel(self):
        vm0 = self.bank(s5={"virtual_intid": 37, "physical_intid": 106, "generation": 2})
        (posted, idle) = derive.vgic_posted([vm0, self.bank()], self.SPIS)
        self.assertEqual(
            posted, [{"spi": 5, "vintid": 37, "pintid": 106, "generation": 2}]
        )
        self.assertEqual(idle, [])

    def test_an_idle_machine_sends_an_empty_list_per_vm(self):
        self.assertEqual(derive.vgic_posted([self.bank()] * 4, self.SPIS), [[], [], [], []])

    def test_the_spi_index_is_the_bank_position(self):
        # The bank is indexed by SPI number minus the private range, and
        # the position is what lets a reader name the interrupt.
        vm0 = self.bank(s31={"virtual_intid": 63, "physical_intid": 200, "generation": 9})
        (posted, *_) = derive.vgic_posted([vm0], self.SPIS)
        self.assertEqual(posted[0]["spi"], 31)


class VgicDistTest(unittest.TestCase):
    """The emulated distributor as the interrupts its bitmaps name."""

    # Where SPI numbering starts, from the same header the shape reads,
    # so the test states which interrupt a bit is and not which number.
    BASE = derive._SPI_BASE

    @staticmethod
    def vm(**words):
        return {"ctlr": 0, "spi_group": 0, "spi_enabled": 0, "spi_pending": 0} | words

    def test_a_set_bit_travels_as_the_intid_a_guest_sees(self):
        (vm,) = derive.vgic_dist([self.vm(spi_enabled=0b101)], None)
        self.assertEqual(vm["enabled"], [self.BASE, self.BASE + 2])
        self.assertEqual((vm["group1"], vm["pending"]), ([], []))

    def test_an_untouched_distributor_names_nothing(self):
        # Only what is set travels, so an idle machine sends four empty
        # lists and the change gate emits them once.
        self.assertEqual(
            derive.vgic_dist([self.vm()] * 2, None),
            [{"ctlr": "0x0", "group1": [], "enabled": [], "pending": []}] * 2,
        )

    def test_the_control_register_stays_a_bit_pattern(self):
        (vm,) = derive.vgic_dist([self.vm(ctlr=0x12)], None)
        self.assertEqual(vm["ctlr"], "0x12")

    def test_only_what_waits_for_a_list_register_is_held_with_what_the_guest_set_for_it(self):
        prio, route = [0] * 32, [0] * 32
        prio[5], route[5] = 0xA0, 1
        vm = {"spi_enabled": 1 << 7, "spi_pending": 1 << 5 | 1 << 7, "spi_prio": prio, "spi_route": route}
        idle = {"spi_enabled": ~0 & 0xFFFF_FFFF, "spi_pending": 0, "spi_prio": prio, "spi_route": route}
        self.assertEqual(
            derive.vgic_held_spis([vm, idle], None),
            [[{"intid": self.BASE + 5, "enabled": False, "prio": 0xA0, "route": 1},
              {"intid": self.BASE + 7, "enabled": True, "prio": 0, "route": 0}], []],
        )

    def test_a_private_interrupt_is_held_by_its_own_vcpu(self):
        bank = {"pending": 1 << 27, "isenabler0": 0xFFFF, "prio": [0] * 27 + [0x80] + [0] * 4}
        self.assertEqual(
            derive.vgic_held_privates([{"redist": bank}, {"redist": bank | {"pending": 0}}], None),
            [[{"intid": 27, "enabled": False, "prio": 0x80}], []],
        )

    def test_a_vcpu_s_mask_is_two_facts_of_one_register(self):
        # Built from the header's fields, as the firmware's own reset value is.
        shift, veng1 = derive._VMCR["NOVA_ICH_VMCR_VPMR_SHIFT"], derive._VMCR["NOVA_ICH_VMCR_VENG1"]
        words = [{"vmcr": 0xF0 << shift | veng1}, {"vmcr": 0xFF << shift | 1 << 18}]
        self.assertEqual(
            derive.vgic_mask(words, None),
            [{"mask": 0xF0, "group1": True}, {"mask": 0xFF, "group1": False}],
        )

    def test_each_vm_keeps_its_own_bank(self):
        quiet, busy = derive.vgic_dist([self.vm(), self.vm(spi_pending=1 << 5)], None)
        self.assertEqual(quiet["pending"], [])
        self.assertEqual(busy["pending"], [self.BASE + 5])

    def test_a_full_word_names_every_spi_it_covers(self):
        # The reset state puts every SPI in Group 1, and the bitmap is
        # one register word wide.
        word = 0xFFFF_FFFF
        (vm,) = derive.vgic_dist([self.vm(spi_group=word)], None)
        self.assertEqual(len(vm["group1"]), word.bit_count())
        self.assertEqual(vm["group1"][-1], self.BASE + word.bit_length() - 1)

    def test_the_shape_has_the_last_word_on_this_topic(self):
        # `_hexify` runs after the shape, so a hex policy here would turn
        # the INTID lists into hex strings.
        self.assertIs(POLICY["vgic.dist"].shape, derive.vgic_dist)
        self.assertFalse(POLICY["vgic.dist"].hex)


class GuestTableTest(unittest.TestCase):
    def test_where_a_guest_is_placed_reads_in_hex(self):
        entry = {
            "vmid": 2, "ipa_base": 0x5000_0000, "load_pa": 0x5080_0000, "ipa_size": 0x800_0000, "vcpus": 1,
            "cpu": [1, 0], "uart": "Vuart", "auto_start": True, "entry_pc": 0x5000_0000,
        }
        (guest,) = derive.guest_table([entry], None)
        self.assertEqual((guest["ipa"], guest["pa"], guest["size"]), ("0x50000000", "0x50800000", "0x8000000"))
        self.assertEqual((guest["vm"], guest["vmid"], guest["cpu"]), (0, 2, [1, 0]))
        self.assertNotIn("entry_pc", guest)  # only what places a guest


class SmmuStreamTest(unittest.TestCase):
    """A stream table entry as what it lets a device do.

    The three states are the whole of DMA isolation: translating through
    a VM's own tables, aborted so every transaction is refused, or never
    configured at all.
    """

    ROOT = 0x4000_2000

    @staticmethod
    def entries(**configured):
        return [configured.get(f"s{stream}", [0] * 8) for stream in range(8)]

    def translating(self, vmid=3):
        words = [0] * 8
        words[0] = STE["kValid"] | (STE["kStage2Only"] << STE["kConfigShift"])
        words[2] = vmid
        words[3] = self.ROOT
        return words

    def aborted(self):
        words = [0] * 8
        words[0] = STE["kValid"]
        return words

    def test_a_translating_stream_names_the_tables_it_walks(self):
        (stream,) = derive.smmu_streams(self.entries(s2=self.translating()), None)
        self.assertEqual(stream["stream"], 2)
        self.assertEqual(stream["state"], "translate")
        self.assertEqual((stream["vmid"], int(stream["root"], 16)), (3, self.ROOT))

    def test_an_aborted_stream_translates_nothing(self):
        # Valid and configured to nothing: every transaction refused.
        # What a quarantine after a fault leaves behind.
        (stream,) = derive.smmu_streams(self.entries(s5=self.aborted()), None)
        self.assertEqual((stream["stream"], stream["state"]), (5, "abort"))
        self.assertNotIn("root", stream)

    def test_a_stream_that_was_never_configured_does_not_travel(self):
        # A board declares far more stream IDs than a run assigns.
        self.assertEqual(derive.smmu_streams(self.entries(), None), [])
