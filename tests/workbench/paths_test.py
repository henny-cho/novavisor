"""The path table is only worth having if it cannot drift.

Every edge names a topic the manifest publishes, a badge the taxonomy defines and two endpoints
the board draws; an unchecked join is where an edge keeps being drawn but never lights.
"""

from __future__ import annotations

import unittest
from dataclasses import replace

from novakit.services.workbench import events, hardware, paths
from novakit.services.workbench.observations import OBSERVATIONS
from novakit.services.workbench.taxonomy import LAYER_OF, Badge, Layer

GRADES = {paths.GRADE_CONSOLE, paths.GRADE_POLL, paths.GRADE_NONE}


class EdgeTableTest(unittest.TestCase):
    def test_every_polled_edge_names_a_published_topic(self):
        published = {obs.topic for obs in OBSERVATIONS}
        for edge in paths.EDGES:
            with self.subTest(edge=edge.id):
                if edge.grade == paths.GRADE_POLL:
                    self.assertIn(edge.topic, published, "polls a topic nobody publishes")
                else:
                    # A console or unwatched edge claiming a topic would
                    # be stroked as unsampled while sampling something.
                    self.assertEqual(edge.topic, "", "not a polled edge, but names a topic")

    def test_a_console_edge_has_something_to_listen_for(self):
        # Its grade promises timing-exact evidence. With no badge behind
        # it, nothing ever arrives and the promise is empty.
        for edge in paths.EDGES:
            if edge.grade == paths.GRADE_CONSOLE:
                with self.subTest(edge=edge.id):
                    self.assertTrue(edge.badges)

    def test_a_path_is_drawn_in_the_layer_of_the_rows_that_explain_it(self):
        # A reader crossing between the board and the log follows one colour.
        for edge in paths.EDGES:
            for badge in edge.badges:
                with self.subTest(edge=edge.id, badge=badge):
                    self.assertEqual(LAYER_OF[badge], edge.layer)

    def test_only_what_is_about_the_whole_run_is_in_no_layer(self):
        self.assertEqual(set(Badge) - set(LAYER_OF), {Badge.BOOT, Badge.FAULT})

    def test_every_moment_but_a_gap_is_somebodys_work(self):
        self.assertEqual([event.id for event in events.EVENTS if event.drawn_in is None], ["trace.gap"])

    def test_a_moment_on_a_path_cannot_state_a_layer_of_its_own(self):
        with self.assertRaisesRegex(ValueError, "'trap'"):
            replace(events.BY_ID["trap"], layer=Layer.IC)

    def test_an_unwatched_edge_admits_it(self):
        for edge in paths.EDGES:
            if edge.grade == paths.GRADE_NONE:
                with self.subTest(edge=edge.id):
                    self.assertFalse(edge.topic or edge.badges, "watched, but graded as not")

    def test_grades_and_ids_are_sound(self):
        ids = [edge.id for edge in paths.EDGES]
        self.assertEqual(len(ids), len(set(ids)), "duplicate edge id")
        for edge in paths.EDGES:
            with self.subTest(edge=edge.id):
                self.assertIn(edge.grade, GRADES)
                paired = bool(edge.pair)
                self.assertEqual(paired, not (edge.source and edge.target),
                                 "an edge either names both ends or expands over a group")


class PublishedEdgeTest(unittest.TestCase):
    """What board_map() actually ships."""

    def setUp(self):
        self.board = hardware.board_map()
        self.edges = self.board["edges"]

    def test_every_endpoint_is_a_block_the_board_draws(self):
        # An endpoint nothing draws measures to nothing, and the path is
        # silently dropped — the failure mode this table exists to avoid.
        known = {block["id"] for block in self.board["blocks"]}
        known |= set(paths.BANDS) | set(paths.CHIPS) | set(paths.SEGMENTS)
        known |= {f"core{cpu}" for cpu in range(self.board["cpus"])}
        for edge in self.edges:
            with self.subTest(edge=edge["id"]):
                self.assertIn(edge["from"], known)
                self.assertIn(edge["to"], known)

    def test_every_edge_carries_the_caption_it_is_drawn_under(self):
        # The row names itself and the UI falls back to the id, so a
        # missing caption reaches a reader as an internal word like
        # `inject` rather than as what the path is.
        for edge in self.edges:
            with self.subTest(edge=edge["id"]):
                self.assertTrue(edge["label"], f"{edge['id']} is published unnamed")

    def test_a_group_expands_to_one_edge_per_adjacent_pair(self):
        cores = [edge for edge in self.edges if edge["id"].startswith("cross")]
        self.assertEqual(len(cores), max(0, self.board["cpus"] - 1))
        for edge in cores:
            self.assertNotEqual(edge["from"], edge["to"], "a path from a core to itself")

    def test_a_board_without_a_block_simply_has_fewer_paths(self):
        # Filtering is what lets one table describe every board. Drop a
        # block and the paths into it must go, not draw to nowhere.
        thinned = paths.edges(self.board["cpus"], [])
        named = {edge["id"] for edge in thinned}
        self.assertNotIn("dma", named, "kept a path into a block this board has not got")
        self.assertIn("trap", named, "dropped a path between two bands every board has")

    def test_ids_stay_unique_after_expansion(self):
        ids = [edge["id"] for edge in self.edges]
        self.assertEqual(len(ids), len(set(ids)))


class CapabilityGradeTest(unittest.TestCase):
    """A grade describes what is watching, so it comes from the run, not a table in the source.

    The catalogue names the same moments whatever was built, so grading from it would paint a
    stripped image as certain as a debug one: the overstatement grades exist to prevent.
    """

    def test_an_image_with_nothing_to_watch_with_claims_nothing(self):
        self.assertEqual(events.observable(None, tracing=False), set())

    def test_the_rings_alone_are_enough(self):
        """The firmware emits whether or not its names survived, so a
        stripped image with tracing is still direct evidence."""
        witnessed = events.observable(None, tracing=True)
        self.assertIn(paths.EDGE_POST, witnessed)
        self.assertIn("phys", witnessed)

    def test_a_fault_names_no_path(self):
        """smmu.fault is catalogued and deliberately has no edge: what a
        failed translation proves is that one failed, never anything
        about the path a working one takes."""
        self.assertEqual(events.BY_ID["smmu.fault"].edge, "")

    def test_the_device_lanes_are_watched_from_the_normal_path(self):
        """Both device lanes are watched from the normal path: a transaction
        leaving the device and a stream's route to memory being established,
        moments that happen when nothing is wrong, which is what an edge's
        grade is a claim about."""
        by_edge = {}
        for event in events.EVENTS:
            by_edge.setdefault(event.edge, set()).add(event.id)
        self.assertEqual(by_edge[paths.EDGE_DMA], {"dma.start"})
        self.assertEqual(by_edge[paths.EDGE_WALK], {"smmu.attach"})
        witnessed = events.observable(None, tracing=True)
        self.assertLessEqual({paths.EDGE_DMA, paths.EDGE_WALK}, witnessed)

    def test_losing_the_capability_demotes_the_path(self):
        watched = hardware.board_map(direct=events.observable(None, tracing=True))
        blind = hardware.board_map(direct=())
        graded = {edge["id"]: edge["grade"] for edge in watched["edges"]}
        ungraded = {edge["id"]: edge["grade"] for edge in blind["edges"]}
        self.assertEqual(graded["phys"], paths.GRADE_DIRECT)
        self.assertEqual(ungraded["phys"], paths.GRADE_CONSOLE)
        # The two maps describe one board: only the certainty differs.
        self.assertEqual(set(graded), set(ungraded))
