/* The one panel that acts on the machine: what it builds from the published
   op rows, what it sends when pressed, and when it declines to rebuild, since
   a republished topology must not clear the INTID a reader just typed. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { createDrive } from "../workbench/js/drive.mjs";
import { element, find, findAll, fire, installDom } from "./dom.mjs";
import { fed } from "./fed.mjs";

const band = (kind, lo, hi, dflt = 0) => ({ kind, lo, hi, default: dflt, free: lo > hi });
const free = (kind = "plain") => band(kind, 1, 0);

/* Each row carries its own prose, the way the bridge sends it: the panel
   draws the name it was given and falls back to the machine's word. */
const RUN = {
  command: {
    ops: [
      { name: "mark", code: 1, label: "표식", action: "남기기", args: [free()] },
      {
        name: "spi", code: 2, label: "SPI", action: "주입",
        args: [band("vm", 0, 3), band("plain", 32, 63, 32)],
      },
      {
        name: "slice", code: 3, label: "슬라이스", action: "적용",
        args: [band("micros", 500, 1000, 500)],
      },
    ],
    period_us: 2000,
    slots: 8,
  },
  guests: [{ slot: 0, name: "ping" }, { slot: 2, name: "pong" }],
};

/* The INTID an SPI for this guest would carry: the one number on its card. */
const intidField = (seats, slot = 0) => find(seats.get(slot), "dnum");

/* A fresh answer with the same content, which is what a republished
   topology looks like from here. */
const again = (over = {}) => ({
  ...structuredClone(RUN),
  command: { ...structuredClone(RUN.command), ...over },
});

/* What of the session this panel follows: whether the bridge would take a command now. */
const LIVE = { can: ["input"] };
const DEAF = { can: [] };

function harness({ live = true } = {}) {
  installDom();
  const panel = element("div"); /* the pane and the cards, as the page holds them */
  const root = element("div");
  const note = element("div");
  const seats = new Map([0, 1, 2, 3].map((slot) => [slot, element("div")]));
  panel.append(root, ...seats.values());
  const sent = [];
  const { view: drive, shapes } = fed(({ world }) => createDrive({
    root, seatOf: (slot) => seats.get(slot), note, world, send: (data) => `wb:${sent.push(data)}`,
  }));
  if (live) drive.setState(LIVE);
  return { drive, shapes, panel, root, seats, note, sent };
}

const issuers = (root) => findAll(root, "btn");

const press = (root, label) =>
  fire(
    findAll(root, "btn").find((control) => control.textContent === label),
    "click",
  );

describe("drive panel", () => {
  it("issues nothing before the wire has said anything", () => {
    const { shapes, panel, sent } = harness({ live: false });
    shapes(RUN);

    /* The rows are drawn from the topology, but a page that has not
       heard from the bridge has no machine to issue to. */
    assert.ok(issuers(panel).every((control) => control.disabled));
    press(panel, "주입");
    assert.deepEqual(sent, []);
  });

  it("stands down where the bridge would refuse and comes back with the machine", () => {
    const { drive, shapes, panel, sent } = harness();
    shapes(RUN);
    assert.ok(issuers(panel).every((control) => !control.disabled));

    drive.setState(DEAF);
    assert.ok(issuers(panel).every((control) => control.disabled));
    press(panel, "주입");
    /* A world rebuilt meanwhile draws its controls in the same standing. */
    shapes(again({ period_us: 3000 }));
    assert.ok(issuers(panel).every((control) => control.disabled));
    press(panel, "주입");
    assert.deepEqual(sent, []);

    drive.setState(LIVE);
    press(panel, "주입");
    assert.deepEqual(sent, [{ op: "spi", a: 0, b: 32 }]);
  });

  it("builds a control for each op the run declares and no other", () => {
    const { shapes, panel } = harness();
    shapes(again({ ops: [RUN.command.ops[0]] }));

    assert.deepEqual(issuers(panel).map((control) => control.textContent), ["남기기"]);
  });

  it("builds a control for an op it was never taught", () => {
    /* The point of the rows: a firmware that added an opcode gets a
       control here without this file moving. Unlabelled, so it shows
       the machine's own word rather than a stale translation. */
    const { shapes, panel, sent } = harness();
    shapes(
      again({ ops: [{ name: "nudge", code: 9, args: [band("plain", 0, 1)] }] }),
    );

    assert.deepEqual(
      findAll(panel, "dlabel").map((label) => label.textContent),
      ["nudge"],
    );
    find(panel, "dnum").value = "1";
    press(panel, "nudge");
    assert.deepEqual(sent.at(-1), { op: "nudge", a: 1, b: 0 });
  });

  it("puts a command on a VM on the card of each guest it can name", () => {
    const { shapes, root, seats, sent } = harness();
    shapes(RUN);
    assert.deepEqual([...seats].filter(([, seat]) => issuers(seat).length).map(([slot]) => slot), [0, 2]);
    assert.deepEqual(issuers(root).map((control) => control.textContent), ["남기기", "적용"]);

    /* The card says which VM, by its slot and not by its place in the list. */
    intidField(seats, 2).value = "40";
    press(seats.get(2), "주입");
    press(seats.get(0), "주입");
    assert.deepEqual(sent, [{ op: "spi", a: 2, b: 40 }, { op: "spi", a: 0, b: 32 }]);
  });

  it("offers no command on a guest outside the range the op declares", () => {
    const { shapes, seats } = harness();
    shapes(again({ ops: [{ name: "stop", code: 4, args: [band("vm", 0, 1)] }] }));
    assert.equal(issuers(seats.get(0)).length, 1);
    assert.equal(issuers(seats.get(2)).length, 0);
  });

  it("bounds the SPI control by the range the run declares", () => {
    const { shapes, seats } = harness();
    shapes(RUN);

    const intid = intidField(seats);
    assert.equal(intid.min, "32");
    assert.equal(intid.max, "63");
    assert.equal(intid.value, "32");
  });

  it("offers the quantum's own band and starts at the value it booted with", () => {
    const { shapes, root, sent } = harness();
    shapes(RUN);

    const quantum = findAll(root, "dnum")[1];
    assert.equal(quantum.min, "500");
    assert.equal(quantum.max, "1000");
    assert.equal(quantum.value, "500");

    quantum.value = "1000";
    press(root, "적용");
    assert.deepEqual(sent.at(-1), { op: "slice", a: 1000, b: 0 });
  });

  it("numbers each mark, so two of them are distinguishable", () => {
    /* The count follows the free tag, not the opcode: an argument with
       no band is a tag, and a tag nobody varies brackets nothing. */
    const { shapes, panel, sent } = harness();
    shapes(RUN);

    press(panel, "남기기");
    press(panel, "남기기");
    assert.deepEqual(sent, [
      { op: "mark", a: 1, b: 0 },
      { op: "mark", a: 2, b: 0 },
    ]);
  });

  it("keeps what a reader typed when the run repeats what it accepts", () => {
    const { shapes, seats } = harness();
    shapes(RUN);
    const intid = intidField(seats);
    intid.value = "40";

    shapes(again());

    assert.equal(intidField(seats), intid, "rebuilt on an unchanged answer");
    assert.equal(intidField(seats).value, "40");
  });

  it("rebuilds when the run changes what it accepts", () => {
    const { shapes, seats } = harness();
    shapes(RUN);
    intidField(seats).value = "40";

    const widened = structuredClone(RUN.command.ops);
    widened[1].args[1] = band("plain", 32, 95, 32);
    shapes(again({ ops: widened }));

    const intid = intidField(seats);
    assert.equal(intid.max, "95");
    assert.equal(intid.value, "32", "kept a bound the run had moved");
  });

  it("says so when a run takes no commands at all", () => {
    const { shapes, panel, root, note } = harness();
    shapes(RUN);

    shapes({ guests: RUN.guests });

    assert.equal(root.hidden, true);
    assert.equal(findAll(panel, "drow").length, 0, "left a command on a card");
    assert.equal(note.textContent, "이 실행은 명령을 받지 않는다");
  });
});

describe("drive verdict", () => {
  it("reports nothing until the machine answers", () => {
    const { shapes, panel, note } = harness();
    shapes(RUN);
    press(panel, "남기기");
    /* The wait and the ring's depth: the ring refuses when it is full,
       so the depth is the number a refusal is read against. */
    assert.equal(note.textContent, "≤2 ms · 8칸");
  });

  it("keeps the wait beside what the machine did with it", () => {
    const { drive, shapes, note } = harness();
    shapes(RUN);

    drive.answered({ op: "spi", a: 0, b: 33, result: "ok" });
    /* Trailing zeros dropped, interior ones kept: `spi 0 33` names VM 0,
       where `mark 1 0` says nothing the tag did not. */
    assert.equal(note.textContent, "≤2 ms · 8칸 · spi 0 33 → ok");
    assert.equal(note.classes.has("bad"), false);

    drive.answered({ op: "mark", a: 1, b: 0, result: "refused" });
    assert.equal(note.textContent, "≤2 ms · 8칸 · mark 1 → refused");
    assert.equal(note.classes.has("bad"), true);
  });

  it("says why its own command was not taken, until another one is", () => {
    const { drive, shapes, panel, note } = harness();
    shapes(RUN);
    press(panel, "남기기");
    drive.refused("wb:0", "cmd: read-only");
    assert.equal(note.textContent, "≤2 ms · 8칸", "somebody else's refusal");
    drive.refused("wb:1", "cmd: read-only");
    assert.equal(note.textContent, "≤2 ms · 8칸 · mark 1 거절 — cmd: read-only");
    assert.equal(note.title, note.textContent, "a pane too narrow for it cuts the reason off");
    assert.equal(note.classes.has("bad"), true);

    press(panel, "남기기");
    drive.answered({ op: "mark", a: 2, b: 0, result: "ok" });
    assert.equal(note.textContent, "≤2 ms · 8칸 · mark 2 → ok");
    assert.equal(note.classes.has("bad"), false);

    drive.newRun();
    drive.refused("wb:2", "cmd: the run ended");
    assert.equal(note.textContent, "≤2 ms · 8칸", "a refusal of the last run's");
    assert.equal(note.title, note.textContent);
  });

  it("ignores an answer from a run it is not driving", () => {
    const { drive, note } = harness();
    drive.answered({ op: "mark", a: 1, b: 0, result: "ok" });
    assert.equal(note.textContent, "");
  });
});
