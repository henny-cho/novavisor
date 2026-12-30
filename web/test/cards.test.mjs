/* VM card test: the cards a topology mints, and what one console line
   does to the card it belongs to. The slot rule is the console's — a
   line claiming a slot the board cannot host is guest text that looks
   tagged — so it is stated here against the other thing it mints. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { createCards } from "../workbench/js/cards.mjs";
import { element, find, findAll, installDom } from "./dom.mjs";
import { fed } from "./fed.mjs";

const GUESTS = [
  { slot: 0, name: "linux", vcpus: 2 },
  { slot: 1, name: "zephyr", vcpus: 1 },
];

const TOPOLOGY = {
  board: { max_guests: 4 },
  observations: { "smp.claim": {}, "vm.generation": {}, "smp.budget": {}, "dev.heartbeat": { stamps: [""] } },
  guests: GUESTS,
  limits: { restarts: 3 },
  taxonomy: { lifecycle_phase: { 0: "Idle", 1: "Reserved", 2: "Quiescing", 3: "Booting", 4: "Isolated" } },
};

function harness({ slots = 4 } = {}) {
  installDom();
  const root = element("div");
  const about = element("div");
  const kit = fed((held) => createCards({ root, about, ...held }));
  kit.shapes({ ...TOPOLOGY, board: { max_guests: slots } });
  return { root, about, ...kit };
}

const cards = (root) => findAll(root, "card");
const partOf = (card, className) => find(card, className).textContent;

describe("vm cards", () => {
  it("mints one card per guest the topology names", () => {
    const { root } = harness();
    const minted = cards(root);
    assert.equal(minted.length, 2);
    assert.deepEqual(minted.map((card) => partOf(card, "cvm")), ["vm0", "vm1"]);
    assert.deepEqual(minted.map((card) => partOf(card, "cnm")), ["linux", "zephyr"]);
    assert.deepEqual(minted.map((card) => partOf(card, "cvc")), ["vCPU 2", "vCPU 1"]);
    /* Nothing is inferred: a guest that has not printed says so. */
    assert.deepEqual(minted.map((card) => partOf(card, "cc")), ["0줄", "0줄"]);
  });

  it("says above them what the run is, in one line that keeps the whole in its tip", () => {
    const { about, shapes } = harness();
    assert.equal(about.hidden, true, "a page with nothing running named something");
    shapes({ ...TOPOLOGY, demo: "12_zephyr", variant: "dma", description: "Zephyr boots." });
    assert.equal(about.hidden, false);
    assert.equal(about.textContent, "12_zephyr · dma — Zephyr boots.");
    assert.equal(about.title, about.textContent);
    shapes({ ...TOPOLOGY, demo: "02_timer" });
    assert.equal(about.textContent, "02_timer");
  });

  it("marks the card a console line belongs to", () => {
    const { view, root } = harness();

    view.touch(1, "zephyr boot banner");
    view.settle();
    const [first, second] = cards(root);
    assert.equal(second.classes.has("act"), true);
    assert.equal(partOf(second, "cl"), "zephyr boot banner");
    assert.equal(partOf(second, "cc"), "1줄");
    /* The line belongs to one guest, and only that one moved. */
    assert.equal(first.classes.has("act"), false);
    assert.equal(partOf(first, "cc"), "0줄");
  });

  it("writes a card once for a burst, not once per line", () => {
    const { view, root } = harness();

    for (let n = 0; n < 200; n += 1) view.touch(0, `line ${n}`);
    /* Nothing is on screen until the batch ends: the 199 lines before
       the last would each have written a card nobody ever saw. */
    assert.equal(partOf(cards(root)[0], "cc"), "0줄");

    view.settle();
    const [first] = cards(root);
    assert.equal(partOf(first, "cc"), "200줄");
    assert.equal(partOf(first, "cl"), "line 199");
  });

  it("mints nothing for a slot the board cannot host", () => {
    const { view, root } = harness({ slots: 2 });

    view.touch(5, "[vm5] a line that only looks tagged");
    assert.equal(cards(root).length, 2);
  });

  it("keeps the cards and starts the counters over at a run boundary", () => {
    const { view, root } = harness();
    view.touch(0, "linux kernel started");
    view.touch(0, "and a second line");
    view.settle();

    view.newRun();
    const minted = cards(root);
    assert.equal(minted.length, 2);
    assert.deepEqual(minted.map((card) => partOf(card, "cc")), ["0줄", "0줄"]);
    assert.equal(partOf(minted[0], "cl"), "출력 없음");
    assert.equal(minted[0].classes.has("act"), false);
  });

  const claim = (word) => ({ phase: 0, stop: false, on: false, epoch: 1, by: null, ...word });
  const states = (kit, words, rest = {}, ts = 1000) => {
    for (const [topic, values] of Object.entries({ "smp.claim": words, ...rest })) {
      kit.says({ kind: "snapshot", topic, ts: 1, src: "S", data: { ts, values } });
    }
    kit.settles();
    return cards(kit.root);
  };

  it("says what a VM's claim word says, in one word", () => {
    const words = (one, other) => states(harness(), [claim(one), claim(other)]).map((card) => partOf(card, "cst"));
    assert.deepEqual(words({ on: true }, {}), ["켜짐", "꺼짐"]);
    assert.deepEqual(words({ phase: 2 }, { phase: 4 }), ["전환 중 · Quiescing", "격리됨"]);
  });

  it("says how many lives a VM has had, how many resets it has spent and who asked last", () => {
    const life = (card) => findAll(card, "cs")[0].textContent;
    const [first, second] = states(harness(), [claim({ on: true, by: "watchdog" }), claim({})],
      { "vm.generation": [2, 0], "smp.budget": [1, 0] });
    assert.equal(life(first), "세대 2 · 재시작 1/3 · 마지막 요청 watchdog");
    assert.equal(life(second), "재시작 0/3", "a VM never started has no life and nobody asked");

    /* A recording made before the bridge said the limit. */
    const older = harness();
    older.shapes({ ...TOPOLOGY, limits: {} });
    assert.equal(life(states(older, [claim({}), claim({})], { "smp.budget": [1, 0] })[0]), "재시작 1");
  });

  it("counts down to the heartbeat a VM owes, and says when it is late", () => {
    const kit = harness();
    kit.clock(1e6);
    const watchdog = () => cards(kit.root).map((card) => findAll(card, "cs")[1].textContent);
    states(kit, [claim({ on: true }), claim({ on: true })], { "dev.heartbeat": [1_201_000, null] });
    assert.deepEqual(watchdog(), ["워치독 1.2s 뒤", ""]);
    states(kit, [claim({ on: true }), claim({ on: true })], {}, 701_000);
    assert.deepEqual(watchdog(), ["워치독 500.0ms 뒤", ""]);
    states(kit, [claim({ on: true }), claim({ on: true })], {}, 1_300_000);
    assert.deepEqual(watchdog(), ["워치독 마감 지남", ""]);
    states(kit, [claim({ on: false }), claim({ on: true })], {}, 701_000);
    assert.deepEqual(watchdog(), ["", ""], "a VM that is off owes none");
  });
});
