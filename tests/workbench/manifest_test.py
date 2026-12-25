"""What the manifest claims about the image, beyond resolving.

That every observation, table symbol and stop point resolves to its own address is
`checks.verify_manifest`, the static lane's `manifest` step. Here: the layouts the manifest reads
by hand, and the shape rules that hold with no image at all.
"""

from __future__ import annotations

import dataclasses
import importlib.util
import unittest
from unittest import mock

from novakit.image import abi, observe
from novakit.services import checks, steps
from novakit.services.workbench import (
    events,
    hardware,
    observations,
    snapshot,
    trace,
)
from tests.support import image as shared_image

# The extents the firmware's tables must have, from the headers that define them.
MAX_CPUS = hardware.platform()["NOVA_BOARD_SMP_CPUS"]
MAX_GUESTS = abi.MAX_GUESTS
MAX_VCPUS = abi.MAX_GUESTS * abi.MAX_VCPUS_PER_VM  # vCPU slots are flat: a fixed stride per guest

ELF = shared_image.ELF


class ManifestJoinTest(unittest.TestCase):
    """The build's question and the bridge's policy meet at the topic.

    Each half is valid alone, so half a manifest raises nothing: the panel is blank, or the value
    arrives at a rate nobody chose. Only the join sees both halves.
    """

    def test_a_policy_for_a_topic_nobody_resolves_is_refused(self):
        with mock.patch.dict(observations.POLICY, {"sched.ghost": observations.Policy()}):
            with self.assertRaises(SystemExit):
                observations._joined()

    def test_a_resolved_symbol_nobody_draws_is_refused(self):
        asked = (*observe.OBSERVED, observe.Want("sched.ghost", "nova::vcpu::g_sched"))
        with mock.patch.object(observe, "OBSERVED", asked):
            with self.assertRaises(SystemExit):
                observations._joined()


class ObservationWireTest(unittest.TestCase):
    """What the topology says about a topic beyond its value.

    Facts the UI cannot work out itself: how coarse the sample is, whether
    a run is held to it, what dates a hardware shadow, which are counters."""

    WORDS = {
        "timer.programmed": {"stamps": [""]},
        "dev.dma": {"stamps": ["deadline"]},
        "dev.heartbeat": {"stamps": [""]},
        "sched.cpu": {"stamps": ["since"]},
        "sched.run": {"stamps": ["blocked_at"]},
        "sched.slice": {"durations": [""]},
        "timer.cntvoff": {"durations": [""]},
    }

    def test_only_what_a_reader_consumes_travels(self):
        wire = observations.observation_rates(None, set())
        self.assertEqual(set(wire["sched.slots"]), {"rate", "asserted"})
        self.assertEqual(wire["ctx.el1"]["as_of"], "ctx.synced")
        for topic, info in wire.items():
            with self.subTest(topic=topic):
                self.assertLessEqual(
                    set(info), {"rate", "asserted", "as_of", "stamps", "durations"}
                )

    def test_a_counter_value_says_whether_it_is_a_moment_or_a_length(self):
        """A tick count is a moment or a length, and the two read alike.

        The image cannot separate them, so only the declaration is
        checkable — not the join's field list, which a shape rewrites."""
        wire = observations.observation_rates(None, set())
        for topic, words in self.WORDS.items():
            with self.subTest(topic=topic):
                self.assertEqual({key: wire[topic][key] for key in words}, words)
        for topic in ("sched.slots", "vgic.lr", "ctx.syndrome", "timer.queue"):
            self.assertNotIn("stamps", wire[topic])
            self.assertNotIn("durations", wire[topic])


class AdvertisedTopicTest(unittest.TestCase):
    """The topology advertises what this run's image can answer.

    Drawers are derived from the topics named, so one a subset profile
    never resolves grows a drawer the poller can never fill."""

    TOPICS = {obs.topic for obs in observations.OBSERVATIONS}

    def image(self, *lacking: str) -> observe.View:
        # What resolved is the whole question; `absent` is no complement
        # of it, carrying table symbols and enum names as well.
        return observe.View(resolved=dict.fromkeys(self.TOPICS - set(lacking)), symbols=None)

    def test_a_full_image_advertises_the_whole_manifest(self):
        self.assertEqual(set(observations.observation_rates(self.image(), set())), self.TOPICS)

    def test_a_topic_this_image_lacks_is_neither_named_nor_rated(self):
        # What a profile composing no SMMU leaves unresolved.
        wire = observations.observation_rates(self.image("smmu.stream", "dev.dma"), set())
        self.assertEqual(set(wire), self.TOPICS - {"smmu.stream", "dev.dma"})

    def test_a_topic_says_whether_a_demo_asserts_it(self):
        wire = observations.observation_rates(None, {"sched.slots", "trap"})  # an event is no topic
        self.assertEqual({topic for topic, info in wire.items() if info["asserted"]}, {"sched.slots"})

    def test_no_image_still_advertises_everything(self):
        # A pre-run topology has none to ask, and the manifest is all
        # there is to describe.
        self.assertEqual(set(observations.observation_rates(None, set())), self.TOPICS)


class StepFieldTest(unittest.TestCase):
    """A step names a reading's field, however deep the struct is."""

    READING = [{"el1": {"tcr": "0x1234", "sctlr": "0x1"}}, {"el1": {"tcr": "0x0"}}]

    def test_a_path_descends_where_the_reading_does(self):
        found = steps._select(self.READING, {"el1.tcr": "0x1234"})
        self.assertEqual(found["el1"]["sctlr"], "0x1")

    def test_a_flat_name_still_names_a_flat_field(self):
        self.assertTrue(steps._matches({"state": "translate"}, {"state": "translate"}))

    def test_a_path_through_something_that_is_not_a_record_matches_nothing(self):
        # Absent rather than raising: a step whose subject has not arrived
        # yet is pending, and a step whose subject cannot exist is refused
        # by the manifest join rather than here.
        self.assertFalse(steps._matches({"el1": "0x0"}, {"el1.tcr": "0x1234"}))
        self.assertFalse(steps._matches({}, {"el1.tcr": "0x1234"}))


class ShadowAgeTest(unittest.TestCase):
    """A shadow of hardware must say when it was last true.

    Which memory shadows registers is a declaration no ELF can answer, so the manifest enforces
    that it resolves and keeps up: an age nobody publishes draws nothing, and one slower than its
    shadow lets a fresh value wear an old age.
    """

    def test_an_age_nobody_publishes_is_refused(self):
        ghost = observations.Policy(rate_hz=2, as_of="ctx.nowhere")
        with mock.patch.dict(observations.POLICY, {"ctx.el1": ghost}):
            with mock.patch.object(observations, "OBSERVATIONS", observations._joined()):
                with self.assertRaises(SystemExit):
                    observations._check_as_of()

    def test_an_age_slower_than_its_shadow_is_refused(self):
        slow = observations.Policy(rate_hz=2)
        with mock.patch.dict(observations.POLICY, {"ctx.synced": slow}):
            with mock.patch.object(observations, "OBSERVATIONS", observations._joined()):
                with self.assertRaises(SystemExit):
                    observations._check_as_of()


class PageLayoutTest(unittest.TestCase):
    """Guest memory carries no DWARF, so the one layout the decoder is
    told rather than shown has to be held to the board map instead."""

    def test_a_pa_declared_page_sits_in_a_published_region(self):
        # An address the bridge reads that the board never claims is a
        # window into whatever happens to be there.
        regions = hardware.board_map()["regions"]["pa"]
        for obs in observations.OBSERVATIONS:
            if obs.pa is None:
                continue
            size = snapshot.PAGE_LAYOUTS[obs.layout].size
            with self.subTest(topic=obs.topic):
                home = [
                    region
                    for region in regions
                    if region["base"] <= obs.pa
                    and obs.pa + size <= region["base"] + region["size"]
                ]
                self.assertEqual(len(home), 1, f"{obs.pa:#x} +{size:#x} is in no one region")
                self.assertEqual(home[0]["kind"], hardware.KIND_SHARED)

    def test_the_ivc_rings_tile_the_shared_page(self):
        # Both rings inside the page, neither overlapping the other: the
        # firmware's own invariant, checked against its own header.
        page = snapshot.PAGE_LAYOUTS["ivc_ring_page"]
        rings = sorted(page.fields, key=lambda field: field.offset)
        self.assertEqual([field.name for field in rings], ["ring0", "ring1"])
        for ahead, behind in zip(rings, rings[1:], strict=False):
            self.assertLessEqual(ahead.offset + ahead.type.size, behind.offset)
        last = rings[-1]
        self.assertLessEqual(last.offset + last.type.size, page.size)
        slots = {field.name: field for field in last.type.fields}["slots"]
        # Capacity == slot count, and the indices wrap by truncation.
        self.assertEqual(slots.type.count & (slots.type.count - 1), 0)


@unittest.skipUnless(ELF.is_file(), "debug ELF not built")
@unittest.skipUnless(importlib.util.find_spec("elftools"), "pyelftools is not installed")
class ManifestResolutionTest(unittest.TestCase):
    """Layouts the manifest reads by hand, beyond what `verify_manifest`
    resolves. The resolution itself is that check's, and the static lane
    runs it."""

    def test_scheduler_layout_matches_the_firmware(self):
        resolved = shared_image.view().resolved

        sched = resolved["sched.cpu"]
        self.assertEqual(sched.type.count, MAX_CPUS)
        names = [member.name for member in sched.type.element.fields]
        self.assertEqual(names, ["since", "fp", "fp_trap"])

        published = resolved["sched.slots"]
        self.assertEqual(published.type.count, MAX_VCPUS)
        labels = dict(published.type.element.enumerators)
        self.assertEqual(labels, {0: "Off", 1: "OnPending", 2: "On", 3: "OffPending"})

    def test_vgic_state_is_banked_the_way_the_manifest_reads_it(self):
        resolved = shared_image.view().resolved

        extents = {
            "vgic.lr": MAX_VCPUS,
            "vgic.dist": MAX_GUESTS,
            "vgic.resident": MAX_CPUS,
        }
        for topic, count in extents.items():
            with self.subTest(topic=topic):
                self.assertEqual(resolved[topic].type.count, count)

        # The shadow is sized for the architectural maximum; how many of
        # its entries the machine actually has is what g_lr_count holds,
        # and it cannot exceed the array it indexes.
        lr = {field.name: field for field in resolved["vgic.lr"].type.element.fields}["lr"]
        self.assertEqual(lr.type.element.size, 8)
        capacity = resolved["vgic.capacity"]
        self.assertEqual(capacity.type.kind, "uint")
        self.assertGreaterEqual(lr.type.count, 1)


@unittest.skipUnless(ELF.is_file(), "debug ELF not built")
@unittest.skipUnless(importlib.util.find_spec("elftools"), "pyelftools is not installed")
class StopPointTest(unittest.TestCase):
    """How a stop point is found, against the real image.

    That every catalogued one resolves, and to its own address, is
    `verify_manifest`'s; what is left here is the matching rule it
    resolves by.
    """

    def setUp(self):
        self.symbols = shared_image.view().symbols

    def test_a_shorter_name_is_not_a_prefix_of_a_longer_one(self):
        """Itanium length prefixes are what make the match safe:
        post_spi and post_spi_tracked encode as 8post_spi and
        16post_spi_tracked, so neither can match the other."""
        self.assertNotEqual(
            self.symbols.address_of("nova::vgic::post_spi"),
            self.symbols.address_of("nova::vgic::post_spi_tracked"),
        )

    def test_an_absent_function_is_refused(self):
        with self.assertRaises(KeyError):
            self.symbols.address_of("nova::vgic::no_such_entry_point")


@unittest.skipUnless(ELF.is_file(), "debug ELF not built")
class CompositionTest(unittest.TestCase):
    """What an absence means, and where it is allowed to mean it.

    A subset image (no SMMU, so no stream table) records absences instead of failing to resolve.
    This image composes every component, so an absence here is a rename, and only the full-profile
    check tells the two readings apart.
    """

    def test_the_full_profile_must_carry_every_name_the_manifest_asks(self):
        # Drop a resolved entry rather than claiming an absence: the
        # absence is what not resolving means.
        view = shared_image.view()
        short = dataclasses.replace(
            view, resolved={k: v for k, v in view.resolved.items() if k != "smmu.stream"}
        )
        with mock.patch.object(checks, "_read", return_value=short):
            self.assertEqual(checks.verify_manifest(), 1)

    def test_the_image_as_built_carries_them_all(self):
        self.assertEqual(shared_image.view().absent, ())


class StopCatalogueTest(unittest.TestCase):
    """Shape checks that hold without an image."""

    def test_ids_are_unique(self):
        ids = [event.id for event in events.EVENTS]
        self.assertEqual(len(set(ids)), len(ids))

    def test_a_group_that_names_nothing_in_the_table_is_refused(self):
        """At construction, not at the first record it miscounts."""
        with self.assertRaises(ValueError):
            events.Event("x", "sym", fields=("ec", "esr", "far"), group="intid")

    def test_half_a_packed_word_can_be_grouped_by_and_the_whole_cannot(self):
        """The whole would count packings rather than values."""
        entry = events.Event("x", "sym", fields=("ec|slot", "vintid|lr", ""), group="ec")
        record = trace.Record(ts=0, code=0, cpu=0, a=0x24 | 5 << 16, b=33 | 7 << 32, c=0)
        self.assertEqual({name: place.of(record) for name, place in entry.places.items()},
                         {"ec": 0x24, "slot": 5, "vintid": 33, "lr": 7})
        with self.assertRaises(ValueError):
            events.Event("x", "sym", fields=("slot", "vintid|lr", ""), group="vintid|lr")

    def test_a_value_named_where_the_record_holds_none_is_refused(self):
        """At construction, not at the first record decoded."""
        for named in ({"empty": {"prev": 1}}, {"hex": ("prev",)}, {"image": {"prev": "timers"}}):
            with self.subTest(named=named), self.assertRaises(ValueError):
                events.Event("x", "sym", fields=("slot", "since", ""), **named)

    def test_a_span_ends_at_its_stamp_or_at_a_word_it_holds(self):
        for event in events.EVENTS:
            with self.subTest(event=event.id):
                if event.span and event.span != "ts":
                    self.assertIn(event.span, event.fields)

    def test_a_span_ending_where_the_record_holds_nothing_is_refused(self):
        """At construction: a band drawn to a word that is not there
        would run to zero, and zero is a time."""
        for fields, end in ((("slot", "deadline", ""), "entry"), (("slot", "deadline", "x|y"), "x|y"),
                            (("slot", "since|x", ""), "ts")):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                events.Event("x", "sym", fields=fields, span=end)

    def test_a_measured_end_is_read_from_its_word_not_from_the_stamp(self):
        """The stamp is when EL2 wrote the record, which for a guest's
        own measurement is after the moment being reported."""
        entry = events.Event("x", "sym", fields=("vintid", "deadline", "entry"), span="entry")
        record = trace.Record(ts=900, code=0, cpu=0, a=27, b=100, c=300)
        self.assertEqual(entry.span_end(record), 300)
        self.assertEqual(events.BY_ID["timer.late"].span_end(record), 900)
