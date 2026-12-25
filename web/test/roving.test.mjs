/* One tab stop for a set: where Tab lands, and where each key goes from there. */

import assert from "node:assert/strict";
import { beforeEach, describe, it } from "node:test";

import { createRoving } from "../workbench/js/primitives/roving.mjs";
import { element, fire, installDom } from "./dom.mjs";

describe("a set with one tab stop", () => {
  beforeEach(installDom);

  function harness(count = 3) {
    const root = element("div");
    const set = Array.from({ length: count }, () => element("button"));
    const moved = [];
    const roving = createRoving(root, { items: () => set, onMove: (item) => moved.push(set.indexOf(item)) });
    roving.hold(null);
    let prevented = 0;
    const press = (key, target, held = {}) => fire(root, "keydown", { ...held, key, target, preventDefault: () => (prevented += 1) });
    const stops = () => set.flatMap((item, index) => (item.tabIndex === 0 ? [index] : []));
    return { root, set, moved, roving, press, stops, prevented: () => prevented };
  }

  it("goes from item to item, round the ends, and tells of each", () => {
    const { set, moved, press, stops } = harness();
    assert.deepEqual(stops(), [0]);
    press("ArrowRight", set[0]);
    press("ArrowDown", set[1]);
    press("ArrowRight", set[2]);
    press("ArrowLeft", set[0]);
    press("Home", set[2]);
    press("End", set[0]);
    assert.deepEqual(moved, [1, 2, 0, 2, 0, 2]);
    assert.deepEqual(stops(), [2]);
    assert.ok(set[2].focused);
  });

  it("leaves every other key, and a key on anything else, alone", () => {
    const { root, set, moved, press, prevented } = harness();
    press("a", set[0]);
    press("ArrowRight", root);
    press("Home", root);
    press("ArrowLeft", set[1], { altKey: true });
    assert.deepEqual([moved, prevented()], [[], 0]);
  });

  it("follows a click, and falls back to the first when the one in use is gone", () => {
    const { root, set, roving, stops } = harness();
    fire(root, "focusin", { target: set[1] });
    assert.deepEqual(stops(), [1]);
    const [gone] = set.splice(1, 1);
    roving.hold(gone);
    assert.deepEqual(stops(), [0]);
  });
});
