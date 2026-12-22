/* The page as it ships: its own document, its own composition root, and a
   socket the test speaks the bridge's half of. What is held here is what no
   single view can show — which of them hears a frame, and what one run's end
   leaves on screen. */

import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { afterEach, beforeEach, describe, it, mock } from "node:test";

import { fire, gesture, installPage, walk } from "./dom.mjs";

const HTML = readFileSync(new URL("../workbench/index.html", import.meta.url), "utf8");

class Socket {
  constructor() {
    Socket.last = this;
    this.sent = [];
    this.readyState = 1;
    this.listeners = {};
  }

  addEventListener(type, listener) {
    this.listeners[type] = listener;
  }

  send(text) {
    this.sent.push(JSON.parse(text));
  }
}
Socket.OPEN = 1;

const EDGE = { id: "trap", from: "band:guests", to: "band:el2", label: "trap", grade: "console", badges: ["TRAP"] };
const WORLD = {
  session: "one", run_id: 0, phase: "idle", paused: false, halt: null, sealed: null,
  board: { name: "qemu-virt", cpus: 1, max_guests: 4, vcpu_stride: 4, blocks: [], edges: [EDGE], regions: { pa: [], ipa: [] } },
  observations: {}, guests: [{ slot: 0, name: "linux", vcpus: 1 }],
  taxonomy: { badges: {} }, timers: {}, limits: { steps: 100, buckets: 64 },
  stops: [{ id: "bind", code: 1, edge: "inject", fields: ["lr"], label: "bind", stop: true }],
  catalog: [{ id: "01", name: "one", variants: [] }],
  command: { period_us: 250, slots: 8, ops: [{ name: "mark", label: "표식", action: "표식", args: [] }] },
};

let loads = 0;

/* One fresh page, connected, and the bridge's hand on its socket. */
async function page(opening = {}) {
  const document = installPage(HTML);
  globalThis.WebSocket = Socket;
  await import(`../workbench/js/main.mjs?load=${(loads += 1)}`);
  let seq = 0;
  let ts = 0;
  const stamp = (frame) => ({ v: 4, ts: (ts += 1000), kind: "event", src: "bridge", ...frame });
  const ref = (id) => document.getElementById(id);
  const deliver = (...frames) => {
    Socket.last.listeners.message({ data: JSON.stringify(frames.map(stamp)) });
    /* The receiver reports a handler that threw and goes on, which is right
       on the page and would hide the fault here. */
    assert.notEqual(ref("conn").dataset.tone, "crit", ref("elog").textContent);
  };
  const bridge = {
    opens: (world = {}) => deliver({ as_of: seq, topic: "topo", kind: "snapshot", data: { ...WORLD, ...world } }),
    says: (topic, data, extra = {}) => deliver({ seq: (seq += 1), topic, data, ...extra }),
    world: (world) => {
      const { session, run_id, phase, paused, halt, sealed, ...rest } = { ...WORLD, ...world };
      bridge.says("topo", rest, { kind: "snapshot" });
    },
    sent: Socket.last.sent,
  };
  Socket.last.listeners.open?.();
  bridge.opens(opening);
  return { bridge, ref, log: () => ref("elog").textContent };
}

const running = (run) => ({ phase: "running", run_id: run, demo: "one" });

/* Everything one run can leave on screen. */
function fill(bridge) {
  bridge.says("console", { vm: 0, text: "[VM 0] hello" });
  bridge.says("life", { event: "panic", message: "PANIC here" });
  bridge.says("life", { event: "waiting", stops: ["bind"] });
  bridge.says("trace", {
    span: { n: 7, from: 1, to: 9, freq_hz: 1000 }, command: { op: "mark", a: 7, b: 0, result: "full" },
  });
}

const left = ({ ref }) => ({
  card: ref("cards").textContent.match(/\d+줄/u)?.[0],
  banner: ref("banner").hidden ? "" : ref("banner").textContent,
  held: ref("tl-note").textContent,
  stop: ref("stop-note").hidden ? "" : ref("stop-note").textContent,
  verdict: ref("drive-note").textContent.match(/ · mark.*/u)?.[0] ?? "",
});

const FRESH = { card: "0줄", banner: "", held: "트레이스 대기", stop: "", verdict: "" };

describe("workbench page", () => {
  /* The strip asks again for as long as it follows; on a real clock the
     test process would never end. */
  beforeEach(() => {
    mock.timers.reset();
    mock.timers.enable({ apis: ["setTimeout"] });
    /* The board names every topic this small manifest leaves out. */
    mock.method(console, "error", () => {});
  });
  afterEach(() => mock.restoreAll());

  it("starts over with every run, however it learns of one", async () => {
    const ways = {
      "a launch it saw": ({ bridge }) => bridge.says("life", running(2)),
      "a launch it was away for": ({ bridge }) => bridge.opens({ ...running(2) }),
      "a new bridge": ({ bridge }) => bridge.opens({ session: "two" }),
      "a verify run": ({ bridge }) => bridge.says("life", { phase: "verifying", demo: "one" }),
    };
    for (const [how, happens] of Object.entries(ways)) {
      const kit = await page();
      kit.bridge.says("life", running(1));
      fill(kit.bridge);
      assert.notDeepEqual(left(kit), FRESH, "nothing was on screen to clear");
      happens(kit);
      assert.deepEqual(left(kit), FRESH, how);
    }
  });

  it("keeps the run on screen while its world is restated or its link drops", async () => {
    const kit = await page();
    kit.bridge.says("life", running(1));
    fill(kit.bridge);
    const before = left(kit);
    kit.bridge.world({ memory: { regimes: [] } });
    kit.bridge.opens(running(1));
    assert.deepEqual(left(kit), before);
  });

  it("keeps the memory map a page was opened with when the backlog restates the launch", async () => {
    const memory = { regimes: [{ id: "el2", label: "EL2 S1", role: "self", ground: "tables" }] };
    for (const phase of ["running", "replay"]) {
      const kit = await page({ phase, run_id: 3, memory });
      kit.bridge.says("life", running(3));
      assert.match(kit.ref("mmap-pick").textContent, /EL2 S1/u, phase);
    }
  });

  it("holds a request down until something answers it", async () => {
    const kit = await page();
    kit.ref("target").value = "one";
    const run = kit.ref("run");
    fire(run, "click");
    kit.bridge.world({ memory: { regimes: [] } });
    fire(run, "click");
    assert.equal(kit.bridge.sent.filter(({ topic }) => topic === "target").length, 1);
    kit.bridge.says("life", { event: "uplink-rejected", reason: "busy" });
    assert.equal(run.disabled, false);
  });

  it("offers next the machine another page launched", async () => {
    const catalog = ["one", "two"].map((name) => ({ id: name, name, variants: [] }));
    const kit = await page({ catalog });
    kit.bridge.world({ catalog, demo: "two" });
    kit.bridge.says("life", { ...running(1), demo: "two" });
    assert.equal(kit.ref("target").value, "two");
  });

  it("shows a recording's lifecycle without obeying it", async () => {
    const kit = await page({ phase: "replay", run_id: 3 });
    kit.bridge.says("life", running(3));
    kit.bridge.says("life", { event: "paused" });
    assert.equal(kit.ref("phase-text").textContent, "리플레이");
    assert.equal(kit.ref("step").disabled, true);
    assert.match(kit.log(), /실행 중 — one/u);
  });

  it("puts what the stop measured on the badge, the log and the stepper", async () => {
    const kit = await page();
    kit.bridge.says("life", running(1));
    kit.bridge.says("life", {
      event: "stopped",
      stop: { event: "bind", edge: EDGE.id, pc: "0x10", thread: "02", args: { lr: "0x3" } },
    });
    assert.match(kit.ref("wires").textContent, /trap — .*lr=0x3/u);
    assert.equal(kit.ref("phase-text").textContent, "정지 · bind");
    assert.equal(kit.ref("stop-note").textContent, "정지 · bind");
    assert.match(kit.log(), /정지 bind · thread 02 — lr=0x3/u);
    assert.equal(kit.ref("pause").textContent, "재개");
  });

  it("states a failure with its cause and never dimmed", async () => {
    const kit = await page();
    const said = {
      "task-failed": [{ error: "why" }, /why/u, "CRIT"],
      "recording-failed": [{ error: "disk full" }, /disk full/u, "CRIT"],
      "snapshot-unavailable": [{ error: "no symbol" }, /no symbol/u, "CRIT"],
      "stop-failed": [{ target: "one" }, /one/u, "WARN"],
      "verify-fail": [{ carried: 2, total: 5, failure: "timeout" }, /2\/5/u, "CRIT"],
      "never-heard-of": [{ reason: "something" }, /never-heard-of — something/u, "CRIT"],
    };
    for (const [event, [data, words, severity]] of Object.entries(said)) {
      kit.bridge.says("life", { event, ...data });
      const row = walk(kit.ref("elog")).findLast((node) => node.dataset.sev);
      assert.match(row.textContent, words, event);
      assert.equal(row.classes.has("dim"), false, event);
      assert.equal(row.dataset.sev, severity, event);
    }
  });

  it("hands one event to everything that reads it", async () => {
    const { bridge, ref, log } = await page();
    bridge.says("ev", { badge: "TRAP", severity: "INFO", message: "HVC taken" });
    assert.match(log(), /TRAP.*HVC taken/u);
    assert.match(ref("wires").textContent, /HVC taken/u);

    bridge.says("trace", { command: { op: "mark", a: 7, b: 0, result: "full" } });
    assert.match(ref("drive-note").textContent, /mark 7 → full/u);
    assert.ok(ref("drive-note").classes.has("bad"));
    assert.deepEqual(ref("stop-at").options.map((option) => option.value).filter(Boolean), ["bind"]);
  });

  it("switches the view slot to every tab the page offers", async () => {
    const { ref } = await page();
    for (const tab of globalThis.document.querySelectorAll(".vtab[data-view]")) {
      fire(tab, "click", gesture());
      assert.equal(tab.getAttribute("aria-selected"), "true");
      assert.equal([ref("board"), ref("mmap")].filter((node) => !node.hidden).length, 1);
    }
  });
});
