/* The slot the views take turns in: how it shares the column, and that neither a tab nor a fold is a second
   opinion on it. */

import assert from "node:assert/strict";
import { beforeEach, describe, it } from "node:test";

import { createViewSlot, share } from "../workbench/js/view_slot.mjs";
import { element, fire, gesture, installDom } from "./dom.mjs";

const COLUMN = { chosen: null, need: 500, chrome: 150, room: 1200 };

describe("the slot's share of the column", () => {
  it("is what the content needs, as long as the console keeps its own", () => {
    assert.equal(share(COLUMN).now, 650);
    for (const need of [5000, Infinity]) assert.equal(share({ ...COLUMN, need }).now, 900);
  });

  it("is where the reader left it, inside the band the splitter states", () => {
    const { min, max } = share(COLUMN);
    assert.deepEqual([min, max], [210, 980]);
    assert.deepEqual([1, 400, 9999].map((chosen) => share({ ...COLUMN, chosen }).now), [min, 400, max]);
  });

  it("holds the header, the strip and some of the view however short the column", () => {
    const { min, max, now } = share({ ...COLUMN, chrome: 260, room: 300 });
    assert.deepEqual([min, max, now], [320, 320, 320]);
  });
});

describe("the slot", () => {
  beforeEach(() => {
    installDom();
    window.innerHeight = 1000;
  });

  function harness({ need = 500 } = {}) {
    const column = element("div");
    const parts = Object.fromEntries(["slot", "header", "strip", "split", "title", "tablist"].map((name) => [name, element("div")]));
    column.append(parts.slot);
    const tall = (node, height) => Object.assign(node.rect, { height });
    tall(column, 1200);
    tall(parts.header, 38);
    tall(parts.strip, 112);
    const opened = [];
    const views = Object.fromEntries(["board", "memory"].map((id) => [
      id, { node: element("div"), name: id, opened: () => opened.push(id) },
    ]));
    const tabs = Object.keys(views).map((id) => Object.assign(element("button"), { dataset: { view: id } }));
    const foldButton = element("button");
    createViewSlot({ ...parts, foldButton, tabs, views, needs: () => need });
    const height = () => parts.slot.style.getPropertyValue("--wb-view");
    const inSight = () => Object.keys(views).filter((id) => !views[id].node.hidden);
    return { ...parts, tabs, foldButton, opened, height, inSight, tall };
  }

  it("keeps its height when another view comes into it", () => {
    const kit = harness();
    assert.equal(kit.height(), "650px");
    fire(kit.tabs[1], "click");
    assert.deepEqual([kit.inSight(), kit.height()], [["memory"], "650px"]);
    assert.deepEqual(kit.opened, ["board", "memory"]);
  });

  it("shows the view an arrow reaches, and leaves Tab one tab to land on", () => {
    const kit = harness();
    const stops = () => kit.tabs.map((tab) => tab.tabIndex);
    assert.deepEqual(stops(), [0, -1]);
    fire(kit.tablist, "keydown", { key: "ArrowRight", target: kit.tabs[0], preventDefault() {} });
    assert.deepEqual([kit.inSight(), stops(), kit.tabs[1].focused], [["memory"], [-1, 0], true]);
  });

  it("shows nothing folded, and the view that was there or was asked for when it opens", () => {
    const kit = harness();
    fire(kit.foldButton, "click");
    assert.deepEqual([kit.inSight(), kit.split.hidden], [[], true]);
    fire(kit.tabs[1], "click");
    assert.deepEqual([kit.inSight(), kit.split.hidden], [["memory"], false]);
    fire(kit.foldButton, "click");
    fire(kit.foldButton, "click");
    assert.deepEqual(kit.inSight(), ["memory"]);
  });

  it("starts folded where the window is too short for both, without making that the reader's choice", () => {
    window.innerHeight = 700;
    assert.deepEqual(harness().inSight(), []);
    window.innerHeight = 1000;
    assert.deepEqual(harness().inSight(), ["board"]);
  });

  it("says where the splitter stands, by keyboard as well, and opens there next time", () => {
    const kit = harness();
    const states = () => ["min", "now", "max"].map((name) => Number(kit.split.getAttribute(`aria-value${name}`)));
    assert.deepEqual(states(), [210, 650, 980]);
    kit.tall(kit.slot, 650);
    kit.slot.clientHeight = 650;
    fire(kit.split, "keydown", gesture({ key: "ArrowUp" }));
    assert.deepEqual(states(), [210, 638, 980]);
    assert.equal(harness().height(), "638px");
  });
});
