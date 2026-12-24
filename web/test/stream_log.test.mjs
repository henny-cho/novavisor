/* The stream log: a scroll pin that belongs to the frame that lays the
   batch out, following that is the reader's to give up and take back,
   and rows grouped so a full log costs what is on screen. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { StreamLog } from "../workbench/js/primitives/stream_log.mjs";
import { element, findAll, fire, installDom, resized } from "./dom.mjs";

/* A scroller with room to scroll, and frames the test releases itself
   rather than the fake DOM's synchronous ones. The bottom is
   scrollHeight − clientHeight, as the fake DOM clamps it. */
function harness() {
  installDom();
  const frames = [];
  globalThis.requestAnimationFrame = (frame) => {
    frames.push(frame);
    return frames.length;
  };
  const container = element("div");
  container.scrollHeight = 500;
  container.clientHeight = 100;
  container.scrollTop = 400;
  const log = new StreamLog({ container });
  const batch = (ts, grown) => {
    container.scrollHeight = grown;
    log.append(element("div"), ts);
    log.settle();
  };
  const frame = () => frames.shift()();
  /* Every frame asked for, so that a later pin is nobody's but the one under test. */
  const rest = () => {
    while (frames.length) frame();
  };
  /* The reader scrolls, and the browser tells the log so. */
  const scrollTo = (top) => {
    container.scrollTop = top;
    fire(container, "scroll");
  };
  return { log, container, frames, batch, frame, rest, scrollTo };
}

describe("stream log pin", () => {
  it("pins in the frame, once for any number of batches before it", () => {
    const { container, frames, batch, frame } = harness();
    batch(1, 600);
    batch(2, 700);

    /* Reading the scroll height here would force the layout the batch
       left pending; nothing has moved until the frame. */
    assert.equal(container.scrollTop, 400);
    assert.equal(frames.length, 1);
    /* The rows now in view take their rendered heights, and the bottom
       moves once more. */
    frame();
    assert.equal(container.scrollTop, 600);
    container.scrollHeight = 740;
    resized(container.lastElementChild);
    frame();
    assert.equal(container.scrollTop, 640);
    assert.equal(frames.length, 0);
  });

  it("follows the bottom a moved cut leaves", () => {
    const { log, container, frame, rest, batch } = harness();
    batch(1, 600);
    rest();
    log.cutTo(0, (row, past) => {
      row.hidden = past;
    });
    container.scrollHeight = 900;
    log.settle();
    frame();
    assert.equal(container.scrollTop, 800);
  });

  it("asks for a frame again once the last one has run", () => {
    const { container, frames, batch, frame } = harness();
    batch(1, 600);
    frame();
    batch(2, 900);
    assert.equal(frames.length, 1);
    frame();
    assert.equal(container.scrollTop, 800);
  });

  it("is not fooled by its own pin arriving as a late scroll event", () => {
    const { container, batch, frame } = harness();
    batch(1, 600);
    frame(); /* pinned at 500 */
    /* The next batch lands before the browser reports the pin's scroll;
       the report finds the height already grown. Judged against the
       bottom, that is a reader who scrolled away — and the log would
       stop following for good. */
    batch(2, 800);
    fire(container, "scroll");
    frame();
    assert.equal(container.scrollTop, 700);
  });

  it("leaves a reader who scrolled up where they are", () => {
    const { container, batch, frame, scrollTo } = harness();
    batch(1, 600);
    frame();
    scrollTo(100);

    batch(2, 900);
    frame();
    assert.equal(container.scrollTop, 100);
  });

  it("keeps following when the pane grows and the browser clamps the position", () => {
    const { container, batch, frame } = harness();
    batch(1, 600);
    frame(); /* pinned at 500 */
    /* A taller pane: the bottom moves up to 400, where the browser clamps
       the position and reports a scroll nobody made. Judged against the
       last pin alone that is a reader who scrolled up — one who could
       never come back, the new bottom being above it. */
    container.clientHeight = 200;
    assert.equal(container.scrollTop, 400);

    batch(2, 800);
    frame();
    assert.equal(container.scrollTop, 600);
  });

  it("keeps following when rows land before the browser reports the move", () => {
    const { container, batch, rest } = harness();
    batch(1, 600);
    rest(); /* pinned at 500 */

    /* The clamp's scroll event waits for the next frame, and more rows are in by then: the position is
       neither where the log left it nor the bottom any more. Either report may come first. */
    for (const reports of [["scroll", "size"], ["size", "scroll"]]) {
      const listening = container.handlers.get("scroll");
      container.handlers.set("scroll", []);
      container.clientHeight += 100;
      container.scrollHeight += 40;
      container.handlers.set("scroll", listening);
      for (const report of reports) {
        if (report === "size") resized(container);
        else fire(container, "scroll");
      }
      rest();
      assert.equal(container.scrollTop, container.scrollHeight - container.clientHeight, reports.join());
    }
  });

  it("stays at the bottom of a pane that shrinks, which scrolls nothing", () => {
    const { container, batch, rest } = harness();
    batch(1, 600);
    rest();
    container.clientHeight = 40;
    resized(container);
    rest();
    assert.equal(container.scrollTop, 560);
  });

  it("leaves a reader who scrolled up alone when the pane changes size", () => {
    const { container, batch, rest, scrollTo } = harness();
    batch(1, 600);
    rest();
    scrollTo(100);
    container.clientHeight = 200;
    resized(container);
    rest();
    assert.equal(container.scrollTop, 100);
  });

  it("does not drag a reader reading forward past what they have not seen", () => {
    const { container, batch, frame, scrollTo } = harness();
    batch(1, 600);
    frame(); /* pinned at 500 */
    scrollTo(100);
    batch(2, 2000);
    frame();
    /* Below where the log last put them, above the bottom: still reading. */
    scrollTo(700);

    batch(3, 2400);
    frame();
    assert.equal(container.scrollTop, 700);
  });

  it("follows again once the reader reaches the bottom", () => {
    const { container, batch, frame, scrollTo } = harness();
    batch(1, 600);
    frame();
    scrollTo(100);
    batch(2, 900);
    frame();
    scrollTo(800); /* the bottom of 900 in a pane of 100 */

    batch(3, 1200);
    frame();
    assert.equal(container.scrollTop, 1100);
  });

  it("keeps following when rows are hidden and others land before the browser reports the move", () => {
    const { container, batch, rest } = harness();
    batch(1, 900);
    rest(); /* pinned at 800 */
    const listening = container.handlers.get("scroll");
    container.handlers.set("scroll", []);
    container.scrollHeight = 500; /* less to scroll: the position is clamped to 400 */
    container.handlers.set("scroll", listening);
    resized(container.lastElementChild);

    batch(2, 620);
    fire(container, "scroll");
    rest();
    assert.equal(container.scrollTop, 520);
  });

  it("hears a reader who jumps twice to the same place, with a height changed in between", () => {
    const { container, batch, rest, scrollTo } = harness();
    batch(1, 600);
    rest();
    scrollTo(0);
    resized(container.lastElementChild);
    scrollTo(500);
    scrollTo(0);

    batch(2, 900);
    rest();
    assert.equal(container.scrollTop, 0);
  });

  it("leaves a hidden pane alone, however its box is told of", () => {
    const { log, container, frames, batch, rest } = harness();
    batch(1, 600);
    rest();
    container.hidden = true;
    resized(container);
    batch(2, 900);
    assert.equal(frames.length, 0);
    container.hidden = false;
    log.pin();
    rest();
    assert.equal(container.scrollTop, 800);
  });

  it("follows again when the reader comes back to the very place the log had left", () => {
    const { container, batch, rest, scrollTo } = harness();
    batch(1, 600);
    rest();
    scrollTo(100);
    scrollTo(500); /* where the last pin was, and still the bottom */

    batch(2, 900);
    rest();
    assert.equal(container.scrollTop, 800);
  });
});

/* Rows are grouped so the browser can skip most of a full log. What the
   group declares about itself is the whole of what a skipped one is. */
describe("stream log chunks", () => {
  function filled(count, { lineCap = 1000, from = 0 } = {}) {
    installDom();
    const container = element("div");
    const log = new StreamLog({ container, lineCap });
    for (let n = from; n < from + count; n += 1) {
      const row = element("div");
      row.textContent = `line ${n}`;
      log.append(row, (n + 1) * 1000);
    }
    return { log, container, chunks: () => findAll(container, "chunk") };
  }
  const rowsDeclared = (chunk) => Number(chunk.style.getPropertyValue("--rows"));

  it("drops a whole group to stay under the cap", () => {
    const { log, container, chunks } = filled(620, { lineCap: 500 });
    log.settle();

    /* Two groups went whole, so the cap is an upper bound reached in
       steps of a group rather than an exact count. Taking rows one at a
       time moved the head of a bottom-pinned scroller on every one. */
    const rows = [...log.rows()];
    assert.equal(rows.length, 420);
    assert.ok(rows.length <= 500);
    assert.equal(rows[0].textContent, "line 200");
    assert.deepEqual(chunks().map(rowsDeclared), [100, 100, 100, 100, 20]);
    assert.equal(container.children.length, 5);
  });

  it("watches the height of the groups it holds and of no other", () => {
    const { log, container, chunks } = filled(200);
    const [oldest, newest] = chunks();
    assert.deepEqual([oldest, newest].map(({ observers }) => observers.length), [1, 1]);
    log.lineCap = 150;
    log.append(element("div"), 1);
    assert.equal(oldest.parentNode, null);
    assert.deepEqual([oldest, newest].map(({ observers }) => observers.length), [0, 1]);
    log.clear();
    assert.equal(newest.observers.length, 0);
    assert.equal(container.observers.length, 1);
  });

  it("never drops the group rows are arriving in", () => {
    /* A cap below one group: the log holds more than it asked for until
       a second group opens, and the arriving one is never the one that
       goes — a batch smaller than a group would have nowhere to land. */
    const { log, chunks } = filled(60, { lineCap: 50 });
    assert.equal([...log.rows()].length, 60);
    assert.equal(chunks().length, 1);
  });

  it("walks rows in order across the boundary, both ways", () => {
    const { log } = filled(250);
    const seen = [];
    /* The cut walks row to row; the grouping must be invisible to it.
       The first cut has no boundary to start from, so it is one full
       pass — over every row, in order, across every group. */
    log.cutTo(120_500, (row, past) => {
      row.hidden = past;
      seen.push(row.textContent);
    });
    assert.equal(seen.length, 250);
    assert.deepEqual([seen[0], seen.at(-1)], ["line 0", "line 249"]);

    /* And the next is the boundary walk: the rows that changed side. */
    seen.length = 0;
    log.cutTo(null, (row, past) => {
      row.hidden = past;
      seen.push(row.textContent);
    });
    assert.equal(seen.length, 130); // rows 120..249, the ones past the cut
    assert.deepEqual([seen[0], seen.at(-1)], ["line 120", "line 249"]);
    assert.equal([...log.rows()].every((row) => !row.hidden), true);
  });

  it("declares the rows a group still shows, and hides a group showing none", () => {
    const { log, chunks } = filled(300);
    log.settle();
    assert.deepEqual(chunks().map(rowsDeclared), [100, 100, 100]);

    /* A cursor moved into the past: two whole groups are future. A group
       that only declared a height would leave it as empty space. */
    log.cutTo(100_000, (row, past) => {
      row.hidden = past;
    });
    assert.deepEqual(chunks().map(rowsDeclared), [100, 0, 0]);
    assert.deepEqual(chunks().map((chunk) => chunk.hidden), [false, true, true]);

    log.cutTo(null, (row, past) => {
      row.hidden = past;
    });
    assert.deepEqual(chunks().map(rowsDeclared), [100, 100, 100]);
    assert.deepEqual(chunks().map((chunk) => chunk.hidden), [false, false, false]);
  });

  it("brings a group back when a row arrives in one that shows nothing", () => {
    const { log, chunks } = filled(150);
    log.settle();
    /* The cursor at the very start: every row is future, every group is
       nothing to show. */
    log.cutTo(0, (row, past) => {
      row.hidden = past;
    });
    assert.deepEqual(chunks().map((chunk) => chunk.hidden), [true, true]);

    /* A remark this session makes: on no run clock, so no cut hides it.
       Landing in a group that is display:none would make it invisible —
       and nothing would say so until some later batch settled. */
    const notice = element("div");
    notice.hidden = log.append(notice, undefined);
    assert.equal(notice.hidden, false);
    assert.equal(notice.parentNode.hidden, false);
  });

  it("declares what its groups hold even where nobody is looking", () => {
    const { log, container, chunks } = filled(150);
    /* A console tab that is not the active one: the count it declares is
       owed all the same, or showing it would scroll into the space its
       stale estimate claims. Only the scroll waits for the pane. */
    container.hidden = true;
    log.settle();
    assert.deepEqual(chunks().map(rowsDeclared), [100, 50]);
    assert.equal(container.scrollTop, 0);
  });

  it("takes the count again when the caller hides rows by a rule of its own", () => {
    const { log, chunks } = filled(200);
    log.settle();

    /* A badge filter, which the stream knows nothing about. */
    for (const row of log.rows()) row.hidden = row.textContent.endsWith("7");
    log.restyled();
    assert.deepEqual(chunks().map(rowsDeclared), [90, 90]);

    for (const row of log.rows()) row.hidden = true;
    log.restyled();
    assert.deepEqual(chunks().map((chunk) => chunk.hidden), [true, true]);
  });
});
