/* The page as it ships, run in Node and connected to a bridge that is really there. */

import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

import { fire, gesture, installPage, layoutReads, visible, walk } from "../test/dom.mjs";
import { neverSent, watchFrames } from "./frames.mjs";

const PATIENCE_MS = 10_000;
/* What the live run types at a guest, and its replay finds in the console. */
export const ECHOED = "typed-here";
export const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

export async function openPage(address) {
  const { protocol, host } = new URL(address);
  globalThis.location = { protocol, host, search: "" };
  const complaints = [];
  console.error = (...said) => complaints.push(said.join(" "));
  watchFrames();
  const document = installPage(readFileSync(new URL("../workbench/index.html", import.meta.url), "utf8"));
  await import("../workbench/js/main.mjs");

  const ref = (id) => document.getElementById(id);
  const says = (id) => visible(ref(id));

  /* Wait for what a step should make true. Its name, and what `id` says instead, are what a failure reads. */
  async function until(what, id, test, patience = PATIENCE_MS) {
    for (const end = Date.now() + patience; !test(); await pause(10)) {
      if (Date.now() < end) continue;
      assert.fail(`never: ${what}\n#${id}: ${says(id).slice(0, 400)}\nthe page complained: ${complaints.join("\n") || "no"}`);
    }
  }

  await until("a connection", "conn", () => ref("conn").dataset.tone === "live");
  for (const tab of ref("panel-tabs").children) {
    if (tab.getAttribute("aria-pressed") === "false") fire(tab, "click");
  }

  return {
    ref,
    says,
    until,
    shows: (what, id, pattern, patience) => until(what, id, () => pattern.test(says(id)), patience),
    /* Records are drawn, and so can be stepped over: the strip is as tall as the lanes it has. */
    lanes: () => until("the trace drawn", "tl-note", () => parseInt(ref("tl-canvas").style.minHeight) > 0),
    async press(id) {
      await until(`${id} on offer`, id, () => !ref(id).disabled && !ref(id).hidden);
      fire(ref(id), "click");
    },
    key: (id, name) => fire(ref(id), "keydown", gesture({ key: name })),
    choose(id, value) {
      ref(id).value = value;
      fire(ref(id), "change");
    },
    submit(id, form, value) {
      ref(id).value = value;
      fire(ref(form), "submit", gesture());
    },
    openView(name) {
      const tab = [...document.querySelectorAll(".vtab[data-view]")].find(({ dataset }) => dataset.view === name);
      fire(tab, "click", gesture());
    },
    /* What the page measures of its own layout while `watched` runs. The strip draws to its canvas's size and the
       logs pin their last line, both in the frame that lays the page out anyway. */
    async measures(watched) {
      const own = [ref("tl-canvas"), ref("elog"), ...walk(ref("logs"))];
      layoutReads.length = 0;
      await watched();
      return layoutReads.filter((node) => !own.includes(node)).map((node) => node.id || node.className || node.tagName);
    },
    /* What holds of the page at any time, looked at once at the end. */
    settled() {
      assert.deepEqual(complaints, [], "the page complained");
      assert.deepEqual(neverSent(), [], "the page read what no frame of this run held");
      assert.doesNotMatch(visible(document.body), /undefined|NaN|\[object/u);
    },
  };
}
