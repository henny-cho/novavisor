/* The cursor over the trace strip: one selection moved four ways (click,
   arrow key, tour, playback). It holds a record and derives its position, so
   what matters is what "the next one" answers after the list has changed. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { blend } from "../workbench/js/format.mjs";
import { createTimeline } from "../workbench/js/timeline.mjs";
import { element, fire, gesture, installDom } from "./dom.mjs";
import { fed } from "./fed.mjs";

/* One tick is one microsecond, so a gap and its printed delta are the
   same number and a wrong one cannot hide in the conversion. */
const FREQ = 1_000_000;
const CATALOGUE = [
  { id: "bind", code: 1, edge: "inject", layer: "el2", stop: true },
  { id: "eoi", code: 2, edge: "inject", layer: "ic", stop: true },
  /* A record about the stream rather than a moment in the firmware, so
     there is no symbol to break on — the shape `trace.gap` has. */
  { id: "gap", code: 3, stop: false, span: true },
];
/* Wide enough that a lane is its own band of pixels: two lanes at 20px
   in a 200px strip, and 704px of plot after the caption gutter. */
const BOX = { left: 0, top: 0, width: 800, height: 200 };

/* `t` has its timers faked: the strip asks by a timer and is answered at once. */
function harness(t) {
  installDom();
  const strip = element("div");
  const foldButton = element("button");
  const canvas = element("canvas");
  canvas.rect = BOX;
  const pen = canvas.getContext("2d");
  const drawn = new Set(); /* every colour a mark was filled in */
  const inked = []; /* and where, in order */
  pen.fillRect = (x, _, w) => {
    drawn.add(pen.fillStyle);
    inked.push({ x, w, colour: pen.fillStyle });
  };
  canvas.getContext = () => pen;
  const followButton = element("button");
  const playButton = element("button");
  const asked = [];
  const chosen = [];
  const { view: timeline, shapes, readings } = fed((held) => createTimeline({
    ...held,
    strip,
    canvas,
    foldButton,
    followButton,
    playButton,
    prevButton: element("button"),
    nextButton: element("button"),
    request: (data) => asked.push(data),
    onSelect: (choice) => chosen.push(choice),
  }));
  readings.setClock(FREQ); /* which the session learns from the same frames the strip is given */
  shapes({ stops: CATALOGUE });
  const key = (name) => fire(canvas, "keydown", gesture({ key: name }));
  /* The strip's last question, answered as the bridge would: with these records, or with a density. */
  const answer = (said, question = asked.at(-1)) => {
    const { from, to } = question;
    timeline.apply({
      window: { from, to },
      ...(Array.isArray(said) ? { cols: columns(said, from) } : { hist: said }),
    }, question);
  };
  const drains = (from, to) => {
    timeline.note({ span: { from, to, n: 4 } });
    t.mock.timers.tick(250);
  };
  return {
    timeline, shapes, asked, chosen, drawn, inked, canvas, strip, foldButton, followButton, key, answer, drains,
    /* What a running machine leaves on a following strip: a drain, the question it raises, its answer. */
    fill: (records, { from = records[0].ts, to = records.at(-1).ts } = {}) => {
      drains(from, to);
      answer(records);
    },
    playing: () => playButton.getAttribute("aria-pressed") === "true",
    press: () => fire(playButton, "click"),
    /* On the mark at `index`, the walk there forgotten. */
    pick: (index) => {
      key("Home");
      for (let at = 0; at < index; at += 1) key("ArrowRight");
      chosen.splice(0, chosen.length - 1);
    },
  };
}

/* The columns the bridge packs, relative to the window asked for. */
const columns = (records, from) => ({
  ts: records.map((record) => record.ts - from),
  code: records.map((record) => record.code),
  cpu: records.map((record) => record.cpu ?? 0),
  start: records.map(() => null),
  end: records.map(() => null),
});

/* Alternating lanes, so which one a move landed on is readable from its
   id alone. */
const FOUR = [
  { ts: 1000, code: 1 },
  { ts: 1100, code: 2 },
  { ts: 1300, code: 1 },
  { ts: 1700, code: 2 },
];

const fake = (t) => t.mock.timers.enable({ apis: ["setTimeout"] });

/* Where a record was drawn, from the same geometry the paint uses. */
const xOf = (ts, window_) => 96 + ((ts - window_.from) / (window_.to - window_.from)) * 704;

/* The page's colours, told apart. */
const TOKENS = { "--el2": "#0000ff", "--ic": "#00ff00", "--act": "#ff8000", "--ink": "#ffffff" };
const paint = () => {
  globalThis.getComputedStyle = () => ({ getPropertyValue: (name) => TOKENS[name] ?? "" });
};

describe("timeline lanes", () => {
  it("asks for the height that shows every lane this run has had", (t) => {
    fake(t);
    const { timeline, canvas, fill } = harness(t);
    const least = () => Number.parseInt(canvas.style.minHeight, 10);
    fill([{ ts: 1000, code: 1 }]);
    const one = least();
    assert.ok(one > 0);
    fill([{ ts: 1100, code: 2 }, { ts: 1300, code: 1 }], { from: 1000, to: 1300 });
    assert.equal(least(), 2 * one);
    timeline.newRun();
    assert.equal(least(), 0);
  });
});

describe("timeline colours", () => {
  it("draws a lane in its layer's colour, and a further core's marks nearer the ink", (t) => {
    fake(t);
    const { shapes, drawn, pick, fill } = harness(t);
    paint();
    shapes({ stops: CATALOGUE, board: { cpus: 2 } });
    fill([{ ts: 1000, code: 1 }, { ts: 1300, code: 1, cpu: 1 }, { ts: 1700, code: 2 }]);

    const marks = ["#0000ff", blend("#0000ff", "#ffffff", 0.3), "#00ff00"];
    assert.deepEqual(marks.filter((colour) => !drawn.has(colour)), []);
    assert.equal(drawn.has("#ff8000"), false, "nothing is picked yet");
    pick(0);
    assert.equal(drawn.has("#ff8000"), true);
  });
});

describe("timeline bands", () => {
  it("covers every pixel a stretch passes through, and none twice", (t) => {
    fake(t);
    const long = (length) => Array.from({ length: 2000 }, (_, index) => [2_000_000 + index * 100 - length, 2_000_000 + index * 100]);
    const recorded = {
      "side by side, narrower than a pixel": long(100),
      "each reaching back past the left edge, as a machine that is behind records them": long(2_500_000),
      "a long one that began between two short ones apart": [[500_000, 500_100], [2_000_000, 2_000_100], [1_000_000, 2_000_300]],
      "one inside another, and one that ends before the last began": [[1_400_000, 1_500_000], [1_000_000, 2_000_000], [200_000, 300_000]],
    };
    for (const [how, stretches] of Object.entries(recorded)) {
      const { timeline, shapes, asked, drains, inked } = harness(t);
      shapes({ stops: [{ id: "held", code: 1, layer: "el2", span: true }] });
      drains(1000, 3_000_000);
      const { from, to } = asked.at(-1);
      inked.length = 0;
      timeline.apply({
        window: { from, to },
        cols: {
          ts: stretches.map((_, index) => 2_500_000 + index - from), code: stretches.map(() => 1), cpu: stretches.map(() => 0),
          start: stretches.map(([start]) => start - from), end: stretches.map(([, end]) => end - from),
        },
      }, asked.at(-1));
      const pixels = (at, end) => Array.from({ length: end - at }, (_, index) => at + index);
      const covered = new Set(stretches.flatMap(([start, end]) =>
        pixels(Math.max(96, Math.floor(xOf(start, { from, to }))), Math.ceil(xOf(end, { from, to })))));
      const painted = inked.filter(({ colour }) => typeof colour !== "string").flatMap(({ x, w }) => pixels(x, x + w));
      assert.deepEqual(painted, [...covered].sort((a, b) => a - b), how);
    }
  });

  /* The fake canvas shows nothing, so a hatching that misses its own tile would pass everywhere else. */
  it("hatches a band with a line through every row of the tile it repeats", (t) => {
    fake(t);
    const { timeline, shapes, asked, drains } = harness(t);
    const lines = [];
    let tile = null;
    const { createElement } = document;
    t.mock.method(document, "createElement", (name) => {
      const node = createElement.call(document, name);
      if (name !== "canvas") return node;
      const pen = node.getContext("2d");
      pen.moveTo = (...from) => lines.push({ from });
      pen.lineTo = (...to) => (lines.at(-1).to = to);
      node.getContext = () => pen;
      return (tile = node);
    });
    shapes({ stops: [{ id: "held", code: 1, layer: "el2", span: true }] });
    drains(1000, 3_000_000);
    const { from, to } = asked.at(-1);
    timeline.apply({ window: { from, to }, cols: { ts: [9000], code: [1], cpu: [0], start: [1000], end: [9000] } }, asked.at(-1));
    for (let row = 0.5; row < tile.height; row += 1) {
      const crossed = lines
        .map(({ from: [x, y], to: [endX, endY] }) => ({ x, endX, along: (row - y) / (endY - y) }))
        .filter(({ along }) => along >= 0 && along <= 1)
        .map(({ x, endX, along }) => x + along * (endX - x));
      assert.ok(crossed.some((at) => at > 0 && at < tile.width), `row ${row} of ${tile.height}: ${crossed}`);
    }
  });

  it("runs a stretch nobody saw open off the left edge, and draws an instant no band", (t) => {
    fake(t);
    const { timeline, shapes, asked, drains, inked } = harness(t);
    shapes({ stops: [{ id: "held", code: 1, layer: "el2", span: true }, { id: "bind", code: 2, layer: "ic" }] });
    drains(1000, 3_000_000);
    const { from, to } = asked.at(-1);
    inked.length = 0;
    timeline.apply({
      window: { from, to },
      cols: { ts: [500_000, 900_000], code: [1, 2], cpu: [0, 0], start: [null, null], end: [500_000, null] },
    }, asked.at(-1));
    assert.deepEqual(inked.filter(({ colour }) => typeof colour !== "string").map(({ x }) => x), [96]);
  });
});

describe("timeline density", () => {
  it("is drawn where it was counted, beside the marks that were listed", (t) => {
    fake(t);
    const { answer, drains, fill, inked } = harness(t);
    paint();
    fill([{ ts: 1000, code: 2 }, { ts: 2000, code: 2 }]);
    drains(1000, 3000);
    inked.length = 0;
    answer({ bind: [0, 7] });

    /* The second half of what came after 2000, out of a window that runs from 1000 to 3000. */
    const at = inked.filter(({ colour }) => colour === "#0000ff").map(({ x }) => x);
    assert.deepEqual(at.map((x) => Math.round((x - 96) / 7.04)), [75]);
  });

  it("is no core's, whichever core's mark was there before", (t) => {
    fake(t);
    const { shapes, answer, canvas, fill, inked } = harness(t);
    paint();
    shapes({ stops: CATALOGUE, board: { cpus: 2 } });
    fill([{ ts: 1000, code: 1, cpu: 1 }, { ts: 2000, code: 1, cpu: 1 }]);
    fire(canvas, "dblclick");
    inked.length = 0;
    answer({ bind: [1] });
    assert.deepEqual(
      inked.map(({ colour }) => colour).filter((colour) => colour !== "#888888"),
      ["#0000ff"],
    );
  });
});

describe("timeline cursor", () => {
  it("announces the chain a selection sits in, not just the mark", (t) => {
    fake(t);
    const { chosen, pick, fill } = harness(t);
    fill(FOUR);

    pick(2);
    const choice = chosen.at(-1);
    assert.equal(choice.kind, "mark");
    assert.equal(choice.record.id, "bind");
    assert.equal(choice.record.edge, "inject");
    assert.equal(choice.index, 2);
    assert.equal(choice.total, 4);
    assert.equal(choice.next.id, "eoi");
    /* The gap from the previous mark, in real microseconds. */
    assert.equal(choice.dt, 200);
  });

  it("carries what the catalogue says about the mark, halting included", (t) => {
    fake(t);
    const { chosen, pick, fill } = harness(t);
    fill([{ ts: 1000, code: 1 }, { ts: 1100, code: 3 }]);

    /* A lane with no firmware symbol cannot be a stop, since arming one clears
       every breakpoint; the catalogue says which, and the mark carries it. */
    pick(0);
    assert.equal(chosen.at(-1).record.stop, true);
    pick(1);
    assert.equal(chosen.at(-1).record.stop, false);
  });

  it("has no gap to report at the first mark", (t) => {
    fake(t);
    const { chosen, pick, fill } = harness(t);
    fill(FOUR);

    pick(0);
    assert.equal(chosen.at(-1).dt, null);
  });

  it("steps from the record it is on, not from where that record was", (t) => {
    fake(t);
    const { chosen, key, canvas, fill, answer, drains } = harness(t);
    fill(FOUR);
    drains(1000, 5_001_100);
    /* A click picks without stopping the strip: the second mark, at 1100. */
    const on = { clientX: xOf(1100, { from: 1000, to: 1700 }), clientY: 30, pointerId: 1 };
    fire(canvas, "pointerdown", on);
    fire(canvas, "pointerup", on);
    assert.equal(chosen.at(-1).index, 1);

    /* A record five seconds on slides the live window past the oldest
       mark, so the same selection is now first rather than second. An
       index kept across that would name the record after the wrong one. */
    answer([{ ts: 5_001_100, code: 1 }]);

    key("ArrowRight");
    const choice = chosen.at(-1);
    assert.equal(choice.record.id, "bind", "stepped from a stale index");
    assert.equal(choice.record.ts, 1300);
    assert.equal(choice.index, 1);
    assert.equal(choice.total, 4);
  });

  it("walks back and forth through the same announcement", (t) => {
    fake(t);
    const { chosen, key, fill } = harness(t);
    fill(FOUR);

    key("ArrowRight"); /* nothing picked yet: start at the front */
    assert.equal(chosen.at(-1).index, 0);
    key("ArrowRight");
    assert.equal(chosen.at(-1).index, 1);
    key("ArrowLeft");
    assert.equal(chosen.at(-1).index, 0);
    /* And it does not walk off either end. */
    key("ArrowLeft");
    assert.equal(chosen.at(-1).index, 0);
  });

  it("prints the real gap however fast it is being replayed", (t) => {
    fake(t);
    const { chosen, playing, press, pick, fill } = harness(t);
    fill(FOUR);
    pick(0);

    press();
    assert.equal(playing(), true);
    t.mock.timers.tick(89);
    assert.equal(chosen.length, 1, "playback moved before its own floor");
    t.mock.timers.tick(1);
    assert.equal(chosen.at(-1).record.ts, 1100);

    t.mock.timers.tick(90);
    t.mock.timers.tick(90);
    /* Each announcement carries the gap the firmware recorded, never
       the delay the player waited. */
    assert.deepEqual(
      chosen.map((choice) => choice.dt),
      [null, 100, 200, 400],
    );
    /* The last record is the end of it. */
    assert.equal(playing(), false);
  });

  it("compresses an idle stretch without compressing what it says", (t) => {
    fake(t);
    const { chosen, press, pick, fill } = harness(t);
    /* Two seconds of nothing between the second and third records. */
    fill([
      { ts: 1000, code: 1 },
      { ts: 1100, code: 2 },
      { ts: 2_001_100, code: 1 },
    ]);
    pick(0);
    press();
    t.mock.timers.tick(90);
    assert.equal(chosen.at(-1).record.ts, 1100);

    /* Two real seconds, waited as nine hundred milliseconds. */
    t.mock.timers.tick(899);
    assert.equal(chosen.length, 2, "playback outran its own ceiling");
    t.mock.timers.tick(1);
    assert.equal(chosen.at(-1).record.ts, 2_001_100);
    assert.equal(chosen.at(-1).dt, 2_000_000, "the printed delta was the delay");
  });

  it("stops playing where it is asked to", (t) => {
    fake(t);
    const { chosen, playing, press, pick, fill } = harness(t);
    fill(FOUR);
    pick(0);
    press();

    press();
    assert.equal(playing(), false);
    const settled = chosen.length;
    t.mock.timers.tick(1000);
    assert.equal(chosen.length, settled);
  });

  it("drops a selection that a new machine's records cannot mean", (t) => {
    fake(t);
    const { timeline, chosen, key, playing, press, pick, fill } = harness(t);
    fill(FOUR);
    pick(1);
    press();

    timeline.newRun();
    assert.equal(playing(), false);

    /* The same timestamps arrive again. A kept cursor would recognise
       one of them and step to the third; a dropped one starts over. */
    fill(FOUR);
    key("ArrowRight");
    assert.equal(chosen.at(-1).index, 0);
  });
});

describe("timeline following", () => {
  const marks = (kit) => {
    kit.key("Home");
    const seen = [kit.chosen.at(-1).record.ts];
    while (kit.chosen.at(-1).index < kit.chosen.at(-1).total - 1) {
      kit.key("ArrowRight");
      seen.push(kit.chosen.at(-1).record.ts);
    }
    return seen;
  };

  it("asks only for what has arrived since the last answer", (t) => {
    fake(t);
    const { shapes, asked, answer, drains } = harness(t);
    shapes({ stops: CATALOGUE, limits: { buckets: 1024 } });

    /* At first for what the strip shows of the past, and no more columns than it draws them in. */
    drains(0, 9_000_000);
    assert.deepEqual(asked.at(-1), { op: "window", from: 4_000_000, to: 9_000_000, buckets: 704, limit: 1024 });

    answer([{ ts: 8_000_000, code: 1 }]);
    drains(0, 9_250_000);
    assert.deepEqual(asked.at(-1), { op: "window", from: 9_000_001, to: 9_250_000, buckets: 36, limit: 1024 });
  });

  it("moves on through a stretch too busy to list, and keeps what lies either side", (t) => {
    fake(t);
    const kit = harness(t);
    const { asked, chosen, answer, drains, pick } = kit;
    kit.fill(FOUR);
    drains(1000, 2000);
    answer({ bind: [9000, 9000] });

    drains(1000, 3000);
    assert.equal(asked.at(-1).from, 2001, "a density did not count as an answer");
    answer([{ ts: 2500, code: 1 }]);

    /* What was only counted lies between the last two marks, so neither is the other's neighbour. */
    pick(3);
    assert.equal(chosen.at(-1).next, null);
    pick(4);
    assert.deepEqual([chosen.at(-1).record.ts, chosen.at(-1).dt], [2500, null]);
    assert.deepEqual(marks(kit), [1000, 1100, 1300, 1700, 2500]);
  });

  it("asks one question at a time, and again when it was refused", (t) => {
    fake(t);
    const { timeline, asked, drains } = harness(t);
    drains(1000, 2000);
    drains(1000, 3000);
    assert.equal(asked.length, 1);

    timeline.refused(asked[0]);
    t.mock.timers.tick(250);
    assert.deepEqual([asked.length, asked[1].from, asked[1].to], [2, 1000, 3000]);
  });

  it("comes back from an old window to the present, not to the way there", (t) => {
    fake(t);
    const { asked, answer, drains, fill, canvas, followButton } = harness(t);
    fill(FOUR);
    fire(canvas, "dblclick");
    answer(FOUR);
    drains(1000, 60_000_000);
    assert.equal(asked.length, 2, "a strip that does not follow asked for the tail");

    fire(followButton, "click");
    t.mock.timers.tick(250);
    assert.deepEqual([asked.at(-1).from, asked.at(-1).to], [55_000_000, 60_000_000]);
  });

  it("takes only the answer to its own question, however alike the two read", (t) => {
    fake(t);
    const kit = harness(t);
    const { timeline, asked, chosen, key, answer, drains, followButton } = kit;
    drains(1000, 9000);
    timeline.tour(["bind"]);
    fire(followButton, "click");
    t.mock.timers.tick(250);
    const [tail, tour, again] = asked;
    assert.deepEqual([tour.from, tour.to], [again.from, again.to]);

    answer([{ ts: 1000, code: 1 }], tour);
    key("Home");
    assert.equal(chosen.at(-1).kind, "none", "a filtered answer was taken for the present");
    fire(followButton, "click");

    timeline.newRun();
    answer(FOUR, tail);
    key("Home");
    assert.equal(chosen.at(-1).kind, "none", "the last run's answer was taken for this one's");
  });

  it("keeps a stopped strip as it was while the bridge forgets", (t) => {
    fake(t);
    const kit = harness(t);
    kit.fill(FOUR);
    kit.drains(1000, 4_000_000);
    fire(kit.followButton, "click");
    kit.answer([{ ts: 4_000_000, code: 1 }]);
    kit.drains(50_000_000, 60_000_000);
    assert.deepEqual(marks(kit), [1000, 1100, 1300, 1700]);
  });

  it("shows what it holds of a chosen window until the answer comes", (t) => {
    fake(t);
    const kit = harness(t);
    kit.fill(FOUR);
    fire(kit.canvas, "dblclick");
    assert.deepEqual(marks(kit), [1000, 1100, 1300, 1700]);
    kit.answer([{ ts: 1200, code: 1 }]);
    assert.deepEqual(marks(kit), [1200]);
  });

  it("asks for nothing while folded, and for the present when opened", (t) => {
    fake(t);
    const { asked, drains, foldButton } = harness(t);
    fire(foldButton, "click");
    drains(1000, 9_000_000);
    assert.equal(asked.length, 0);
    fire(foldButton, "click");
    t.mock.timers.tick(250);
    assert.deepEqual([asked.at(-1).from, asked.at(-1).to], [4_000_000, 9_000_000]);
  });

  it("says on the strip which way it is pointed", (t) => {
    fake(t);
    const { timeline, strip, followButton } = harness(t);

    fire(followButton, "click");
    assert.equal(strip.dataset.follow, "off");
    assert.equal(followButton.getAttribute("aria-pressed"), "false");

    fire(followButton, "click");
    assert.equal(strip.dataset.follow, "on");
    assert.equal(followButton.getAttribute("aria-pressed"), "true");
  });
});

describe("timeline of a recording", () => {
  /* As a page meets one: the run is entered, the phase is told, and every
     summary the recording holds arrives at once. */
  const opened = (t) => {
    const kit = harness(t);
    kit.timeline.newRun();
    kit.timeline.setState({ phase: "replay" });
    for (const to of [2000, 9000]) kit.timeline.note({ span: { from: 1000, to, n: 4 } });
    return kit;
  };

  it("opens on all of it, once, with no present to follow", (t) => {
    fake(t);
    const { asked, answer, chosen, strip, followButton, key } = opened(t);
    t.mock.timers.tick(250);
    assert.deepEqual(asked, [{ op: "window", from: 1000, to: 9000, buckets: 4096 }]);
    assert.deepEqual([strip.dataset.follow, followButton.disabled], ["off", true]);

    answer(FOUR);
    key("End");
    assert.equal(chosen.at(-1).record.ts, 1700);
    key("Home");
    assert.equal(chosen.at(-1).record.ts, 1000);
    t.mock.timers.tick(5000);
    assert.equal(asked.length, 1, "it went on asking for a tail that cannot grow");
  });

  it("opens on all of it even for a reader who was already at the keys", (t) => {
    fake(t);
    const { asked, key } = opened(t);
    key("End");
    t.mock.timers.tick(250);
    assert.equal(asked.length, 1);
  });

  it("gives the present back to a machine that runs", (t) => {
    fake(t);
    const { timeline, asked, followButton } = opened(t);
    t.mock.timers.tick(250);
    timeline.newRun();
    timeline.setState({ phase: "running" });
    timeline.note({ span: { from: 1000, to: 9000, n: 4 } });
    t.mock.timers.tick(250);
    assert.equal(followButton.disabled, false);
    assert.deepEqual(asked.at(-1), { op: "window", from: 1000, to: 9000, buckets: 2, limit: 4096 });
  });
});

describe("timeline tour", () => {
  it("is a filtered window walked by the one cursor", (t) => {
    fake(t);
    const { timeline, asked, answer, chosen, strip, playing } = harness(t);
    timeline.note({ span: { from: 1000, to: 9000, n: 40 } });

    assert.equal(timeline.tour(["bind"]), true);
    assert.equal(strip.dataset.follow, "off", "a tour is not the present");
    assert.deepEqual(asked.at(-1), {
      op: "window",
      from: 1000,
      to: 9000,
      buckets: 4096,
      events: ["bind"],
    });

    /* The answer starts the same cursor a click moves, and playing it
       is the walk — no second way to draw a record. */
    answer(FOUR);
    assert.equal(chosen.at(-1).kind, "mark");
    assert.equal(chosen.at(-1).index, 0);
    assert.equal(playing(), true);
  });

  it("does not start once the reader has moved on from it", (t) => {
    fake(t);
    const moves = {
      "a drag": () => {},
      "the present": ({ followButton }) => fire(followButton, "click"),
      "a new run": ({ timeline, fill }) => {
        timeline.newRun();
        fill(FOUR);
      },
    };
    for (const [how, move] of Object.entries(moves)) {
      const kit = harness(t);
      const { timeline, asked, answer, canvas, fill, playing } = kit;
      fill(FOUR);
      timeline.tour(["bind"]);
      const walk = asked.at(-1);
      move(kit);
      fire(canvas, "pointerdown", { clientX: 200, clientY: 10, pointerId: 1 });
      fire(canvas, "pointerup", { clientX: 600, clientY: 10, pointerId: 1 });
      assert.equal(asked.at(-1).events, undefined, `${how}: the drag asked for nothing`);
      answer(FOUR, walk);
      answer(FOUR);
      assert.equal(playing(), false, how);
    }
  });

  it("refuses a tour of a run the bridge no longer holds", (t) => {
    fake(t);
    const { timeline, asked } = harness(t);
    assert.equal(timeline.tour(["bind"]), false);
    assert.equal(asked.length, 0);
  });
});

describe("timeline pointer and keys", () => {
  it("selects the record under a click, and only in its own lane", (t) => {
    fake(t);
    const { chosen, canvas, fill } = harness(t);
    fill(FOUR);
    const window_ = { from: 1000, to: 1700 };

    /* Lane 0 is `bind`, in catalogue order, twenty pixels tall. */
    const at = { clientX: xOf(1300, window_), clientY: 10, pointerId: 1 };
    fire(canvas, "pointerdown", at);
    fire(canvas, "pointerup", at);

    assert.equal(chosen.at(-1).kind, "mark");
    assert.equal(chosen.at(-1).record.ts, 1300);
    assert.equal(chosen.at(-1).index, 2, "a click took a path of its own");
  });

  it("takes the nearest mark in the lane pointed at, and none from empty space", (t) => {
    fake(t);
    const { chosen, canvas, fill } = harness(t);
    /* An `eoi` two ticks from a `bind`: near enough that a click aimed
       at the bind lane would land on it if the lane were not asked. */
    fill([{ ts: 1000, code: 1 }, { ts: 1002, code: 2 }, { ts: 1400, code: 2 }]);
    const window_ = { from: 1000, to: 1400 };
    const click = (ts, y) => {
      const at = { clientX: xOf(ts, window_), clientY: y, pointerId: 1 };
      fire(canvas, "pointerdown", at);
      fire(canvas, "pointerup", at);
    };

    click(1002, 10); /* lane 0 is `bind`, twenty pixels tall */
    assert.equal(chosen.at(-1).record.id, "bind");

    /* Six pixels' worth of time either side of a mark, and no more: a
       click on empty space selects nothing rather than answering with
       whatever is furthest away. */
    const before = chosen.length;
    click(1200, 10);
    assert.equal(chosen.length, before, "a click on empty space moved the cursor");
  });

  it("measures between two marks without moving the cursor", (t) => {
    fake(t);
    const { chosen, canvas, fill } = harness(t);
    fill(FOUR);
    const window_ = { from: 1000, to: 1700 };
    const first = { clientX: xOf(1300, window_), clientY: 10, pointerId: 1 };
    fire(canvas, "pointerdown", first);
    fire(canvas, "pointerup", first);

    const second = { clientX: xOf(1700, window_), clientY: 25, pointerId: 1, shiftKey: true };
    fire(canvas, "pointerdown", second);
    fire(canvas, "pointerup", second);

    const choice = chosen.at(-1);
    assert.equal(choice.kind, "delta");
    assert.equal(choice.from.id, "bind");
    assert.equal(choice.to.id, "eoi");
    assert.equal(choice.micros, 400);
  });

  it("steps on an arrow key, and stepping is not following", (t) => {
    fake(t);
    const { chosen, strip, key, playing, fill } = harness(t);
    fill(FOUR);

    key("ArrowRight");
    assert.equal(strip.dataset.follow, "off");
    assert.equal(chosen.at(-1).index, 0);
    key("ArrowRight");
    assert.equal(chosen.at(-1).index, 1);
    key("End");
    assert.equal(chosen.at(-1).index, 3);
    key("Home");
    assert.equal(chosen.at(-1).index, 0);

    key(" ");
    assert.equal(playing(), true);
    key(" ");
    assert.equal(playing(), false);
  });
});
