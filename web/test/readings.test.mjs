/* What the machine last said: one value a topic, what moved in it, and the clock its instants are on. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { read } from "../workbench/js/cursor.mjs";
import { createReadings } from "../workbench/js/readings.mjs";
import { createWorld } from "../workbench/js/world.mjs";

/* Readings under a manifest, or before one has arrived. */
function readingsOf(observations = null) {
  const world = createWorld();
  world.adopt({ observations });
  return createReadings(world);
}

const said = (topic, values, { ts, changed, src = "S" } = {}) =>
  ({ kind: "snapshot", topic, ts: 7e9, src, data: { values, ts, changed } });

describe("the newest values", () => {
  it("keeps a snapshot, what moved in it and where it came from, and names the topic", () => {
    const readings = readingsOf();
    assert.deepEqual(readings.apply(said("a.b", [4, 5], { ts: 90, changed: { 1: true }, src: "H" })), ["a.b"]);
    assert.deepEqual(readings.at("a.b").rows().map(({ shown, moved }) => [shown, moved]), [[4, false], [5, true]]);
    assert.deepEqual(readings.sample("a.b"), { ts: 7e9, src: "H", at: 90 });
  });

  it("takes nothing but a whole value", () => {
    const readings = readingsOf();
    assert.deepEqual(readings.apply({ ...said("a.b", 1), kind: "delta" }), []);
    assert.deepEqual(readings.apply({ kind: "snapshot", topic: "a.b", data: {} }), []);
    assert.deepEqual(readings.apply({ kind: "snapshot", topic: "a.b" }), []);
    assert.equal(readings.at("a.b").shown, undefined);
    assert.equal(readings.sample("a.b"), undefined);
  });

  it("holds what moved until a stop says otherwise or the machine resumes", () => {
    const readings = readingsOf();
    readings.apply(said("a.b", 1, { changed: true }));
    readings.apply(said("a.b", 2)); /* a poll measures no pair of stops */
    assert.equal(readings.at("a.b").moved, true);
    assert.deepEqual(readings.clearMoved(), ["a.b"]);
    assert.equal(readings.at("a.b").moved, false);
    assert.equal(readings.at("a.b").shown, 2);
    assert.deepEqual(readings.clearMoved(), []);
  });

  it("forgets what the run had not read yet, and names only what it had held", () => {
    const readings = readingsOf();
    readings.apply(said("a.b", 1, { ts: 90, changed: true }));
    readings.apply(said("a.c", 2, { ts: 50 }));
    assert.deepEqual(readings.forget(["a.b", "never.said"]), ["a.b"]);
    assert.equal(readings.at("a.b").shown, undefined);
    assert.equal(readings.at("a.b").moved, false);
    assert.equal(readings.now(), 50, "the present is no later than what is still held");
  });

  it("names what counts from now once now has moved, though it said nothing", () => {
    const readings = readingsOf({ "a.since": { stamps: [""] }, "a.count": {} });
    readings.apply(said("a.since", 40, { ts: 90 }));
    readings.apply(said("a.count", 1, { ts: 90 }));
    assert.deepEqual(readings.aged(), ["a.since"]);
    assert.deepEqual(readings.aged(), [], "nothing is older than when it was last asked");
    readings.apply(said("a.count", 2, { ts: 95 }));
    assert.deepEqual(readings.aged(), ["a.since"]);
  });

  it("says how long ago an instant was once it knows the present and the clock, and never less than nothing", () => {
    const readings = readingsOf();
    assert.equal(readings.since(10), null);
    readings.apply(said("a.b", 1, { ts: 90 }));
    assert.equal(readings.since(10), null);
    readings.setClock(1e6);
    assert.equal(readings.since(10), 80);
    assert.equal(readings.since(95), 0, "the instants readings are taken at are floors");
  });

  it("starts the next run with nothing of the last, its clock included", () => {
    const readings = readingsOf();
    readings.apply(said("a.b", 1, { ts: 90, changed: true }));
    readings.setClock(1e6);
    readings.newRun();
    assert.equal(readings.at("a.b").shown, undefined);
    assert.equal(readings.now(), null);
    assert.equal(readings.hz(), 0);
    assert.deepEqual(readings.setClock(1e6), [], "nothing is held to draw again");
    assert.equal(readings.hz(), 1e6);
  });
});

describe("the clock they are on", () => {
  const WORDS = { due: { stamps: [""] }, slice: { durations: ["len"] }, plain: {} };

  it("names every topic to be drawn again, once, when the rate arrives", () => {
    const readings = readingsOf(WORDS);
    readings.apply(said("due", 1));
    readings.apply(said("plain", 2));
    assert.equal(readings.micros(5), null);
    assert.deepEqual(readings.setClock(undefined), []);
    assert.deepEqual(readings.setClock(1e6), ["due", "plain"]);
    assert.deepEqual(readings.setClock(1e6), []);
    assert.equal(readings.micros(5), 5);
  });

  it("reads a stamp against the newest instant held, or the one it is given", () => {
    const readings = readingsOf(WORDS);
    readings.setClock(1e6);
    readings.apply(said("due", 4_998_000, { ts: 4_000_000 }));
    readings.apply(said("plain", 1, { ts: 5_000_000 }));
    assert.equal(read(readings.at("due")), "2.0ms 전");
    assert.equal(readings.at("due").title, "4998000틱");
    assert.equal(read(readings.at("due", 4_997_000)), "+1.0ms");
  });

  it("reads a duration as its length, and any other number as itself", () => {
    const readings = readingsOf(WORDS);
    readings.setClock(1e6);
    readings.apply(said("slice", { len: 10_000, n: 3 }));
    assert.equal(read(readings.at("slice").get("len")), "10.0ms");
    assert.equal(read(readings.at("slice").get("n")), "3");
  });

  it("leaves ticks as ticks until the rate is known, and a stamp of zero for good", () => {
    const readings = readingsOf(WORDS);
    readings.apply(said("due", 5_000, { ts: 9_000 }));
    assert.equal(read(readings.at("due")), "5000");
    readings.setClock(1e6);
    readings.apply(said("due", 0, { ts: 9_000 }));
    assert.equal(read(readings.at("due")), "0");
  });
});
