/* Provenance in the measurement drawer: a cell drawn from a bare number has
   lost what moved and never lights up, so a mask walks beside the value, the
   table refuses anything else, and the refusal reaches a reader. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { createPanels } from "../workbench/js/panels.mjs";
import { Cursor, plain } from "../workbench/js/cursor.mjs";
import { BareCell, table } from "../workbench/js/primitives/table.mjs";
import { element, find, findAll, fire, installDom, movedIn, rowsOf, walk } from "./dom.mjs";
import { fed } from "./fed.mjs";

/* `open` is what a previous session left in storage, which is the only
   way into the restore path. */
function harness(open) {
  const document = installDom();
  if (open) localStorage.setItem("nv-wb-panels", JSON.stringify(open));
  const tabs = element("div");
  const host = element("div");
  const { view: panels, shapes: world, ...bridge } = fed((held) => createPanels({ tabs, host, ...held }));
  return { panels, tabs, host, document, world, ...bridge };
}

const snapshot = (topic, values, changed) => ({
  kind: "snapshot",
  topic,
  ts: 2e9,
  src: "S",
  data: { values, ...(changed ? { changed } : {}) },
});

/* What every manifest declares, beside what a test is about. */
const DECLARED = Object.fromEntries([
  "sched.cpu", "sched.slots", "sched.run", "sched.affinity", "sched.slice", "vgic.resident",
  "timer.queue", "timer.programmed", "timer.cntvoff", "ctx.trap", "ctx.el1", "ctx.syndrome", "ivc.page",
  "smp.lifecycle", "smp.claim", "smp.online", "smp.mail", "smp.budget", "dev.uart", "dev.dma", "dev.watchdog",
].map((topic) => [topic, {}]));

const titles = (host, className) =>
  findAll(host, className).map((node) => node.textContent);

/* Two cores, and one field that moved between the last two stops. */
const SCHED = {
  kind: "snapshot",
  topic: "sched.cpu",
  ts: 1e9,
  src: "S",
  data: {
    values: [
      { fp: 3, fp_trap: false },
      { fp: null, fp_trap: true },
    ],
    changed: { 1: { fp_trap: true } },
  },
};

/* Which vCPU each of those cores holds: the vGIC's record, read beside the scheduler's. */
const RESIDENT = {
  kind: "snapshot",
  topic: "vgic.resident",
  ts: 1e9,
  src: "S",
  data: { values: [3, 7], changed: {} },
};

const chipNamed = (tabs, title) =>
  tabs.children.find((chip) => chip.textContent.startsWith(title));

describe("provenance kit", () => {
  it("refuses a cell that arrived without its mask", () => {
    installDom();
    assert.throws(() => table(["value"], [[3]]), TypeError);
    assert.throws(() => table(["value"], [["0x40000000"]]), TypeError);
    assert.throws(() => table(["value"], [[{ shown: 3, moved: true }]]), TypeError);
  });

  it("takes a reading or a cell that says out loud it was computed", () => {
    installDom();
    const node = table(["#", "value"], [[plain(0), new Cursor(41, true)]]);
    assert.deepEqual(rowsOf(node), [["0", "41"]]);
    assert.deepEqual(movedIn(node), ["41"], "a computed cell claimed provenance");
  });

  it("descends the mask by the same key as the value", () => {
    const cursor = new Cursor(
      { cpu: [{ current: 3 }, { current: 7 }] },
      { cpu: { 1: { current: true } } },
    );
    const cores = cursor.get("cpu");
    assert.equal(cores.get(1).get("current").shown, 7);
    assert.equal(cores.get(1).get("current").moved, true);
    assert.equal(cores.get(0).get("current").moved, false);
    /* An index has to reach the mask as the string key the bridge sent,
       which is why rows() is not a plain map(). */
    assert.deepEqual(
      cores.rows().map((core) => core.get("current").moved),
      [false, true],
    );
    assert.deepEqual(cursor.keys(), ["cpu"]);
  });

  it("marks everything under a node that changed shape", () => {
    const cursor = new Cursor({ ring: { widx: 2, slots: [1] } }, { ring: true });
    assert.equal(cursor.get("ring").moved, true);
    assert.equal(cursor.get("ring").get("widx").moved, true);
    assert.equal(cursor.get("ring").get("slots").get(0).moved, true);
  });
});

describe("panel drawer", () => {
  it("lights the cells the mask named and no others", () => {
    const { panels, host, says } = harness();
    says(SCHED);
    says(RESIDENT);
    panels.settle();

    const cores = findAll(host, "ptable")[0];
    assert.deepEqual(rowsOf(cores), [
      ["0", "3", "—", "3", "·"],
      ["1", "7", "—", "—", "●"],
    ]);
    /* The row number is computed here, so it never lights however much
       the reading beside it moved. */
    assert.deepEqual(movedIn(cores), ["●"]);
  });

  it("counts the moved leaves on the tab, so a shut drawer says to open", () => {
    const { panels, tabs, host, says, resumes } = harness();
    says(SCHED);
    panels.settle();

    const chip = chipNamed(tabs, "Scheduler");
    assert.equal(find(chip, "tmoved").textContent, "1");
    assert.equal(chip.classes.has("moved"), true);

    /* A delta belongs to the pair of stops it was measured across. */
    resumes();
    panels.settle();
    assert.equal(find(chip, "tmoved").textContent, "");
    assert.equal(chip.classes.has("moved"), false);
    assert.deepEqual(findAll(host, "moved"), [], "the cells still carried the mark");
  });

  it("draws nothing for a topic the run had not read yet", () => {
    const { panels, host, says, forgets } = harness();
    says(SCHED);
    panels.settle();

    forgets(["sched.cpu"]);
    panels.settle();
    assert.deepEqual(findAll(host, "ptable").flatMap(rowsOf), []);

    /* A cursor moved back is answered with what the run had read by then. */
    says(SCHED);
    panels.settle();
    assert.equal(rowsOf(findAll(host, "ptable")[0]).length, 2);
  });
});

/* Where a reading is drawn: the drawer is the topic's own prefix, since
   the manifest spells every topic `subsystem.thing`. What the derivation
   must not lose is a drawer's own drawing and the frames it reads from
   elsewhere — a hand-written table had stranded nine topics. */
describe("drawers from the manifest", () => {
  const TOPO = (observations) => ({ observations: { ...DECLARED, ...observations }, timers: {} });

  it("names a drawer after every prefix the manifest publishes", () => {
    const { tabs, world } = harness();
    world(TOPO({ "sched.cpu": {}, "vgic.lr": {}, "novel.thing": {} }));

    /* The hand-written drawers keep their titles and their order;
       everything else the bridge publishes follows, named after itself.
       Sysreg is the one declared drawer — it is a protocol topic, not
       an observation, so no prefix would ever derive it. */
    assert.deepEqual(
      tabs.children.map((chip) => chip.textContent),
      ["Scheduler", "Timer", "Context", "IVC", "PSCI·SMP", "Devices", "Sysreg", "novel", "vgic"],
    );
  });

  it("draws the topic that dates another one as no row at all", () => {
    const { panels, tabs, host, says, clock, world } = harness();
    world(TOPO({ "novel.thing": { as_of: "novel.stamp" }, "novel.stamp": {} }));
    fire(chipNamed(tabs, "novel"), "click");
    says(snapshot("novel.thing", { alpha: 1 }));
    clock(1e6);
    says({ ...snapshot("novel.stamp"), data: { values: [{ synced_at: 5 }], ts: 5_000_000 } });
    panels.settle();

    /* The header already says how old the reading is; the stamp behind
       that is not a second row. It still reaches the drawer, which is
       what the age and the placement are computed from. */
    assert.deepEqual(titles(host, "psec-h"), ["novel.thing"]);
    assert.match(find(host, "pfresh").textContent, / 0us 전/);
  });

  it("says of each row how old it is where the topic shadows something else", () => {
    const { panels, tabs, host, says, clock, world } = harness();
    world(TOPO({ "novel.mask": { as_of: "novel.stamp" }, "novel.stamp": {} }));
    fire(chipNamed(tabs, "novel"), "click");
    clock(1e6);
    /* The mask was sent once and has been made true again since: unchanged, so only the stamp moved. */
    says({ ...snapshot("novel.mask"), data: { values: [{ mask: 240 }, { mask: 0 }], ts: 3000 } });
    says({ ...snapshot("novel.stamp"), data: { values: [{ synced_at: 5000 }, { synced_at: 0 }], ts: 9000 } });
    panels.settle();
    assert.deepEqual(rowsOf(find(host, "ptable")), [["0", "240", "4.0ms 전"], ["1", "0", "관측된 적 없음"]]);

    /* Several rows of one slot are as old as that slot, not as their place in the table. */
    says({ ...snapshot("novel.mask"), data: { values: [[{ lr: 0 }, { lr: 1 }], [{ lr: 2 }]], ts: 9000 } });
    panels.settle();
    assert.deepEqual(rowsOf(find(host, "ptable")),
      [["0", "0", "4.0ms 전"], ["0", "1", "4.0ms 전"], ["1", "2", "관측된 적 없음"]]);
  });

  it("draws an override's own picture and then whatever it left", () => {
    const { panels, host, says, world } = harness(["ctx"]);
    world(
      TOPO({
        "ctx.trap": { as_of: "ctx.synced" },
        "ctx.el1": { as_of: "ctx.synced" },
        "ctx.synced": {},
        "ctx.novel": {},
      }),
    );
    says(snapshot("ctx.trap", [null]));
    says(snapshot("ctx.el1", [{ el1: { sctlr: "0x1" } }]));
    says(snapshot("ctx.novel", [{ ec: 36, far: "0x9000000" }]));
    panels.settle();

    /* The slot picker is the override speaking; a topic no renderer
       claims lands under `ctx` structured rather than in a fallback
       drawer. */
    const order = walk(host).filter(
      (node) => node.classes.has("pslots") || node.classes.has("psec-h"),
    );
    assert.equal(order[0].classes.has("pslots"), true);
    assert.equal(order.at(-1).textContent, "ctx.novel");
    assert.deepEqual(rowsOf(findAll(host, "ptable").at(-1)), [["0", "36", "0x9000000"]]);
  });

  it("redraws a drawer for the topic its override reads elsewhere", () => {
    const { panels, host, says, world } = harness(["sched"]);
    world(TOPO({ "sched.cpu": {}, "vgic.resident": {} }));
    says(SCHED);
    panels.settle();
    const residents = () => rowsOf(findAll(host, "ptable")[0]).map((row) => row[1]);
    assert.deepEqual(residents(), ["—", "—"]);

    /* `vgic.resident` belongs to another drawer, and Scheduler reads it. A drawer watching only its own prefix
       would sit still on this frame — the regression this union exists to prevent. */
    says(RESIDENT);
    panels.settle();
    assert.deepEqual(residents(), ["3", "7"]);
  });

  /* Two guests of a board that can hold four, each owning two of eight vCPU slots. */
  const ONE_AND_TWO = {
    board: { cpus: 2, max_guests: 4, vcpu_stride: 2 },
    guests: [{ slot: 2, name: "b", vcpus: 2 }, { slot: 0, name: "a", vcpus: 1 }],
  };
  const eight = (of) => Array.from({ length: 8 }, (_, slot) => of(slot));

  it("draws the rows a run has, each under its name, and says how many it leaves out", () => {
    const { panels, host, says, world } = harness(["sched", "timer"]);
    world({
      ...TOPO({
        "sched.cpu": { index: "Cpu" }, "sched.slots": { index: "VcpuSlot" }, "sched.affinity": { index: "VcpuSlot" },
        "timer.cntvoff": { index: "Vm" },
      }),
      ...ONE_AND_TWO,
    });
    says(SCHED);
    panels.settle();
    assert.deepEqual(rowsOf(findAll(host, "ptable")[1]), [], "slots not read yet read as empty ones");
    says(snapshot("sched.slots", eight((slot) => `state${slot}`)));
    says(snapshot("sched.affinity", eight((slot) => slot)));
    says(snapshot("timer.cntvoff", ["0x0", "0x1", "0x2", "0x3"]));
    panels.settle();

    const [cores, slots, , offsets] = findAll(host, "ptable").map(rowsOf);
    assert.deepEqual(cores.map((row) => row[0]), ["cpu0", "cpu1"]);
    assert.deepEqual(slots, [
      ["vm0.s0", "state0", "—", "0"],
      ["vm2.s4", "state4", "—", "4"],
      ["vm2.s5", "state5", "—", "5"],
    ]);
    assert.deepEqual(offsets, [["vm0", "0x0"], ["vm2", "0x2"]]);
    assert.deepEqual(titles(host, "psec-h"), ["pCPU", "vCPU 슬롯 3/8", "pCPU", "VM 2/4"]);
  });

  it("draws a topic no drawer claims by the same rows, and none of a slot left out", () => {
    const { panels, tabs, host, says, world } = harness();
    world({ ...TOPO({ "novel.lr": { index: "VcpuSlot" } }), ...ONE_AND_TWO });
    fire(chipNamed(tabs, "novel"), "click");
    says(snapshot("novel.lr", eight((slot) => [{ [`only${slot % 4}`]: slot }])));
    panels.settle();
    /* Slots 1, 2, 3, 6 and 7 hold no vCPU of this run, so neither their rows nor their columns are here. */
    assert.deepEqual(rowsOf(find(host, "ptable")), [
      ["vm0.s0", "0", "—"],
      ["vm2.s4", "4", "—"],
      ["vm2.s5", "—", "5"],
    ]);
    assert.deepEqual(titles(host, "psec-h"), ["novel.lr 3/8"]);
  });

  it("offers the slots a run has, and the first of them when it has not the one picked", () => {
    const { panels, host, says, world } = harness(["ctx"]);
    const manifest = TOPO({ "ctx.trap": { index: "VcpuSlot" }, "ctx.el1": { index: "VcpuSlot" } });
    world({ ...manifest, ...ONE_AND_TWO });
    says(snapshot("ctx.el1", eight((slot) => ({ el1: { sctlr: slot } }))));
    panels.settle();
    const offered = () => findAll(host, "pslot").map((pick) => [pick.textContent, pick.classes.has("on")]);
    assert.deepEqual(offered(), [["vm0.s0", true], ["vm2.s4", false], ["vm2.s5", false]]);
    fire(findAll(host, "pslot")[1], "click");
    assert.deepEqual(rowsOf(find(host, "ptable")), [["sctlr", "4"]]);

    world({ ...manifest, ...ONE_AND_TWO, guests: [ONE_AND_TWO.guests[1]] });
    assert.deepEqual(offered(), [["vm0.s0", true]]);
    assert.deepEqual(rowsOf(find(host, "ptable")), [["sctlr", "0"]]);
  });

  it("leaves a guest's generation to the drawer whose topic it is", () => {
    const { panels, host, says, world } = harness(["timer"]);
    world({
      observations: { ...DECLARED, "timer.cntvoff": { rate: 10 }, "vm.generation": { rate: 10 } },
      timers: {},
    });
    says(snapshot("timer.cntvoff", ["0x0", "0x100"]));
    says(snapshot("vm.generation", [7, 9]));
    panels.settle();

    /* Drawers derive from the topic prefix, so `vm.generation` is the
       vm drawer's. Drawn here too it would be one value in two places,
       each with its own moved badge. */
    assert.deepEqual(rowsOf(findAll(host, "ptable").at(-1)), [
      ["0", "0x0"],
      ["1", "0x100"],
    ]);
  });

  it("reads each VM's quiesce tracker as its pending mask", () => {
    const { panels, host, says, world } = harness(["smp"]);
    world(TOPO({ "smp.lifecycle": {}, "smp.claim": {}, "smp.online": {}, "smp.budget": {} }));
    says(snapshot("smp.online", [true, true]));
    says(snapshot("smp.claim", [
      { phase: 2, stop: false, on: true, epoch: 3, by: "watchdog" },
      { phase: 0, stop: false, on: true, epoch: 0, by: null },
    ]));
    says(snapshot("smp.budget", [1, 3]));
    says(snapshot("smp.lifecycle", [2, 0]));
    panels.settle();

    /* The tracker holds only the mask, so the image decodes each VM's as
       the number itself; a field lookup would draw every VM as idle. */
    assert.deepEqual(
      rowsOf(findAll(host, "ptable")[0]).map((row) => row[5]),
      ["0b10", "0b00"],
    );
    assert.deepEqual(rowsOf(findAll(host, "ptable")[0]).map((row) => row[7]), ["watchdog", "—"]);
  });

  it("draws a ring's slots as held from the one read next, round the end", () => {
    const { panels, host, says, world } = harness(["ivc"]);
    world(TOPO({ "ivc.page": {} }));
    const ring = { widx: "0x9", ridx: "0x6", used: 3, tail: 2, slots: ["0x0", "0x0", "0x0", "0x0"] };
    says(snapshot("ivc.page", { ring0: ring, ring1: { ...ring, used: 0 } }));
    panels.settle();
    const held = findAll(host, "pcell").map((cell) => cell.classes.has("on"));
    assert.deepEqual(held, [true, false, true, true, false, false, false, false]);
    assert.equal(titles(host, "psec-h")[0], "ring0 — 3/4 · widx 0x9 ridx 0x6");
  });

  it("holds nothing where the indices are no ring's, and still says them", () => {
    const { panels, host, says, world } = harness(["ivc"]);
    world(TOPO({ "ivc.page": {} }));
    says(snapshot("ivc.page", { ring0: { widx: "0x2b1", ridx: "0x0", used: null, tail: 0, slots: ["0x0", "0x0"] } }));
    panels.settle();
    assert.equal(titles(host, "psec-h")[0], "ring0 — 링 아님 · widx 0x2b1 ridx 0x0");
    assert.equal(findAll(host, "pcell").filter((cell) => cell.classes.has("on")).length, 0);
  });

  it("flattens a list per core into one table", () => {
    const { panels, tabs, host, says, world } = harness();
    world(TOPO({ "novel.lr": {} }));
    fire(chipNamed(tabs, "novel"), "click");
    says(
      snapshot("novel.lr", [[{ slot: 0, vintid: 27 }], [{ slot: 2, vintid: 33 }]], {
        1: { 0: { vintid: true } },
      }),
    );
    panels.settle();

    /* The outer index is the core, and it is computed here, so it never
       lights however much the reading beside it moved. */
    const shown = findAll(host, "ptable").at(-1);
    assert.deepEqual(rowsOf(shown), [
      ["0", "0", "27"],
      ["1", "2", "33"],
    ]);
    assert.deepEqual(movedIn(shown), ["33"]);
  });

  it("keeps a list of plain values as itself", () => {
    const { panels, tabs, host, says, world } = harness();
    world(TOPO({ "novel.programmed": {} }));
    fire(chipNamed(tabs, "novel"), "click");
    says(snapshot("novel.programmed", ["0x5000", "0x6000"]));
    panels.settle();

    // A per-core u64 has no fields to spread into columns.
    assert.deepEqual(rowsOf(findAll(host, "ptable").at(-1)), [
      ["0", "0x5000"],
      ["1", "0x6000"],
    ]);
  });

  it("rebuilds the strip only when the set of drawers changes", () => {
    const { tabs, host, world } = harness(["ctx"]);
    world(TOPO({ "ctx.el1": {} }));
    const before = chipNamed(tabs, "Context");
    assert.equal(before.getAttribute("aria-pressed"), "true");

    /* A topology is republished whenever anything on it moves. Same
       drawers, same strip — and the same chip, so nothing a reader had
       open or hovered is thrown away. */
    world(TOPO({ "ctx.el1": {}, "ctx.trap": {} }));
    assert.equal(chipNamed(tabs, "Context"), before);

    world(TOPO({ "ctx.el1": {}, "novel.thing": {} }));
    assert.notEqual(chipNamed(tabs, "Context"), before, "a new drawer rebuilt the strip");
    assert.equal(chipNamed(tabs, "Context").getAttribute("aria-pressed"), "true");
    /* The placeholder sits after the bodies, so a rebuilt host still
       reads top-to-bottom in drawer order. */
    assert.equal(host.children.at(-1).classes.has("pnote"), true);
  });

  it("drops a persisted drawer that no longer exists", () => {
    const { tabs, world } = harness(["other", "ctx"]);
    assert.equal(chipNamed(tabs, "기타"), undefined);
    assert.equal(chipNamed(tabs, "Context").getAttribute("aria-pressed"), "true");

    /* One that does not exist *yet* is a different answer: the derived
       drawers arrive with the topology, and the choice waits for them. */
    world(TOPO({ "novel.thing": {} }));
    assert.equal(chipNamed(tabs, "Context").getAttribute("aria-pressed"), "true");
    assert.equal(chipNamed(tabs, "novel").getAttribute("aria-pressed"), "false");
  });
});

/* A counter value as the time it names. The image cannot say whether a
   u64 is a moment or a length, so the manifest declares it: the two words
   must reach every table, an override's and a derived one alike, and a
   tick count with no clock behind it stays ticks. */
describe("a counter value as the time it names", () => {
  const WORDS = {
    "timer.queue": { rate: 10 },
    "timer.programmed": { rate: 10, stamps: [""] },
    "sched.slice": { rate: 10, durations: [""] },
    "novel.dma": { rate: 5, stamps: ["deadline"] },
  };
  const TIMER = { observations: { ...DECLARED, ...WORDS }, timers: { "0x40080000": "nova::vcpu::g_slice[0]" } };

  /* A stamped reading, so the drawer has an instant to place the
     others against — the same reference its header uses. */
  const stamped = (topic, values, at) => ({
    kind: "snapshot",
    topic,
    ts: 1e9,
    src: "S",
    data: { values, ts: at },
  });

  it("places a stamp against the reference and keeps the ticks behind it", () => {
    const { panels, host, says, clock, world } = harness(["timer"]);
    world(TIMER);
    clock(1e6); // a microsecond a tick, so the arithmetic is readable
    says(stamped("timer.programmed", [5_014_200], 5_000_000));
    panels.settle();

    const cell = findAll(host, "ptable")[0].children[1].children[1];
    assert.equal(cell.textContent, "14.2ms 뒤");
    assert.equal(cell.title, "5014200틱");
  });

  it("keeps a tick count as itself until the clock's rate arrives", () => {
    const { panels, host, says, world } = harness(["timer"]);
    world(TIMER);
    says(stamped("timer.programmed", [5_014_200], 5_000_000));
    panels.settle();

    // A difference between two counter values is not a duration yet.
    assert.equal(findAll(host, "ptable")[0].children[1].children[1].textContent, "5014200");
  });

  it("names the timer each core fires next as the image does", () => {
    const { panels, host, says, world } = harness(["timer"]);
    world(TIMER);
    says(stamped("timer.queue", ["0x40080000", null], 5_000_000));
    says(stamped("timer.programmed", [5_014_200, null], 5_000_000));
    panels.settle();

    const rows = findAll(host, "ptable")[0].children;
    assert.equal(rows[1].children[2].textContent, "nova::vcpu::g_slice[0]");
    assert.equal(rows[2].children[2].textContent, "—"); // nothing armed on that core
  });

  it("reads the whole reading where the manifest names no field", () => {
    const { panels, host, says, clock, world } = harness(["timer", "sched"]);
    world(TIMER);
    clock(1e6);
    says(stamped("timer.queue", [null], 5_000_000));
    says(stamped("timer.programmed", [4_998_000], 5_000_000));
    says(stamped("sched.slice", 10_000, 5_000_000));
    panels.settle();

    /* "" is the value itself: one core's programmed deadline is a
       stamp, and the slice is the length it lasts. */
    const timers = findAll(host, "ptable").find((table) => table.children[0].textContent.includes("programmed"));
    assert.equal(timers.children[1].children[1].textContent, "2.0ms 전");
    const slice = findAll(host, "pnote").find((line) => line.textContent.startsWith("slice"));
    assert.equal(slice.textContent, "slice: 10.0ms");
    assert.equal(slice.title, "10000틱");
  });

  it("gives a derived table the same words as an override's", () => {
    const { panels, tabs, host, says, clock, world } = harness();
    world(TIMER);
    clock(1e6);
    fire(chipNamed(tabs, "novel"), "click");
    says(stamped("novel.dma", [{ deadline: 5_001_000 }], 5_000_000));
    panels.settle();

    /* No renderer claims this topic, and the generic table it falls to
       still says what its numbers mean — the point of declaring them at
       the manifest rather than at each table. */
    assert.deepEqual(rowsOf(findAll(host, "ptable").at(-1)), [["0", "1.0ms 뒤"]]);
  });

  it("names the class of the trap the picked slot took", () => {
    const { panels, host, says, world } = harness(["ctx"]);
    world({
      observations: { ...DECLARED, "ctx.syndrome": { rate: 10 } },
      taxonomy: { esr_ec: { 22: "HvcAa64" } },
    });
    says(snapshot("ctx.trap", [null, null]));
    says(
      snapshot("ctx.syndrome", [
        null,
        { esr: "0x5a000000", ec: 22, il: 1, iss: "0x0", far: "0x80b0100", elr: "0x50000214" },
      ]),
    );
    panels.settle();

    /* The bridge split the syndrome and the topology names the class,
       so the drawer decodes nothing — and it answers for the slot the
       reader picked, not for slot 0. */
    const line = () =>
      findAll(host, "pnote").find((node) => node.textContent.startsWith("EC "));
    assert.equal(line(), undefined, "slot 0 has never trapped");
    fire(findAll(host, "pslot")[1], "click");
    assert.equal(
      line().textContent,
      "EC 0x16 HvcAa64 · IL 1 · ISS 0x0 · FAR 0x80b0100 · ELR 0x50000214",
    );
  });
});

describe("panel faults", () => {
  it("does not file a renderer's own fault as an unreadable value", () => {
    const { panels, host, document, says } = harness();
    says(SCHED);
    /* A cell with no provenance is this file's bug, not the machine's,
       and it says so — while still leaving the drawer able to draw the
       next batch. */
    document.failOn("table", new BareCell("table cell is neither a cursor nor plain(): 3"));

    panels.settle();
    assert.match(host.textContent, /출처를 잃었다/);
    assert.doesNotMatch(host.textContent, /그리지 못했다/);
  });

  it("keeps drawing after a panel faulted", () => {
    const { panels, host, document, says } = harness();
    says(SCHED);
    document.failOn("table", new BareCell("bare"));
    panels.settle();

    /* The fault must not latch: a throw escaping settle() would leave
       the dirty set uncleared and refault on every batch from here on. */
    says(SCHED);
    panels.settle();
    assert.ok(findAll(host, "ptable").length > 0);
  });

  it("names what failed instead of blaming the machine for it", () => {
    const { panels, host, document, says } = harness();
    says(SCHED);
    document.failOn("table", new RangeError("decoded out of live guest RAM"));

    panels.settle();
    /* The drawer cannot know whether a throw came from the reading or
       from its own code, so it prints the throw. A fixed sentence about
       an unreadable value would file this file's own bugs — a missing
       import among them — as the machine's. */
    assert.match(host.textContent, /decoded out of live guest RAM/);
  });
});

/* Where a reading sits on the firmware's own clock: every slot carries the
   trace records' counter, while arrival time only says when this process got
   to it. */
describe("readings on the machine's clock", () => {
  const stamped = (topic, at) => ({
    kind: "snapshot",
    topic,
    ts: 1e9,
    src: "S",
    data: { values: [{ since: 1, fp: null, fp_trap: false }], ts: at },
  });

  const header = (host) => find(host, "pfresh").textContent;

  it("places a reading against the newest one held", () => {
    const { panels, host, says, clock } = harness();
    clock(1e6); // a microsecond a tick, so the arithmetic is readable
    says(stamped("sched.cpu", 5_000_000));
    panels.settle();
    // The only reading held is the newest, so it sits on the reference.
    assert.match(header(host), / 0us 전/);
  });

  it("places it against the mark a reader selected", () => {
    const { panels, host, says, clock } = harness();
    clock(1e6);
    says(stamped("sched.cpu", 5_000_000));
    panels.settle();
    panels.setReference(4_998_000); // the mark is 2ms earlier
    assert.match(header(host), /선택 \+2\.0ms/);
    panels.setReference(5_003_500); // and now 3.5ms later
    assert.match(header(host), /선택 -3\.5ms/);
  });

  it("falls back to arrival where nothing stamped the reading", () => {
    const { panels, host, says, clock } = harness();
    clock(1e6);
    says(SCHED); // a provider with no publisher behind it
    panels.settle();
    assert.doesNotMatch(header(host), / [전뒤]$|선택/u);
  });

  it("says nothing about a clock it has not been told", () => {
    const { panels, host, says } = harness();
    says(stamped("sched.cpu", 5_000_000));
    panels.settle();
    // A difference between two counter values is not a duration until
    // the rate arrives with the trace summary.
    assert.doesNotMatch(header(host), / [전뒤]$|선택/u);
  });
})
