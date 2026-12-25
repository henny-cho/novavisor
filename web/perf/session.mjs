/* A run as the wire delivers it: bridge frames in the protocol's own shape,
   over two guests, a boot burst and a drain. A demo's numbers rather than a
   stress test's, so the cost measured is one a real run pays. */

import { PROTOCOL_VERSION } from "../workbench/js/net.mjs";

const US = 1_000;
const NOW = 4_000_000; /* the counter as the run opens, past every instant staged below */
let seq = 0;

const frame = (topic, data, kind = "event", src = "B") => ({
  v: PROTOCOL_VERSION,
  seq: (seq += 1),
  ts: seq * US * 1000,
  topic,
  kind,
  src,
  data,
});

/* What is made for one page takes no number: an opening carries `as_of`, an answer the request it ends. */
const unnumbered = ({ seq: _, ...said }) => said;

export const snapshot = (topic, values, src = "S") =>
  frame(topic, { values, ts: NOW + seq * US }, "snapshot", src);

const GUESTS = [
  { slot: 0, name: "", vcpus: 2, pa: 0x48000000, ipa: 0x40000000, size: 64 << 20, uart: "vuart" },
  { slot: 1, name: "", vcpus: 2, pa: 0x4c000000, ipa: 0x40000000, size: 64 << 20, uart: "none" },
];

/* Everything a topology says about the machine rather than the run: the
   board, the stop catalogue, the manifest, the vocabularies, the limits.
   Handed in rather than written, because a copy drifts. */
let world = { observations: {} };

export function install(machine) {
  world = machine;
  const missing = Object.keys(world.observations).filter((topic) => !(topic in readings()));
  if (missing.length) {
    throw new Error(`no reading staged for ${missing.join(", ")}`);
  }
}

export const topics = () => Object.keys(world.observations);
export const rate = (topic) => world.observations[topic]?.rate;

const RUNNING = {
  phase: "running", code: null, run_id: 1, booted: true, halted: false, panic: "", rest: null, hold: null,
  can: ["launch", "stop", "input", "inspect", "advance"],
};

export function topology() {
  const opening = unnumbered(frame("topo", {
    bridge: "perf", session: RUNNING, demo: "07-shm", variant: null,
    description: "공유 메모리 부트 카운터",
    /* The machine, from the bridge; the run's own placement, from here. */
    ...world,
    guests: GUESTS,
    memory: { regimes: [{ id: "el2.self", label: "EL2 · 자기", role: "self", root: "0x40100000" },
                        { id: "vm0.cpu", label: "VM 0 · CPU", role: "cpu", root: "0x40200000" }] },
    command: { period_us: 250, slots: 128, ops: [
      { name: "spi", label: "SPI 주입", action: "주입", desc: "물리 SPI를 게스트로",
        args: [{ kind: "vm", lo: 0, hi: 1 }, { kind: "int", lo: 32, hi: 1019, default: 48 }] },
      { name: "mark", label: "표식", action: "표식", args: [{ kind: "int", free: true, lo: 0, hi: 65535 }] },
    ] },
  }, "snapshot"));
  return { ...opening, as_of: 0 };
}

export const life = (said) => frame("life", said);

export const consoleLines = (count, from = 0) =>
  Array.from({ length: count }, (_, i) =>
    frame("console", {
      vm: (from + i) % 5 === 0 ? null : (from + i) % 2,
      text: `[BOOT] stage ${from + i} bringing up a subsystem with a realistic line length`,
    }));

const BADGES = ["TRAP", "IRQ", "VGIC", "GIC", "SCHED", "SMP", "DMA", "BOOT"];
export const events = (count, from = 0) =>
  Array.from({ length: count }, (_, i) =>
    frame("ev", { badge: BADGES[(from + i) % BADGES.length], severity: "INFO",
                  message: `path ${from + i} carried something worth a row`,
                  fields: { n: from + i } }));

const el1 = Object.fromEntries(
  ["sctlr", "ttbr0", "ttbr1", "tcr", "mair", "vbar", "sp", "elr", "spsr", "esr", "far",
   "contextidr", "tpidr", "cpacr", "afsr0", "afsr1", "amair", "csselr", "par", "cntkctl",
   "cntv_cval", "cntv_ctl"].map((name, i) => [name, `0x${(0x1000 + i).toString(16)}`]),
);
const trapCtx = {
  x: Array.from({ length: 31 }, (_, i) => `0x${(0x2000 + i).toString(16)}`),
  sp: "0x3000", elr: "0x3008", spsr: "0x3c5", esr: "0x96000045", far: "0x9000000",
};

/* One tick of everything the S layer publishes, so a scenario can pick
   the topics that share a rate rather than invent a mixture. */
export function readings() {
  const slots = 8;
  return {
    "sched.cpu": [{ since: 3_990_000, fp: 0, fp_trap: false },
                  { since: 3_995_000, fp: null, fp_trap: true }],
    "sched.run": Array.from({ length: slots }, (_, i) => [{ state: "Running" }, null, null, null,
                                                       { state: "Blocked", blocked_at: 3_990_000 }][i] ?? null),
    "sched.slots": Array.from({ length: slots }, (_, i) => (i % 4 ? "Off" : "On")),
    "sched.slice": 10,
    "sched.affinity": Array.from({ length: slots }, (_, i) => (i % 4 === 0 ? 3 : null)),
    "vm.generation": [1, 1],
    "ctx.syndrome": Array.from({ length: slots }, (_, i) => (i % 4 ? null : { ec: 0x24, far: "0x9000000" })),
    "ctx.trap": Array.from({ length: slots }, () => ({ ctx: trapCtx })),
    "ctx.el1": Array.from({ length: slots }, () => ({ el1 })),
    "ctx.synced": Array.from({ length: slots }, () => ({ synced_at: 4000 })),
    "vgic.capacity": 4,
    "vgic.lr": Array.from({ length: slots }, (_, i) =>
      (i % 4 ? [] : [{ slot: 0, vintid: 33, state: "pending", prio: 160, group1: true,
                       eoi: false, pintid: 33, generation: 1 }])),
    "vgic.resident": [0, 4],
    "vgic.dist": [{ ctlr: "0x12", group1: [32, 33], enabled: [33], pending: [33] },
                  { ctlr: "0x0", group1: [32, 33], enabled: [], pending: [] }],
    "vgic.token": [[{ pintid: 48 }], []],
    "vgic.held_spi": [[{ intid: 34, enabled: false, prio: 160, route: 0 }], []],
    "vgic.held_private": Array.from({ length: slots }, () => []),
    "vgic.mask": Array.from({ length: slots }, () => ({ mask: 240, group1: true })),
    "vgic.synced": Array.from({ length: slots }, () => ({ synced_at: 4000 })),
    "timer.queue": ["0x40080000", "0x40080040"],
    "timer.programmed": [4_002_000, 4_010_000],
    "timer.cntvoff": [625_000, 0],
    "dev.focus": 0,
    "dev.uart": [{ count: 3, head: 1, imsc: "0x10" }, { count: 0, head: 0, imsc: "0x0" }],
    "dev.dma": { owner: 0, state: "Active", generation: 1, deadline: 0 },
    "dev.watchdog": [7, 7],
    "dev.heartbeat": [4_020_000, null],
    "smmu.stream": [{ stream: 0, state: "translate", vmid: 1, root: "0x41000000" },
                    { stream: 1, state: "abort" }],
    "ivc.page": { ring0: { widx: "0x5", ridx: "0x2", used: 3, tail: 2, slots: Array.from({ length: 16 }, () => "0x0") } },
    "smp.online": [true, true],
    "smp.lifecycle": [0],
    "smp.claim": [{ phase: 0, stop: false, on: true, epoch: 1, by: "boot" }, { phase: 0, stop: false, on: false, epoch: 0, by: null }],
    "smp.mail": [{ req: { count: 0, items: [] } }, { req: { count: 2, items: [] } }],
    "smp.budget": [3, 3],
    "vm.table": [{ vm: 0 }, { vm: 1 }],
  };
}

export const tick = (topics) => {
  const values = readings();
  return topics.map((topic) => snapshot(topic, values[topic]));
};

/* A drain: what the rings held, one record in `every` microseconds, and the window the strip then asks for.
   `cols` are the columns the bridge packs, relative to the window; one record in ten is a vCPU's residency. */
export function traceDrain(records, every = 40) {
  const from = 1000;
  const span = { from, to: from + records * every - 1, n: records, freq_hz: 1_000_000, full: false };
  return {
    summary: frame("trace", {
      span, edges: { inject: 12, sw: 40 },
      last: { inject: { event: "vgic.bind", vintid: 33 } },
      budget: { capacity: 4096, peak_rate: 3200, horizon_ms: 1280,
                worst_gap_ms: 41, gaps: { 10: 30, 50: 2 }, overrun: false },
    }),
    window: unnumbered(frame("trace", {
      span,
      window: { from, to: span.to, n: records },
      cols: {
        ts: Array.from({ length: records }, (_, i) => i * every),
        code: Array.from({ length: records }, (_, i) => (i % 10 ? [1, 2, 3][i % 3] : 7)),
        cpu: Array.from({ length: records }, (_, i) => i % 2),
        start: Array.from({ length: records }, (_, i) => (i % 10 ? null : Math.max(0, i - 10) * every)),
        end: Array.from({ length: records }, (_, i) => (i % 10 ? null : i * every)),
      },
    }, "snapshot")),
  };
}

/* `back` counts frames before this one; the harness knows the clock and turns it into a moment. */
export const cursor = (back) => frame("cursor", { back, unread: [] });

/* ---------- the memory view ----------
   The walk the bridge answers a probe with: one L0 table, eight L1,
   and folded runs of leaf slots the way a mapped region unfolds. A
   captured regime, the kind whose tables do not move under a run. */

const WALK = { read: 9, truncated: false, unreadable: [], wx: 0, wxn: true };

const leaf = (index) => ({
  level: 2, index, count: 8, base: "0x20000000", size: "0x2000",
  kind: "block", output: "0x48000000", children: [], w: true, x: false, memory: "RAM", af: true,
});
WALK.nodes = [
  {
    level: 0, index: 0, count: 512, base: "0x0", size: "0x800000000",
    kind: "table", output: "0x48200000",
    children: Array.from({ length: 8 }, (_, index) => ({
      level: 1, index, count: 64, base: "0x20000000", size: "0x2000000",
      kind: "table", output: "0x48100000",
      children: Array.from({ length: 38 }, (_, leafer) => leaf(index * 38 + leafer)),
    })),
  },
];

export function memoryAnswer() {
  return frame("probe", {
    regime: "el2.self",
    ground: "captured",
    root: "0x48200000",
    root_age: null,
    tree: WALK,
    isolation: null,
    probe: null,
    moving: null,
    through: null,
    beside: [],
  });
}
