/* What a run is made of: which parts a topology changed, and the two rules every view asks it for. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { createWorld } from "../workbench/js/world.mjs";

const EDGE = { id: "trap", grade: "poll" };
const TOPOLOGY = {
  demo: "12_zephyr",
  guests: [{ slot: 0, name: "vm0", vcpus: 1 }, { slot: 1, name: "zephyr", vcpus: 2 }],
  board: { max_guests: 2, edges: [EDGE] },
  observations: { "sched.run": { rate: 20 } },
};
const adopted = () => {
  const world = createWorld();
  world.adopt(TOPOLOGY);
  return world;
};

describe("what a topology changed", () => {
  it("is every part for the first of a session, said or not", () => {
    const world = createWorld();
    const first = world.adopt(TOPOLOGY);
    for (const part of ["demo", "guests", "command", "memory"]) assert.ok(first.has(part), part);
    assert.deepEqual([...world.adopt(structuredClone(TOPOLOGY))], [], "a restated topology changes nothing");

    world.clear();
    assert.deepEqual(world.adopt(TOPOLOGY), first);
  });

  it("is the part that differs, however deep, and the views read the new one", () => {
    const world = adopted();
    const regraded = { ...TOPOLOGY, board: { ...TOPOLOGY.board, edges: [{ ...EDGE, grade: "direct" }] } };
    assert.deepEqual([...world.adopt(regraded)], ["board"]);
    assert.equal(world.board().edges[0].grade, "direct");
    assert.deepEqual([...world.adopt({ ...regraded, guests: undefined })], ["guests"]);
    assert.deepEqual(world.guests(), []);
  });
});

describe("what a view asks the world", () => {
  it("gives a guest no name where the manifest only repeats its slot", () => {
    assert.deepEqual(adopted().guests().map(({ name }) => name), ["", "zephyr"]);
  });

  it("hosts the slots the board has, and none before there is a board", () => {
    assert.deepEqual([0, 1, 2, -1, null].map(adopted().hosts), [true, true, false, false, false]);
    assert.equal(createWorld().hosts(0), false);
  });

  it("answers for the entries a run has of what an array is indexed by, and for no other array", () => {
    const world = adopted();
    world.adopt({
      ...TOPOLOGY,
      board: { cpus: 2, max_guests: 4, vcpu_stride: 2 },
      observations: { core: { index: "Cpu" }, vm: { index: "Vm" }, slot: { index: "VcpuSlot" }, stream: {} },
    });
    const names = (topic) => world.entriesOf(topic).map(({ at, name }) => `${at} ${name}`);
    assert.deepEqual(names("core"), ["0 cpu0", "1 cpu1"]);
    assert.deepEqual(names("vm"), ["0 vm0", "1 vm1"]);
    assert.deepEqual(names("slot"), ["0 vm0.s0", "2 vm1.s2", "3 vm1.s3"]);
    assert.equal(world.entriesOf("stream"), null);
  });

  it("names an undeclared topic once per manifest, and none before one has arrived", (t) => {
    const said = t.mock.method(console, "error", () => {}).mock;
    const world = createWorld();
    world.expectTopics(["sched.gone"]);
    assert.equal(said.callCount(), 0);
    world.adopt(TOPOLOGY);
    for (let round = 0; round < 2; round += 1) world.expectTopics(["sched.run", "sched.gone"]);
    assert.equal(said.callCount(), 1);
    world.adopt({ ...TOPOLOGY, observations: { "sched.run": { rate: 10 } } });
    world.expectTopics(["sched.gone"]);
    assert.equal(said.callCount(), 2);
  });
});
