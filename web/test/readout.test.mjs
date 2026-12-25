/* The line beside the strip, and its offer to stop at the mark it names. */

import assert from "node:assert/strict";
import { beforeEach, describe, it } from "node:test";

import { createReadout } from "../workbench/js/readout.mjs";
import { element, fire, installDom } from "./dom.mjs";
import { fed } from "./fed.mjs";

const mark = (id, stop, rest = {}) => ({ record: { id, stop, cpu: 0, ts: 10, ...rest }, dt: null });

describe("readout", () => {
  let asked, held, picked, readings, stopButton, stopped, readout;
  beforeEach(() => {
    installDom();
    asked = [];
    held = element("span");
    picked = element("span");
    stopButton = element("button");
    stopped = [];
    ({ view: readout, readings } = fed(({ readings: read }) => createReadout({
      held, picked, stopButton, readings: read,
      request: (question) => asked.push(question),
      onStop: (event) => stopped.push(event),
    })));
  });

  it("offers to stop at a mark the firmware can break on, where the bridge would run to it", () => {
    readout.record(mark("bind", true));
    assert.equal(stopButton.hidden, false);
    for (const [can, pending] of [[["seek"], null], [["abort"], null], [["advance"], "advance"]]) {
      readout.setState({ can, pending });
      fire(stopButton, "click");
      assert.deepEqual(stopped, [], `can=${can} pending=${pending}`);
    }
    readout.setState({ can: ["advance"], pending: null });
    fire(stopButton, "click");
    assert.deepEqual(stopped, ["bind"]);
  });

  it("keeps the whole line in its tip, where a narrow window cuts it", () => {
    for (const budget of [null, { capacity: 8192, worst_gap_ms: 120, gaps: { 100: 3 } }]) {
      readout.summary({ span: { n: 40 }, budget });
      assert.ok(held.title.startsWith(held.textContent), held.title);
    }
  });

  it("offers nothing at a mark with no symbol to break on", () => {
    readout.setState({ can: ["advance"], pending: null });
    readout.record(mark("drain", false));
    assert.equal(stopButton.hidden, true);
  });

  it("says what the picked record holds once the bridge has decoded it", () => {
    const records = [
      { event: "trap", cpu: 1, ts: 10, ec: 1 },
      { event: "late", cpu: 0, ts: 10, ticks: 5, timer: "g_slice[1]" },
      { event: "trap", cpu: 0, ts: 10, ec: "DataAbortLowerEl", far: "0xffff800012345678", prev: null },
    ];
    readout.record(mark("trap", true));
    const line = picked.textContent;
    assert.deepEqual(asked, [{ from: 10, to: 10 }]);
    readout.answer({ records }, asked[0]);
    assert.equal(picked.textContent, `${line} · ec=DataAbortLowerEl far=0xffff800012345678 prev=—`);

    readings.setClock(1e6);
    readout.record(mark("late", false));
    readout.answer({ records }, asked[1]);
    assert.match(picked.textContent, /ticks=5us timer=g_slice\[1\]$/u);
  });

  it("leaves the line as it is where the bridge would not say what the record holds", () => {
    readout.record(mark("trap", true));
    const line = picked.textContent;
    readout.refused(asked[0]);
    readout.answer({ records: [{ event: "trap", cpu: 0, ts: 10, ec: 1 }] }, asked[0]);
    assert.equal(picked.textContent, line);
  });

  it("drops an answer about a mark no longer on the line", () => {
    const records = [{ event: "bind", cpu: 0, ts: 10, vm: 1 }];
    readout.record(mark("bind", true));
    readout.record(mark("bind", true, { cpu: 1 }));
    const line = picked.textContent;
    readout.answer({ records }, asked[0], {});
    assert.equal(picked.textContent, line, "the last mark's answer");

    for (const leave of [() => readout.say("tour"), () => readout.clear(), () => readout.newRun()]) {
      readout.record(mark("bind", true));
      leave();
      const said = picked.textContent;
      readout.answer({ records }, asked.at(-1), {});
      assert.equal(picked.textContent, said);
    }
  });
});
