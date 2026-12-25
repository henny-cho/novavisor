"""Structural contracts of the build-step-free workbench UI.

Without a bundler, a broken import path or a token drift is invisible until a browser opens the
page. This holds what no single language's tools see (markup to stylesheet to module, and the
vocabulary the bridge publishes); the UI's lint rules and node DOM tests hold the rest.
"""

from __future__ import annotations

import re
import unittest

from novakit.services.workbench.taxonomy import Layer
from tests import REPO
from tests.support import image as shared_image

UI = REPO / "web" / "workbench"

HTML_REFERENCE = re.compile(r'(?:src|href)="([^"]+)"')
MODULE_IMPORT = re.compile(r'(?:import|from)\s+"(\.{1,2}/[^"]+)"')
CUSTOM_PROPERTY = re.compile(r"(--[\w-]+)\s*:\s*([^;]+);")
PROTOCOL_CONST = re.compile(r"PROTOCOL_VERSION\s*=\s*(\d+)")


class ProtocolVersionTest(unittest.TestCase):
    """The version stamped on every downlink envelope; the client checks
    it on every frame and drops the whole stream without a word on a
    mismatch, so the two copies drifting apart is invisible until a
    browser opens the page."""

    def test_the_client_expects_what_the_bridge_stamps(self):
        from novakit.services.workbench import protocol

        client = PROTOCOL_CONST.search((UI / "js" / "net.mjs").read_text())
        self.assertIsNotNone(client, "net.mjs PROTOCOL_VERSION not found")
        self.assertEqual(int(client.group(1)), protocol.PROTOCOL_VERSION)


class UiStructureTest(unittest.TestCase):
    def test_every_referenced_asset_exists(self):
        index = UI / "index.html"
        self.assertTrue(index.is_file(), "workbench UI entry point is missing")
        for reference in HTML_REFERENCE.findall(index.read_text()):
            if reference.startswith(("http", "//", "#", "data:")):
                self.fail(f"external reference in a self-contained UI: {reference}")
            with self.subTest(reference=reference):
                self.assertTrue((UI / reference).is_file(), reference)

    def test_every_module_import_resolves(self):
        modules = sorted((UI / "js").rglob("*.mjs"))
        self.assertTrue(modules, "no UI modules found")
        for module in modules:
            for target in MODULE_IMPORT.findall(module.read_text()):
                with self.subTest(module=module.name, target=target):
                    self.assertTrue((module.parent / target).is_file(), target)


VIEW_HEADER = re.compile(r'<div class="view-h" id="view-h">(.*?)</div>\s*<div class="board"', re.S)


def _luminance(colour: tuple[float, ...]) -> float:
    red, green, blue = (v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4 for v in colour)
    return 0.2126 * red + 0.7152 * green + 0.0722 * blue


def _contrast(one: tuple[float, ...], other: tuple[float, ...]) -> float:
    dark, light = sorted((_luminance(one), _luminance(other)))
    return (light + 0.05) / (dark + 0.05)


class PaletteTest(unittest.TestCase):
    """Every colour is text somewhere, so each has to be readable on whatever it can lie on."""

    SURFACES = ("--bg", "--panel", "--raised", "--sunken")
    READABLE = 4.5  # WCAG AA for text of any size
    VISIBLE = 3.0  # the same, for the outline of a control

    @staticmethod
    def themes() -> dict[str, dict[str, str]]:
        light, dark = (UI / "css" / "tokens.css").read_text().split('html[data-nv-theme="dark"]{')
        base = dict(CUSTOM_PROPERTY.findall(light))
        return {"light": base, "dark": base | dict(CUSTOM_PROPERTY.findall(dark))}

    def test_every_colour_reads_on_every_surface_and_on_its_own_wash(self):
        # A guest's block is washed in more of its colour.
        style = (UI / "css" / "workbench.css").read_text()
        extra = max(int(share) for share in re.findall(r"calc\(var\(--tint\) \+ (\d+)%\)", style))
        for theme, tokens in self.themes().items():
            rgb = {
                name: tuple(int(value[at : at + 2], 16) / 255 for at in (1, 3, 5))
                for name, value in tokens.items()
                if value.startswith("#")
            }
            tint = int(tokens["--tint"].rstrip("%"))
            for name in rgb.keys() - {*self.SURFACES, "--line"}:
                share = (tint + extra * name.startswith("--vm")) / 100
                washed = tuple(
                    share * over + (1 - share) * under
                    for over, under in zip(rgb[name], rgb["--panel"], strict=True)
                )
                for behind in (*(rgb[surface] for surface in self.SURFACES), washed):
                    with self.subTest(theme=theme, colour=name, behind=behind):
                        needed = self.VISIBLE if name == "--line2" else self.READABLE
                        self.assertGreaterEqual(_contrast(rgb[name], behind), needed)


    def test_every_layer_the_bridge_names_has_a_colour(self):
        # The page writes the bridge's own word into data-layer, and asks the
        # canvas for the token of that name.
        style = (UI / "css" / "workbench.css").read_text()
        for layer in Layer:
            for theme, tokens in self.themes().items():
                with self.subTest(layer=layer, theme=theme):
                    self.assertIn(f"--{layer}", tokens)
            self.assertIn(f'[data-layer="{layer}"]{{--lay:var(--{layer})}}', style)


class MemoryViewTest(unittest.TestCase):
    """What the map is joined to: the manifest it reads."""

    def test_the_map_reads_only_published_topics(self):
        # The map is static under a run; what a stream is allowed to do
        # is not, and only that is polled. A topic the manifest stopped
        # publishing would leave the stream strip silently empty.
        from novakit.services.workbench.observations import OBSERVATIONS

        source = (UI / "js" / "memory.mjs").read_text()
        table = re.search(r"const TOPICS = new Set\(\[(.*?)\]\);", source, re.S)
        self.assertIsNotNone(table, "memory topic table not found")
        wanted = set(re.findall(r'"([\w.]+)"', table.group(1)))
        self.assertTrue(wanted)
        self.assertLessEqual(wanted, {obs.topic for obs in OBSERVATIONS})


@unittest.skipUnless(shared_image.ELF.is_file(), "debug ELF not built")
class IndexDomainTest(unittest.TestCase):
    def test_the_page_names_every_domain_an_array_is_indexed_by(self):
        """A domain it has no name for would draw bare numbers, and rows for what the run does not have."""
        from novakit.services.workbench import observations

        named = set(re.findall(r"(\w+): \{ entries:", (UI / "js" / "world.mjs").read_text()))
        self.assertTrue(named, "domain table not found")
        wire = observations.observation_rates(shared_image.view())
        self.assertEqual({info["index"] for info in wire.values() if "index" in info}, named)


class BoardViewTest(unittest.TestCase):
    """The board draws structure it is given, and stays reachable."""

    def test_the_fold_control_survives_folding(self):
        """Folding takes the views out of the slot, so the button that unfolds it lives in the header."""
        header = VIEW_HEADER.search((UI / "index.html").read_text())
        self.assertIsNotNone(header, "board view header not found")
        self.assertIn('id="fold"', header.group(1))

    def test_the_board_reads_only_published_topics(self):
        # Each painter names the topics that dirty it, and the board's
        # index is derived from those names; a topic the bridge never
        # publishes reaches no painter and silently draws nothing.
        from novakit.services.workbench.observations import OBSERVATIONS

        source = (UI / "js" / "board.mjs").read_text()
        table = re.search(r"const painters = \{(.*?)\n  \};", source, re.S)
        self.assertIsNotNone(table, "board painter table not found")
        wanted = set(re.findall(r'"([\w.]+)"', table.group(1)))
        self.assertTrue(wanted)
        published = {obs.topic for obs in OBSERVATIONS}
        self.assertLessEqual(wanted, published, f"unpublished: {wanted - published}")

    def test_a_device_block_names_the_stream_it_issues_under(self):
        """The one fact joining a device to a row of the SMMU stream
        table, and through it to the regime that row roots."""
        self.assertIn("block.streams", (UI / "js" / "board.mjs").read_text())


class BoardAnchorTest(unittest.TestCase):
    """Endpoints are named, and the names are registered."""

    def test_the_board_registers_every_anchor_the_bridge_points_at(self):
        # The bridge names endpoints; the board has to have them. An id
        # nothing registered resolves to no box and the path is dropped
        # without a word — the exact silence the table exists to break.
        from novakit.services.workbench import hardware, paths

        source = (UI / "js" / "board.mjs").read_text()
        registered = set(re.findall(r'anchor\("([\w:]+)"', source))
        # Bands take their id from the layer's own title.
        registered |= {f"band:{title.lower()}" for title in re.findall(r'layer\("(\w+)"', source)}
        registered |= set(re.findall(r'chip\(band, "(\w+)"', source))
        # Strip segments are `<strip label>:<region kind>`, of the regions the board map holds.
        regions = hardware.board_map()["regions"]
        self.assertEqual([label.lower() for label in re.findall(r'strip\(column, "(\w+)"', source)], list(regions))
        self.assertRegex(source, r"anchor\(`\$\{label\.toLowerCase\(\)\}:\$\{region\.kind\}`")
        registered |= {f"{space}:{region['kind']}" for space, held in regions.items() for region in held}
        for name in (*paths.BANDS, *paths.CHIPS, *paths.SEGMENTS):
            with self.subTest(anchor=name):
                self.assertIn(name, registered)

    def test_the_physical_map_draws_the_trace_reservation(self):
        """The trace reservation is drawn: sized by the stall it has to
        survive it spans megabytes, and a map showing it as "unused"
        misstates what is at those addresses."""
        from novakit.services.workbench import hardware

        regions = hardware.board_map()["regions"]["pa"]
        traced = [region for region in regions if region["kind"] == hardware.KIND_TRACE]
        self.assertEqual(len(traced), 1)
        self.assertGreaterEqual(traced[0]["size"], 1 << 20)
        # And not as a shared page: this one is never in a guest's
        # Stage 2, which is the whole distinction the map has to keep.
        self.assertNotEqual(hardware.KIND_TRACE, hardware.KIND_SHARED)


class StepperTest(unittest.TestCase):
    """The controls that stop the machine at an event."""

    def setUp(self):
        self.html = (UI / "index.html").read_text()
        self.css = (UI / "css" / "workbench.css").read_text()

    def grades(self) -> set[str]:
        """Every grade the bridge can put on an edge, asked of the bridge.

        A list spelled out here would be a copy of that vocabulary, and
        it agrees with it only until a grade is added.
        """
        from novakit.services.workbench import paths

        found = {
            value
            for name, value in vars(paths).items()
            if name.startswith("GRADE_") and isinstance(value, str)
        }
        self.assertTrue(found)
        return found

    def test_every_grade_a_stop_can_earn_is_styled(self):
        # The board writes the bridge's own word for the grade straight
        # into the class, so a grade nothing styles draws in the base
        # stroke and says exactly what the path beside it says.
        for grade in sorted(self.grades()):
            with self.subTest(grade=grade):
                self.assertIn(f".edge.{grade}{{", self.css)

    def test_the_legend_names_every_grade_the_bridge_can_publish(self):
        """A path drawn in a style the legend does not explain is a
        stroke the reader has no way to read."""
        legend = re.search(r'<div class="legend".*?</div>', self.html, re.S)
        self.assertIsNotNone(legend, "legend not found")
        for grade in sorted(self.grades()):
            with self.subTest(swatch=grade):
                self.assertIn(f'class="{grade}"', legend.group(0))
                # A swatch with no rule of its own is the base stroke,
                # which is another grade's swatch.
                self.assertIn(f".lg i.{grade}", self.css)

PULSE_RULE = re.compile(r"\.edge\.([\w-]+)\s*\{\s*animation:\s*([\w-]+)")
KEYFRAMES = re.compile(r"@keyframes\s+([\w-]+)")


class PulseRestartTest(unittest.TestCase):
    """A second piece of evidence has to show.

    Re-adding a class does not restart a CSS animation, so the board alternates pulse classes, and
    an animation is identified by name: two classes sharing one silently hide the second pulse.
    Held here because no browser runs in CI.
    """

    def rules(self) -> dict[str, str]:
        css = (UI / "css" / "workbench.css").read_text()
        return dict(PULSE_RULE.findall(css))

    def test_the_js_and_css_agree_on_the_class_names(self):
        source = (UI / "js" / "board.mjs").read_text()
        listed = re.search(r"const PULSE = \[(.*?)\];", source, re.S)
        self.assertIsNotNone(listed, "pulse class list not found")
        names = set(re.findall(r'"([\w-]+)"', listed.group(1)))
        self.assertTrue(names)
        self.assertEqual(names, set(self.rules()), "a pulse class nothing styles, or the reverse")

    def test_each_pulse_class_names_its_own_animation(self):
        animations = list(self.rules().values())
        self.assertTrue(animations)
        self.assertEqual(
            len(animations), len(set(animations)),
            f"two pulse classes share an animation name, so one cannot restart: {animations}",
        )

    def test_every_named_animation_exists(self):
        css = (UI / "css" / "workbench.css").read_text()
        declared = set(KEYFRAMES.findall(css))
        for klass, animation in self.rules().items():
            with self.subTest(pulse=klass):
                self.assertIn(animation, declared)

    def test_the_pulse_respects_reduced_motion(self):
        css = (UI / "css" / "workbench.css").read_text()
        block = re.search(r"@media \(prefers-reduced-motion:\s*reduce\)\s*\{(.*?)\n\}", css, re.S)
        self.assertIsNotNone(block, "no reduced-motion rule for the pulse")
        for klass in self.rules():
            with self.subTest(pulse=klass):
                self.assertIn(f".edge.{klass}", block.group(1))


TYPE_SCALE = ("--fs-title", "--fs-body", "--fs-meta")
# `font-size: X` and the size slot of the `font:` shorthand.
FONT_SIZE = re.compile(r"font-size:\s*([^;}]+)|font:\s*(?:[\w\s]*?\s)?((?:var\(--fs-[\w-]+\)|[\d.]+px))")
# A wordmark is not text on the page; it is allowed its own size.
SCALE_EXEMPT = (".brand .nv",)


class TypeScaleTest(unittest.TestCase):
    """Three sizes, no fourth, each a whole pixel from the next.

    Drift is invisible in review: the numbers would differ by half a pixel, which no
    reader tells apart either. Naming the three roles makes a fourth size fail here.
    """

    def test_the_scale_is_declared_once(self):
        css = (UI / "css" / "workbench.css").read_text()
        declared = dict(CUSTOM_PROPERTY.findall(css))
        for name in TYPE_SCALE:
            with self.subTest(token=name):
                self.assertIn(name, declared)
        values = [declared[name].strip() for name in TYPE_SCALE]
        self.assertTrue(all(re.fullmatch(r"\d+px", value) for value in values), values)
        sizes = [int(value.removesuffix("px")) for value in values]
        self.assertEqual(sizes, sorted(set(sizes), reverse=True), f"not three steps down: {values}")

    def test_every_rule_picks_a_step(self):
        css = (UI / "css" / "workbench.css").read_text()
        for rule in css.split("}"):
            selector = rule.rsplit("{", 1)[0].strip().splitlines()[-1:] or [""]
            if selector[0].strip() in SCALE_EXEMPT:
                continue
            for explicit, shorthand in FONT_SIZE.findall(rule):
                size = (explicit or shorthand).strip()
                if not size or size == "inherit":
                    continue
                with self.subTest(selector=selector[0].strip(), size=size):
                    self.assertTrue(
                        any(f"var({name})" in size for name in TYPE_SCALE),
                        f"{size} is not a step of the scale",
                    )


SIDE_COLUMN = re.compile(r'<aside class="side">(.*?)</aside>', re.S)


class SideColumnLayoutTest(unittest.TestCase):
    """The right column stacks independent panes, and none is sized by what changes every tick.

    A drawer or a log whose height followed its rows would walk the column, and the log grows
    without bound: it would squeeze the drawers to nothing.
    """

    def setUp(self):
        side = SIDE_COLUMN.search((UI / "index.html").read_text())
        self.assertIsNotNone(side, "side column markup not found")
        self.panes = re.findall(r'<section class="pane( shares)?">(.*?)</section>', side.group(1), re.S)
        self.css = (UI / "css" / "workbench.css").read_text()

    def test_the_drawers_and_the_log_share_what_the_rest_leaves(self):
        sharing = [body for shares, body in self.panes if shares]
        self.assertEqual(len(sharing), 2)
        self.assertIn('id="panels"', sharing[0])
        self.assertIn('id="elog"', sharing[1])
        self.assertRegex(self.css, r"\.side>\.pane\.shares\{flex:1 1 0;")
        self.assertRegex(self.css, r"\.side>\.shares>:last-child\{flex:1 1 0;overflow:auto\}")

    def test_each_of_them_keeps_a_least_height_and_the_column_scrolls_past_it(self):
        for box in ("panels", "elog"):
            self.assertRegex(self.css, rf"\.{box}\s*\{{[^}}]*min-height:\s*\d+px")
        self.assertRegex(self.css, r"\.side\{[^}]*overflow-y:auto")


class PanelStyleTest(unittest.TestCase):
    """What a highlighted cell needs from the stylesheet.

    Which cells light up is settled in `web/test/panels.test.mjs`, by
    rendering a reading beside the mask that came with it. The class it
    lands on has to mean something, and only the stylesheet says so.
    """

    def test_the_moved_cell_has_a_style_to_be_seen_by(self):
        css = (UI / "css" / "workbench.css").read_text()
        self.assertRegex(css, r"\.ptable td\.moved")


class PanelStripTest(unittest.TestCase):
    """The control strip over the measurement drawer."""

    def strip(self) -> str:
        markup = (UI / "index.html").read_text()
        found = re.search(r'<div class="([^"]*)" id="panel-tabs"[^>]*>', markup)
        self.assertIsNotNone(found, "panel strip not found")
        return found.group(0)

    def test_the_strip_wraps(self):
        # Unlike the console tabs (data-driven, at most a few), the panel
        # controls are a fixed set wider than the column. Scrolling them is
        # invisible — `.tabs` hides its scrollbar — so they must wrap.
        self.assertIn("wrap", re.search(r'class="([^"]*)"', self.strip()).group(1).split())
        css = (UI / "css" / "workbench.css").read_text()
        self.assertRegex(css, r"\.tabs\.wrap\s*\{[^}]*flex-wrap:\s*wrap")

    def test_the_strip_is_a_toggle_group(self):
        # Several panels may be open at once. role="tablist" promises
        # single selection to assistive tech and would be a lie the moment
        # a second panel is switched on.
        self.assertIn('role="group"', self.strip())
        panels = (UI / "js" / "panels.mjs").read_text()
        self.assertIn("aria-pressed", panels)
        self.assertNotIn("aria-selected", panels)


class DriveViewTest(unittest.TestCase):
    """What the one panel that acts on the machine is joined to.

    The node tests press its controls; left here are the joins they cannot see from inside the
    page: the firmware's opcode vocabulary, and the verdict's style.
    """

    def test_the_panel_holds_no_opcode_at_all(self):
        # The controls are built from the rows the machine published, so
        # an opcode spelled here would be a second list to go stale
        # against — including in the prose, which rides on the rows.
        source = (UI / "js" / "drive.mjs").read_text()
        self.assertEqual(set(re.findall(r'issue\("(\w+)"', source)), set())
        self.assertNotRegex(source, r"const (LABEL|ACTION)\s*=")

    def test_a_refusal_has_a_style_of_its_own(self):
        self.assertRegex((UI / "css" / "workbench.css").read_text(), r"\.dnote\.bad")
