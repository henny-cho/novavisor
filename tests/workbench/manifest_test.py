"""What verification and CI hold the observation manifest to."""

from __future__ import annotations

import dataclasses
import unittest
from unittest import mock

from novakit.services import checks, steps
from tests.support import image as shared_image

ELF = shared_image.ELF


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
