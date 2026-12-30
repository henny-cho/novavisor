"""Reading firmware constants out of the headers that define them.

The reader must agree with the compiler, or a number it guesses is a second copy of the
encoding. Cases are where C++ and Python could part (fixed-width complement, negative division,
suffix, a name declared elsewhere), plus real headers whose static_asserts pin the value.
"""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

from novakit.image import abi
from novakit.machine import translation
from tests import REPO


class DefineReaderTest(unittest.TestCase):
    def header(self, body: str) -> Path:
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        path = Path(directory.name) / "constants.h"
        path.write_text(body)
        return path

    def test_a_define_folds_over_the_defines_above_it(self):
        path = self.header(
            "#define NOVA_X_SLOT 2\n"
            "#define NOVA_X_FN 1U /* f */\n"
            "#define NOVA_X_SID ((NOVA_X_SLOT << 3) | NOVA_X_FN)\n"
            "#define NOVA_X_LIST 0x0, 0x1\n"
        )
        self.assertEqual(
            abi.read_define_family(path, "NOVA_X_"), {"NOVA_X_SLOT": 2, "NOVA_X_FN": 1, "NOVA_X_SID": 0x11}
        )

    def test_a_named_define_that_is_not_one_integer_is_refused_with_its_reason(self):
        path = self.header("#define NOVA_X_LIST 0x0, 0x1\n#define NOVA_X_SID (NOVA_X_SLOT << 3)\n")
        with self.assertRaisesRegex(ValueError, "NOVA_X_LIST"):
            abi.read_defines(path, ["NOVA_X_LIST"])
        with self.assertRaisesRegex(ValueError, "NOVA_X_SLOT is not defined above it"):
            abi.read_defines(path, ["NOVA_X_SID"])

    def test_a_wrapped_define_reads_whole_and_the_last_definition_wins(self):
        path = self.header(
            "#define NOVA_X_SLOT 2\n"
            "#define NOVA_X_SID ((NOVA_X_SLOT << 3) | \\\n    1)\n"
            "#define NOVA_X_SLOT 0x0, 0x1\n"
        )
        self.assertEqual(abi.read_define_family(path, "NOVA_X_"), {"NOVA_X_SID": 0x11})


class ConstexprReaderTest(unittest.TestCase):
    def header(self, body: str) -> Path:
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        path = Path(directory.name) / "constants.hpp"
        path.write_text(body)
        return path

    def test_it_folds_what_the_compiler_static_asserts(self):
        """Folded EL2 register values equal the #defines the header static_asserts them against.

        The compiler proved each pair equal, so matching them shows shifts, masks and
        cross-references fold the way the compiler folds them.
        """
        folded = abi.read_constexprs(translation.STAGE1_TABLES)
        regs = REPO / "src" / "nova" / "arch" / "vmsa" / "stage1_regs.h"
        for constant, define in (
            ("kMairEl2", "NOVA_EL2_MAIR"),
            ("kTcrEl2", "NOVA_EL2_TCR"),
            ("kSctlrEl2", "NOVA_EL2_SCTLR"),
        ):
            self.assertEqual(folded[constant], abi.read_define(regs, define), constant)

    def test_a_name_reaches_the_expressions_below_it(self):
        values = abi.read_constexprs(
            self.header(
                "inline constexpr std::uint64_t kShift = 12;\n"
                "inline constexpr std::uint64_t kSize  = 1ULL << kShift;\n"
            )
        )
        self.assertEqual(values, {"kShift": 12, "kSize": 4096})

    def test_a_name_from_elsewhere_is_supplied_not_guessed(self):
        values = abi.read_constexprs(
            self.header("inline constexpr std::size_t kEnd = kBase + 2;\n"), {"kBase": 7}
        )
        # Only what the header declares comes back; the seed was input.
        self.assertEqual(values, {"kEnd": 9})

    def test_an_undefined_name_stops_the_tool(self):
        with self.assertRaises(SystemExit):
            abi.read_constexprs(self.header("inline constexpr int kX = kNeverDeclared;\n"))

    def test_an_expression_it_cannot_fold_stops_the_tool(self):
        """A guessed number becomes a second copy of the encoding, right
        until the day the header moves."""
        for expression in ("width(3)", "~kMask", "kA ? kB : kC", "1 +"):
            with self.assertRaises(SystemExit, msg=expression):
                abi.read_constexprs(self.header(f"inline constexpr int kX = {expression};\n"))

    def test_a_header_it_cannot_fully_fold_still_answers(self):
        """Asking for two plain constants out of a header must not be
        stopped by an expression nobody asked about — a fixed-width
        complement is the standing example, and headers that hold one
        also hold the bands a panel needs."""
        header = self.header(
            "inline constexpr std::uint32_t kMask = 0xFFF;\n"
            "inline constexpr std::uint32_t kUpper = ~kMask;\n"
            "inline constexpr std::uint32_t kLow = 1;\n"
        )
        self.assertEqual(
            abi.read_constexprs(header, wanted={"kMask", "kLow"}), {"kMask": 0xFFF, "kLow": 1}
        )
        with self.assertRaises(SystemExit):
            abi.read_constexprs(header)

    def test_a_name_that_is_not_there_is_an_error_not_a_gap(self):
        header = self.header("inline constexpr int kReal = 2;\n")
        with self.assertRaises(SystemExit):
            abi.read_constexprs(header, wanted={"kReal", "kNoSuchThing"})

    def test_a_division_the_two_languages_disagree_about_is_refused(self):
        # C++ truncates toward zero where Python floors, so they part on
        # a negative operand. Folding it anyway would be a plausible
        # number the firmware never had.
        header = self.header(
            "inline constexpr int kLow = 0 - 7;\n"
            "inline constexpr int kBand = kLow / 2;\n"
        )
        self.assertEqual(abi.read_constexprs(header, wanted={"kLow"}), {"kLow": -7})
        with self.assertRaises(SystemExit):
            abi.read_constexprs(header, wanted={"kBand"})

    def test_digit_separators_and_suffixes_are_not_part_of_the_value(self):
        values = abi.read_constexprs(
            self.header("inline constexpr std::uint64_t kMask = 0x0000'FFFF'FFFF'F000ULL;\n")
        )
        self.assertEqual(values["kMask"], 0xFFFF_FFFF_F000)

    def test_a_commented_out_declaration_is_not_read(self):
        values = abi.read_constexprs(
            self.header(
                "// inline constexpr int kGhost = 1;\n"
                "inline constexpr int kReal = 2; // inline constexpr int kAlso = 3;\n"
            )
        )
        self.assertEqual(values, {"kReal": 2})


class ReadStructTest(unittest.TestCase):
    """A wire struct is laid out as the compiler lays it out, and a member no wire fixes is refused."""

    def read(self, *members: str) -> abi.Wire:
        path = self.enterContext(tempfile.TemporaryDirectory())
        header = Path(path) / "wire.hpp"
        header.write_text("struct Wire {\n" + "".join(f"  {member} // said\n" for member in members) + "};\n")
        return abi.read_struct(header, "Wire")

    def test_members_land_at_their_natural_alignment(self):
        wire = self.read("std::uint64_t ts = 0;", "std::uint8_t cpu = 0;", "std::uint32_t a = 0;", "std::uint16_t b = 0;")
        self.assertEqual({name: at for name, (at, _) in wire.members.items()}, {"ts": 0, "cpu": 8, "a": 12, "b": 16})
        self.assertEqual(wire.size, 24)
        self.assertEqual(wire.codec("cpu", "b").pack(3, 4), bytes([*[0] * 8, 3, *[0] * 7, 4, *[0] * 7]))

    def test_what_the_layout_cannot_answer_is_refused(self):
        with self.assertRaisesRegex(ValueError, "no fixed-width member"):
            self.read("std::size_t count = 0;")
        with self.assertRaisesRegex(ValueError, "before the member"):
            self.read("std::uint32_t a = 0;", "std::uint32_t b = 0;").codec("b", "a")
