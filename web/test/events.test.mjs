/* Two reasons to hide a row, kept apart: the board's narrowing and the
   reader's muted badges. Folded into one set, dropping the narrowing would
   silently restore chips the reader had muted. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { createEvents } from "../workbench/js/events.mjs";
import { element, findAll, fire, installDom } from "./dom.mjs";
import { fed } from "./fed.mjs";

function harness() {
  installDom();
  const list = element("div");
  const filters = element("div");
  const resetButton = element("button");
  const clearButton = element("button");
  let released = 0;
  const { view: events, shapes } = fed(({ world }) => createEvents({
    list, filters, resetButton, clearButton, world, onAll: () => (released += 1),
  }));
  shapes({ taxonomy: { badges: [{ name: "GIC", layer: "ic" }, { name: "SMP", layer: "pe" }] } });
  events.addEvent(1e9, { badge: "GIC", message: "spi 33" });
  events.addEvent(2e9, { badge: "SMP", message: "cross" });
  events.addNotice(3e9, "연결됨");
  return { events, shapes, list, filters, resetButton, clearButton, released: () => released };
}

const chip = (filters, name) =>
  findAll(filters, "fchip").find((found) => found.textContent === name);

const showing = (list) =>
  findAll(list, "erow")
    .filter((row) => !row.hidden && !row.parentNode.hidden)
    .map((row) => row.dataset.badge);

describe("event log filters", () => {
  it("keeps the board's narrowing out of the reader's muting", () => {
    const { events, list, filters, resetButton, released } = harness();
    assert.deepEqual(showing(list), ["GIC", "SMP", "LIFE"]);

    fire(chip(filters, "SMP"), "click");
    assert.deepEqual(showing(list), ["GIC", "LIFE"]);
    assert.equal(chip(filters, "SMP").getAttribute("aria-pressed"), "false");

    events.narrow(["SMP"]);
    assert.deepEqual(showing(list), [], "narrowing consulted only one layer");
    assert.equal(filters.classes.has("narrowed"), true);

    /* Dropping the narrowing restores what the board hid, and nothing
       the reader hid. */
    events.narrow(null);
    assert.deepEqual(showing(list), ["GIC", "LIFE"], "narrowing wrote the reader's filter");
    assert.equal(filters.classes.has("narrowed"), false);

    /* Everything again lets go of the board's narrowing too, which is the board's to undo. */
    assert.equal(released(), 0);
    fire(resetButton, "click");
    assert.deepEqual(showing(list), ["GIC", "SMP", "LIFE"]);
    assert.equal(released(), 1);
  });

  it("does not leave a vanished badge's rows hidden", () => {
    const { shapes, list, filters } = harness();
    fire(chip(filters, "SMP"), "click");
    assert.deepEqual(showing(list), ["GIC", "LIFE"]);

    /* A new run publishes a vocabulary without it; its chip is gone, so
       there is nothing left to switch it back on with. */
    shapes({ taxonomy: { badges: [{ name: "GIC", layer: "ic" }] } });
    assert.equal(chip(filters, "SMP"), undefined);
    assert.deepEqual(showing(list), ["GIC", "SMP", "LIFE"]);
  });

  it("draws a badge in the layer the bridge gives it, in the filter and on the row", () => {
    const { list, filters } = harness();
    assert.equal(chip(filters, "GIC").dataset.layer, "ic");
    assert.deepEqual(findAll(list, "erow").map((row) => row.dataset.layer), ["ic", "pe", ""]);
  });

  it("cuts at the cursor without cutting this session's own remarks", () => {
    const { events, list } = harness();
    events.cutAt(1.5e9);
    /* The notice has no run time: it is not a moment in the run. */
    assert.deepEqual(showing(list), ["GIC", "LIFE"]);

    events.cutAt(null);
    assert.deepEqual(showing(list), ["GIC", "SMP", "LIFE"]);
  });

  it("keeps the badge filter and the cursor from undoing each other", () => {
    const { events, list, filters } = harness();
    /* The cut walks only the rows that changed side, so the rest have
       to already say what the one predicate would say — including the
       ones a muted badge is holding down. */
    fire(chip(filters, "GIC"), "click");
    events.cutAt(1.5e9);
    assert.deepEqual(showing(list), ["LIFE"]);

    events.cutAt(null);
    assert.deepEqual(showing(list), ["SMP", "LIFE"]);

    fire(chip(filters, "GIC"), "click");
    assert.deepEqual(showing(list), ["GIC", "SMP", "LIFE"]);
  });
});
