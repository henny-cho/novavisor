/* The board against the manifest it draws from: a topic it names that
   the manifest does not declare reads exactly like one declared without
   a rate, so the badge looks ordinary over a surface that will never
   fill. The board says so and keeps drawing. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { createBoard } from "../workbench/js/board.mjs";
import { element, findAll, fire, installDom, walk } from "./dom.mjs";
import { fed } from "./fed.mjs";

const BOARD = {
  name: "qemu-virt", cpus: 2, cpu: "cortex-a57", vcpu_stride: 4, max_guests: 4,
  blocks: [
    { id: "gicd", label: "GICD", layer: "ic", base: 0x8000000, size: 0x10000 },
    { id: "smmu", label: "SMMU", layer: "ic", sid_bits: 16, intids: [106] },
    { id: "uart0", label: "UART0", layer: "dev", base: 0x9000000, size: 0x1000, intid: 33 },
  ],
  edges: [],
  regions: { pa: [], ipa: [] },
};

function harness(observations, edges = [], regions = BOARD.regions) {
  installDom();
  const said = [];
  const focus = [];
  const tours = [];
  const bands = element("div");
  const spoke = console.error;
  console.error = (...parts) => said.push(parts.join(" "));
  try {
    const { view: board, ...bridge } = fed((held) => createBoard({
      ...held,
      view: element("div"),
      board: element("div"),
      bands,
      wires: element("div"),
      onFocus: (badges) => focus.push(badges),
      onTour: (edge) => tours.push(edge),
      onResize: () => {},
    }));
    bridge.shapes({ board: { ...BOARD, edges, regions }, observations, guests: [{ slot: 0, name: "linux", vcpus: 2 }] });
    board.settle();
    return { board, bands, said, focus, tours, ...bridge };
  } finally {
    console.error = spoke;
  }
}

describe("board vocabulary", () => {
  const nameOf = (line) => line.match(/asks about (\S+),/u)[1];

  it("names every topic it holds, not only the ones a first paint reads", () => {
    const { said } = harness({});
    for (const line of said) {
      assert.match(line, /^the screen asks about \S+, which the manifest does not declare$/u);
    }
    /* The sections these belong to draw nothing until their own reading
       arrives, so a check that waited for a paint would never reach
       them — and a topic renamed out from under one of them would show
       as a surface that merely has no evidence yet. */
    const named = said.map(nameOf);
    for (const topic of ["ivc.page", "dev.dma", "vgic.lr", "timer.queue"]) {
      assert.ok(named.includes(topic), `${topic} went unnamed`);
    }
  });

  it("says it once for a name, however often it is asked", () => {
    const named = harness({}).said.map(nameOf);
    assert.deepEqual([...new Set(named)], named);
  });

  it("names the topic a path is sampled by, and nothing for a path that has none", () => {
    const path = { from: "band:el1", to: "band:el2", layer: "el2", badges: [] };
    const named = harness({}, [
      { ...path, id: "mail", grade: "poll", topic: "novel.mail" },
      { ...path, id: "trap", grade: "console", topic: "" },
    ]).said.map(nameOf);
    assert.ok(named.includes("novel.mail"));
  });

  it("says nothing about the topics the manifest declares", () => {
    /* Built from what the board itself named: writing the list out here
       would be the painters' table kept in two places. */
    const declared = Object.fromEntries(
      harness({}).said.map(nameOf).map((topic) => [topic, { rate: 20, asserted: false }]),
    );
    assert.deepEqual(harness(declared).said, []);
  });
});

describe("board by key", () => {
  it("picks the block an arrow reached as a click on it would, and lets it go the same way", () => {
    const { bands, focus } = harness({}, [
      { id: "trap", from: "vm0", to: "trap", layer: "el2", grade: "console", topic: "", badges: ["TRAP"] },
    ]);
    const blocks = walk(bands).filter((node) => node.dataset.anchor && !node.classes.has("band"));
    const named = (id) => blocks.find((node) => node.dataset.anchor === id);
    const press = (key, target) => fire(bands, "keydown", { key, target, preventDefault() {} });
    const stop = () => blocks.filter((node) => node.tabIndex === 0).map((node) => node.dataset.anchor);
    assert.equal(stop().length, 1, "the board is more than one press of Tab");

    press("Home", blocks[0]);
    while (stop()[0] !== "vm0") press("ArrowRight", named(stop()[0]));
    assert.deepEqual(focus, [], "an arrow picked what it only passed");
    press("Enter", named("vm0"));
    assert.deepEqual(focus.at(-1), ["TRAP"]);
    assert.ok(named("vm0").classes.has("on"));
    press(" ", named("vm0"));
    assert.equal(focus.at(-1), null);
  });
});

describe("a path by key", () => {
  it("is reached after the blocks, and Enter on it walks what went down it", () => {
    const { bands, focus, tours } = harness({}, [
      { id: "trap", from: "vm0", to: "trap", layer: "el2", grade: "console", topic: "", badges: ["TRAP"] },
    ]);
    const hit = walk(bands).find((node) => node.dataset.edge === "trap");
    assert.equal(hit.tabIndex, -1, "a path no key had reached yet could not be landed on by a click");
    const first = walk(bands).find((node) => node.tabIndex === 0);
    fire(bands, "keydown", { key: "End", target: first, preventDefault() {} });
    assert.equal(hit.tabIndex, 0);
    fire(bands, "keydown", { key: "Enter", target: hit, preventDefault() {} });
    assert.deepEqual([tours, focus.at(-1)], [["trap"], ["TRAP"]]);
  });
});

describe("a picked block", () => {
  it("keeps the block it lies in lit, and leaves the log whole where no path says what explains it", () => {
    const { bands, focus } = harness({}, [
      { id: "trap", from: "vm0", to: "trap", layer: "el2", grade: "console", topic: "", badges: ["TRAP"] },
    ]);
    const named = (id) => walk(bands).find((node) => node.dataset.anchor === id);
    fire(bands, "click", { target: named("vcpu0") });
    assert.deepEqual(["vcpu0", "vm0", "trap"].map((id) => named(id).classes.has("dim")), [false, false, true]);
    assert.equal(focus.at(-1), null);
  });

  it("keeps lit what lies in it, however deep", () => {
    const { bands } = harness({}, [], { pa: [{ base: 0, size: 4096, kind: "el2", name: "EL2" }], ipa: [] });
    const named = (id) => walk(bands).find((node) => node.dataset.anchor === id);
    fire(bands, "click", { target: named("mem") });
    assert.deepEqual(["mem", "pa:el2", "trap"].map((id) => named(id).classes.has("dim")), [false, false, true]);
  });
});

/* Each core's holder, and the run state it holds it in: null where the block says none. */
const holders = (bands) => findAll(bands, "holder").map(({ children: [home, state] }) => [
  home.textContent, state.hidden ? null : state.textContent,
]);

/* What the bridge says, in the board's words. Two cores, one guest with a vCPU for each. */
describe("board readings", () => {
  const shown = (values) => {
    const kit = harness({ "sched.slice": { rate: 10, durations: [""] }, "sched.run": { rate: 20, stamps: ["blocked_at"] } });
    kit.clock(1e6);
    for (const [topic, value] of Object.entries(values)) {
      kit.says({ kind: "snapshot", topic, ts: 1, src: "S", data: { values: value } });
    }
    kit.board.settle();
    return kit;
  };

  it("says a core's vCPU waits while it does, though it keeps the core, and not since when before the present is known", () => {
    const states = (run) => {
      const { bands } = shown({ "vgic.resident": [0, 1], "smp.online": [true, true], "sched.run": run });
      return holders(bands).map(([, state]) => state);
    };
    assert.deepEqual(states([{ state: "Blocked", blocked_at: 1000 }, { state: "Running" }]), ["Blocked", "Running"]);
  });

  it("says when a core's timer fires as a time, with the ticks behind it", () => {
    const kit = harness({ "timer.programmed": { rate: 10, stamps: [""] } });
    kit.clock(1e6);
    kit.says({ kind: "snapshot", topic: "timer.programmed", ts: 1, src: "S", data: { ts: 5000, values: [5441, null] } });
    kit.board.settle();
    const cores = walk(kit.bands).filter((node) => node.textContent.startsWith("online · CNTHP"));
    assert.deepEqual(cores.map((node) => node.textContent), ["online · CNTHP 441us 뒤", "online · CNTHP —"]);
    assert.deepEqual(cores.map((node) => node.title), ["5441틱", ""]);
  });

  it("lights a vCPU's lamp by its state alone, on its row and on the core it holds", () => {
    const lamps = (run) => {
      const kit = shown({ "vgic.resident": [0, null], "sched.run": run });
      kit.says({ kind: "snapshot", topic: "timer.queue", ts: 2, src: "S", data: { ts: 5400, values: [] } });
      kit.settles();
      return findAll(kit.bands, "run").filter((node) => !node.hidden).map((node) => [node.textContent, node.dataset.run]);
    };
    assert.deepEqual(lamps([{ state: "Running" }, { state: "Ready" }]), [["Running", "Running"], ["Ready", "Ready"], ["Running", "Running"]]);
    const waits = ["Blocked 4.4ms", "Blocked"];
    assert.deepEqual(lamps([{ state: "Blocked", blocked_at: 1000 }, { state: "Off" }]), [waits, ["Off", "Off"], waits]);
  });

  it("says a core that holds no vCPU holds none, and nothing of a run state", () => {
    const { bands } = shown({ "vgic.resident": [1, null], "sched.run": [{ state: "Ready" }, { state: "Running" }] });
    assert.deepEqual(holders(bands), [["vm0.s1", "Running"], ["비어 있음", null]]);
    assert.deepEqual(holders(shown({}).bands), [["—", null], ["—", null]], "called a core empty that nothing was read of");
  });

  it("lets a wait grow while nothing about it is said", () => {
    const kit = shown({ "vgic.resident": [0, null], "sched.run": [{ state: "Blocked", blocked_at: 1000 }, { state: "Ready", blocked_at: 9 }] });
    const at = (ts) => {
      kit.says({ kind: "snapshot", topic: "timer.queue", ts: 2, src: "S", data: { ts, values: [] } });
      kit.settles();
      return kit.bands.textContent.match(/Blocked [\d.]+m?s/gu); /* on the core it keeps, and on its own row */
    };
    assert.deepEqual(at(5400), ["Blocked 4.4ms", "Blocked 4.4ms"]);
    assert.deepEqual(at(3_201_000), ["Blocked 3.2s", "Blocked 3.2s"]);
    assert.doesNotMatch(kit.bands.textContent, /Ready \d/u);

    /* The instants are floors: one that has only just stopped can lie ahead of them. */
    kit.says({ kind: "snapshot", topic: "sched.run", ts: 3, src: "S", data: { ts: 3_201_500, values: [{ state: "Blocked", blocked_at: 3_201_600 }] } });
    kit.settles();
    assert.equal(holders(kit.bands)[0][1], "Blocked 0us");
  });

  it("names the core a vCPU is pinned to, core 0 like any other, and none for a slot without one", () => {
    const { bands } = shown({ "vgic.resident": [null, null], "sched.affinity": [0, 1] });
    const text = bands.textContent;
    assert.match(text, /core 0/u);
    assert.match(text, /core 1/u);
    assert.doesNotMatch(shown({ "sched.affinity": [null, null] }).bands.textContent, /core \d/u);
  });

  it("says what each stream may reach, and tells none configured from none read", () => {
    const streams = (values) => shown(values).bands.textContent;
    const table = [{ stream: 16, state: "translate", vmid: 1, root: "0x1" }, { stream: 17, state: "abort" }];
    assert.match(streams({ "smmu.stream": table }), /S16 → vmid 1 · S17 차단/u);
    assert.match(streams({ "smmu.stream": [] }), /설정된 스트림 없음/u);
    assert.match(streams({}), /스트림 관측 없음/u);
  });

  it("reads the slice as time, as the drawer beside it does", () => {
    const { bands } = shown({ "sched.slice": 10_000 });
    assert.match(bands.textContent, /slice 10\.0ms/u);
  });
});
