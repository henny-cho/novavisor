/* The cursor over the trace strip: one selection moved four ways (click,
   arrow key, tour, playback). It holds a record and derives its position, so
   what matters is what "the next one" answers after the list has changed. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { blend } from "../workbench/js/format.mjs";
import { createTimeline } from "../workbench/js/timeline.mjs";
import { element, fire, gesture, installDom } from "./dom.mjs";

/* One tick is one microsecond, so a gap and its printed delta are the
   same number and a wrong one cannot hide in the conversion. */
const FREQ = 1_000_000;
const CATALOGUE = [
  { id: "bind", code: 1, edge: "inject", layer: "el2", fields: ["lr"], stop: true },
  { id: "eoi", code: 2, edge: "inject", layer: "ic", fields: [], stop: true },
  /* A record about the stream rather than a moment in the firmware, so
     there is no symbol to break on — the shape `trace.gap` has. */
  { id: "gap", code: 3, fields: ["count", "from"], stop: false, span: true },
];
/* Wide enough that a lane is its own band of pixels: two lanes at 20px
   in a 200px strip, and 704px of plot after the caption gutter. */
const BOX = { left: 0, top: 0, width: 800, height: 200 };

function harness() {
  installDom();
  const strip = element("div");
  const canvas = element("canvas");
  canvas.rect = BOX;
  const pen = canvas.getContext("2d");
  const drawn = new Set(); /* every colour a mark was filled in */
  pen.fillRect = () => drawn.add(pen.fillStyle);
  canvas.getContext = () => pen;
  const followButton = element("button");
  const playButton = element("button");
  const asked = [];
  const chosen = [];
  const timeline = createTimeline({
    strip,
    canvas,
    foldButton: element("button"),
    followButton,
    playButton,
    prevButton: element("button"),
    nextButton: element("button"),
    request: (data) => asked.push(data),
    onSelect: (choice) => chosen.push(choice),
  });
  timeline.setCatalogue(CATALOGUE);
  const key = (name) => fire(canvas, "keydown", gesture({ key: name }));
  return {
    timeline, asked, chosen, drawn, canvas, strip, followButton, key,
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

const columns = (records) => ({
  ts: records.map((record) => record.ts),
  code: records.map((record) => record.code),
  cpu: records.map((record) => record.cpu ?? 0),
  a: records.map(() => 0),
  b: records.map(() => 0),
  c: records.map(() => 0),
});

/* A window answer of the kind the bridge sends unasked while following:
   records, relative to the window's own start. */
const answer = (from, records, to = from + 100_000) => ({
  window: { from, to, freq_hz: FREQ },
  cols: columns(records),
});

/* Four records 1000, 1100, 1300, 1700 — alternating lanes, so which one
   a move landed on is readable from its id alone. */
const FOUR = [
  { ts: 0, code: 1 },
  { ts: 100, code: 2 },
  { ts: 300, code: 1 },
  { ts: 700, code: 2 },
];

const fake = (t) => t.mock.timers.enable({ apis: ["setTimeout"] });

/* Where a record was drawn, from the same geometry the paint uses. */
const xOf = (ts, window_) => 96 + ((ts - window_.from) / (window_.to - window_.from)) * 704;

describe("timeline colours", () => {
  it("draws a lane in its layer's colour, and a further core's marks nearer the ink", () => {
    const tokens = { "--el2": "#0000ff", "--ic": "#00ff00", "--act": "#ff8000", "--ink": "#ffffff" };
    const { timeline, drawn, pick } = harness();
    globalThis.getComputedStyle = () => ({ getPropertyValue: (name) => tokens[name] ?? "" });
    timeline.setBoard({ cpus: 2 });
    timeline.apply(answer(1000, [{ ts: 0, code: 1 }, { ts: 300, code: 1, cpu: 1 }, { ts: 700, code: 2 }]));

    const marks = ["#0000ff", blend("#0000ff", "#ffffff", 0.3), "#00ff00"];
    assert.deepEqual(marks.filter((colour) => !drawn.has(colour)), []);
    assert.equal(drawn.has("#ff8000"), false, "nothing is picked yet");
    pick(0);
    assert.equal(drawn.has("#ff8000"), true);
  });
});

describe("timeline cursor", () => {
  it("announces the chain a selection sits in, not just the mark", (t) => {
    fake(t);
    const { timeline, chosen, pick } = harness();
    timeline.apply(answer(1000, FOUR));

    pick(2);
    const choice = chosen.at(-1);
    assert.equal(choice.kind, "mark");
    assert.equal(choice.record.id, "bind");
    assert.equal(choice.record.edge, "inject");
    assert.deepEqual(choice.record.fields, ["lr"]);
    assert.equal(choice.index, 2);
    assert.equal(choice.total, 4);
    assert.equal(choice.next.id, "eoi");
    /* The gap from the previous mark, in real microseconds. */
    assert.equal(choice.dt, 200);
  });

  it("carries what the catalogue says about the mark, halting included", (t) => {
    fake(t);
    const { timeline, chosen, pick } = harness();
    timeline.apply(answer(1000, [{ ts: 0, code: 1 }, { ts: 100, code: 3 }]));

    /* A lane with no firmware symbol cannot be a stop, since arming one clears
       every breakpoint; the catalogue says which, and the mark carries it. */
    pick(0);
    assert.equal(chosen.at(-1).record.stop, true);
    pick(1);
    assert.equal(chosen.at(-1).record.stop, false);
  });

  it("has no gap to report at the first mark", (t) => {
    fake(t);
    const { timeline, chosen, pick } = harness();
    timeline.apply(answer(1000, FOUR));

    pick(0);
    assert.equal(chosen.at(-1).dt, null);
  });

  it("steps from the record it is on, not from where that record was", (t) => {
    fake(t);
    const { timeline, chosen, key, pick } = harness();
    timeline.apply(answer(1000, FOUR));
    pick(1); /* the record at 1100 */
    assert.equal(chosen.at(-1).index, 1);

    /* A record five seconds on slides the live window past the oldest
       mark, so the same selection is now first rather than second. An
       index kept across that would name the record after the wrong one. */
    timeline.apply(answer(5_001_100, [{ ts: 0, code: 1 }]));

    key("ArrowRight");
    const choice = chosen.at(-1);
    assert.equal(choice.record.id, "bind", "stepped from a stale index");
    assert.equal(choice.record.ts, 1300);
    assert.equal(choice.index, 1);
    assert.equal(choice.total, 4);
  });

  it("walks back and forth through the same announcement", (t) => {
    fake(t);
    const { timeline, chosen, key } = harness();
    timeline.apply(answer(1000, FOUR));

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
    const { timeline, chosen, playing, press, pick } = harness();
    timeline.apply(answer(1000, FOUR));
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
    const { timeline, chosen, press, pick } = harness();
    /* Two seconds of nothing between the second and third records. */
    timeline.apply(
      answer(1000, [
        { ts: 0, code: 1 },
        { ts: 100, code: 2 },
        { ts: 2_000_100, code: 1 },
      ]),
    );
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
    const { timeline, chosen, playing, press, pick } = harness();
    timeline.apply(answer(1000, FOUR));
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
    const { timeline, chosen, key, playing, press, pick } = harness();
    timeline.apply(answer(1000, FOUR));
    pick(1);
    press();

    timeline.newRun();
    assert.equal(playing(), false);

    /* The same timestamps arrive again. A kept cursor would recognise
       one of them and step to the third; a dropped one starts over. */
    timeline.apply(answer(1000, FOUR));
    key("ArrowRight");
    assert.equal(chosen.at(-1).index, 0);
  });
});

describe("timeline following", () => {
  it("asks only for what has arrived since the last answer", (t) => {
    fake(t);
    const { timeline, asked } = harness();
    timeline.setLimits({ buckets: 1024 });

    timeline.note({ span: { from: 0, to: 4000, n: 12, freq_hz: FREQ } });
    t.mock.timers.tick(250);
    /* Holding nothing, it asks from the present rather than for the
       whole run — which would come back as density every time. */
    assert.deepEqual(asked.at(-1), { op: "window", from: 4000, to: 4000, buckets: 1024 });

    timeline.apply(answer(1000, FOUR));
    timeline.note({ span: { from: 0, to: 9000, n: 20, freq_hz: FREQ } });
    t.mock.timers.tick(250);
    assert.deepEqual(asked.at(-1), { op: "window", from: 1701, to: 9000, buckets: 1024 });
  });

  it("says on the strip which way it is pointed", (t) => {
    fake(t);
    const { timeline, strip, followButton } = harness();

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
  const opened = () => {
    const kit = harness();
    kit.timeline.newRun();
    kit.timeline.setState({ phase: "replay" });
    for (const to of [2000, 9000]) kit.timeline.note({ span: { from: 1000, to, n: 4, freq_hz: FREQ } });
    return kit;
  };

  it("opens on all of it, once, with no present to follow", (t) => {
    fake(t);
    const { timeline, asked, chosen, strip, followButton, key } = opened();
    t.mock.timers.tick(250);
    assert.deepEqual(asked, [{ op: "window", from: 1000, to: 9000, buckets: 4096 }]);
    assert.deepEqual([strip.dataset.follow, followButton.disabled], ["off", true]);

    timeline.apply(answer(1000, FOUR, 9000));
    key("End");
    assert.equal(chosen.at(-1).record.ts, 1700);
    key("Home");
    assert.equal(chosen.at(-1).record.ts, 1000);
    t.mock.timers.tick(5000);
    assert.equal(asked.length, 1, "it went on asking for a tail that cannot grow");
  });

  it("opens on all of it even for a reader who was already at the keys", (t) => {
    fake(t);
    const { asked, key } = opened();
    key("End");
    t.mock.timers.tick(250);
    assert.equal(asked.length, 1);
  });

  it("gives the present back to a machine that runs", (t) => {
    fake(t);
    const { timeline, asked, followButton } = opened();
    t.mock.timers.tick(250);
    timeline.newRun();
    timeline.setState({ phase: "running" });
    timeline.note({ span: { from: 1000, to: 9000, n: 4, freq_hz: FREQ } });
    t.mock.timers.tick(250);
    assert.equal(followButton.disabled, false);
    assert.deepEqual(asked.at(-1), { op: "window", from: 9000, to: 9000, buckets: 4096 });
  });
});

describe("timeline tour", () => {
  it("is a filtered window walked by the one cursor", (t) => {
    fake(t);
    const { timeline, asked, chosen, strip, playing } = harness();
    timeline.note({ span: { from: 1000, to: 9000, n: 40, freq_hz: FREQ } });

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
    timeline.apply(answer(1000, FOUR, 9000));
    assert.equal(chosen.at(-1).kind, "mark");
    assert.equal(chosen.at(-1).index, 0);
    assert.equal(playing(), true);
  });

  it("does not start once the reader has moved on from it", (t) => {
    fake(t);
    const moves = {
      "a drag": () => {},
      "the present": ({ followButton }) => fire(followButton, "click"),
      "a new run": ({ timeline }) => {
        timeline.newRun();
        timeline.note({ span: { from: 1000, to: 9000, n: 40, freq_hz: FREQ } });
        timeline.apply(answer(1000, FOUR, 9000));
      },
    };
    for (const [how, move] of Object.entries(moves)) {
      const kit = harness();
      const { timeline, asked, canvas, playing } = kit;
      timeline.note({ span: { from: 1000, to: 9000, n: 40, freq_hz: FREQ } });
      timeline.apply(answer(1000, FOUR, 9000));
      timeline.tour(["bind"]);
      move(kit);
      fire(canvas, "pointerdown", { clientX: 200, clientY: 10, pointerId: 1 });
      fire(canvas, "pointerup", { clientX: 600, clientY: 10, pointerId: 1 });
      const { from, to } = asked.at(-1);
      assert.equal(asked.at(-1).events, undefined, `${how}: the drag asked for nothing`);
      timeline.apply(answer(from, FOUR, to));
      assert.equal(playing(), false, how);
    }
  });

  it("refuses a tour of a run the bridge no longer holds", (t) => {
    fake(t);
    const { timeline, asked } = harness();
    assert.equal(timeline.tour(["bind"]), false);
    assert.equal(asked.length, 0);
  });
});

describe("timeline pointer and keys", () => {
  it("selects the record under a click, and only in its own lane", (t) => {
    fake(t);
    const { timeline, chosen, canvas } = harness();
    timeline.apply(answer(1000, FOUR));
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
    const { timeline, chosen, canvas } = harness();
    /* An `eoi` two ticks from a `bind`: near enough that a click aimed
       at the bind lane would land on it if the lane were not asked. */
    timeline.apply(answer(1000, [{ ts: 0, code: 1 }, { ts: 2, code: 2 }, { ts: 400, code: 2 }]));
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
    const { timeline, chosen, canvas } = harness();
    timeline.apply(answer(1000, FOUR));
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
    const { timeline, chosen, strip, key, playing } = harness();
    timeline.apply(answer(1000, FOUR));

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
