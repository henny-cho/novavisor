/* The line beside the strip, and its offer to stop at the mark it names. */

import assert from "node:assert/strict";
import { beforeEach, describe, it } from "node:test";

import { createReadout } from "../workbench/js/readout.mjs";
import { element, fire, installDom } from "./dom.mjs";

const mark = (id, stop) => ({ record: { id, stop, cpu: 0, a: 0, b: 0, c: 0, fields: [] }, dt: null });

describe("readout", () => {
  let stopButton, stopped, readout;
  beforeEach(() => {
    installDom();
    stopButton = element("button");
    stopped = [];
    readout = createReadout({
      held: element("span"), picked: element("span"), stopButton, onStop: (event) => stopped.push(event),
    });
  });

  it("offers to stop at a mark the firmware can break on, where the bridge would run to it", () => {
    readout.record(mark("bind", true), {});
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

  it("offers nothing at a mark with no symbol to break on", () => {
    readout.setState({ can: ["advance"], pending: null });
    readout.record(mark("drain", false), {});
    assert.equal(stopButton.hidden, true);
  });
});
