/* The page as it ships: its own document, its own composition root, and a
   socket the test speaks the bridge's half of. What is held here is what no
   single view can show — which of them hears a frame, and what one run's end
   leaves on screen. */

import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { beforeEach, describe, it, mock } from "node:test";

import { PROTOCOL_VERSION } from "../workbench/js/net.mjs";
import { bubble, find, findAll, fire, gesture, installPage, resized, visible, walk } from "./dom.mjs";
import { NAMED } from "./fed.mjs";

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

const EDGE = { id: "trap", from: "band:el1", to: "band:el2", layer: "el2", label: "trap", grade: "console", badges: ["TRAP"] };
/* The session as the bridge states it, whole, with nothing launched. */
const IDLE = { phase: "idle", code: null, run_id: 0, booted: false, halted: false, panic: "", rest: null, hold: null, can: ["launch", "stop"] };
/* What the bridge would take, where a test is about more than the resting machine. */
const FREE = ["launch", "stop", "input", "inspect", "advance"];
/* One reading for each drawer, and what the board, the cards and the console go by. */
const READINGS = {
  "sched.slots": ["On", "Off"],
  "vgic.capacity": 4,
  "timer.cntvoff": ["0x1000"],
  "ctx.trap": [{ ctx: { elr: "0x9000000" } }],
  "ivc.page": { ring0: { widx: "0x5", ridx: "0x2", used: 3, tail: 2, slots: ["0x0"] } },
  "smp.claim": [{ phase: 0, stop: false, on: true, epoch: 1, by: "boot" }],
  "dev.watchdog": [7],
  "dev.focus": 0,
  "vm.generation": [1],
  "smmu.stream": [{ stream: 5, state: "translate", vmid: 1, root: "0x1000" }],
};
const reading = (values) => [{ values, ts: 4_000_000 }, { kind: "snapshot", src: "S" }];

const WORLD = {
  board: { name: "qemu-virt", cpus: 1, max_guests: 4, vcpu_stride: 4, blocks: [], edges: [EDGE], regions: { pa: [], ipa: [] } },
  observations: Object.fromEntries(NAMED.map((topic) => [topic, { rate: 10 }])),
  guests: [{ slot: 0, name: "linux", vcpus: 1, uart: "vuart" }],
  taxonomy: { badges: [] }, timers: {}, limits: { steps: 100, buckets: 64, restarts: 3 },
  stops: [{ id: "bind", code: 1, edge: "trap", label: "bind", stop: true }],
  catalog: [{ id: "01", name: "one", variants: [] }],
  command: { period_us: 250, slots: 8, ops: [{ name: "mark", label: "표식", action: "표식", args: [] }] },
};

let loads = 0;

/* One fresh page, connected, and the bridge's hand on its socket. `now` is the session it opens on. */
async function page(now = {}, world = {}) {
  const document = installPage(HTML);
  globalThis.WebSocket = Socket;
  await import(`../workbench/js/main.mjs?load=${(loads += 1)}`);
  let seq = 0;
  let ts = 0;
  const stamp = (frame) => ({ v: PROTOCOL_VERSION, ts: (ts += 1000), kind: "event", src: "bridge", ...frame });
  const ref = (id) => document.getElementById(id);
  const deliver = (...frames) => {
    Socket.last.listeners.message({ data: JSON.stringify(frames.map(stamp)) });
    /* The receiver reports a handler that threw and goes on, which is right
       on the page and would hide the fault here. */
    assert.notEqual(ref("conn").dataset.tone, "crit", ref("elog").textContent);
  };
  let session = IDLE;
  const bridge = {
    opens: (next = {}, restated = {}, token = "one") => {
      session = { ...IDLE, ...next };
      deliver({
        as_of: seq, topic: "topo", kind: "snapshot", data: { ...WORLD, ...restated, bridge: token, session },
      });
    },
    /* A broadcast, or the answer to the request that `extra` names. */
    says: (topic, data, extra = {}) => deliver({ ...(extra.reply_to ? {} : { seq: (seq += 1) }), topic, data, ...extra }),
    world: (restated) => bridge.says("topo", { ...WORLD, ...restated }, { kind: "snapshot" }),
    /* What changed, said the way the bridge does: the whole of it. */
    is: (changed) => {
      session = { ...session, ...changed };
      bridge.says("session", session, { kind: "snapshot" });
    },
    launches: (run, phase = "running") => {
      bridge.says("life", { phase, run_id: run, demo: "one" });
      bridge.is({ ...IDLE, phase, run_id: run, can: phase === "running" ? FREE : ["stop"] });
    },
    sent: Socket.last.sent,
  };
  Socket.last.listeners.open?.();
  bridge.opens(now, world);
  return { bridge, ref, log: () => ref("elog").textContent };
}

const running = (run) => ({ phase: "running", run_id: run, can: FREE });

/* Everything one run can leave on screen. */
function fill(bridge) {
  bridge.says("console", { vm: 0, text: "[VM 0] hello" });
  bridge.is({ panic: "PANIC here" });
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
  /* The strip asks again for as long as it follows; with a timer that
     fires the test process would never end. */
  beforeEach(() => {
    mock.restoreAll();
    mock.method(globalThis, "setTimeout", () => 0);
    /* A view that fails to draw says so here and the page goes on. */
    mock.method(console, "error", (...said) => assert.fail(said.join(" ")));
  });

  it("starts over with every run, however it learns of one", async () => {
    const ways = {
      "a launch it saw": ({ bridge }) => bridge.launches(2),
      "a launch it was away for": ({ bridge }) => bridge.opens(running(2)),
      "a new bridge": ({ bridge }) => bridge.opens(running(1), {}, "two"),
      "a verify run": ({ bridge }) => bridge.launches(2, "verifying"),
    };
    for (const [how, happens] of Object.entries(ways)) {
      const kit = await page();
      kit.bridge.launches(1);
      fill(kit.bridge);
      assert.notDeepEqual(left(kit), FRESH, "nothing was on screen to clear");
      happens(kit);
      assert.deepEqual(left(kit), FRESH, how);
    }
  });

  it("keeps nothing a bridge said once another one answers", async () => {
    const { bridge, ref, log } = await page(running(1));
    const lines = () => ref("logs").textContent;
    bridge.says("console", { vm: 0, text: "[VM 0] hello" });
    bridge.says("ev", { badge: "TRAP", severity: "INFO", message: "a trap of that run", fields: {} });
    bridge.says("trace", { span: { n: 7, from: 1, to: 9, freq_hz: 1000 }, dropped: 5 });
    assert.match(lines(), /hello/u);
    assert.match(log(), /a trap of that run/u);
    assert.equal(ref("loss").hidden, false);
    assert.match(ref("cards").textContent, /linux/u);
    bridge.opens({}, { guests: [] }, "two");
    assert.doesNotMatch(lines(), /hello/u);
    assert.doesNotMatch(log(), /a trap of that run/u);
    assert.equal(ref("loss").hidden, true);
    assert.doesNotMatch(ref("cards").textContent, /linux/u);
  });

  it("keeps the run on screen while its world is restated or its link drops", async () => {
    const kit = await page();
    kit.bridge.launches(1);
    fill(kit.bridge);
    const before = left(kit);
    kit.bridge.world({ memory: { regimes: [] } });
    kit.bridge.opens({ ...running(1), panic: "PANIC here" });
    assert.deepEqual(left(kit), before);
  });

  it("keeps the memory map a page was opened with when the log restates the launch", async () => {
    const memory = { regimes: [{ id: "el2", label: "EL2 S1", role: "self", ground: "tables" }] };
    for (const phase of ["running", "replay"]) {
      const kit = await page({ phase, run_id: 3 }, { memory });
      kit.bridge.says("life", { ...running(3), demo: "one" });
      assert.match(kit.ref("mmap-pick").textContent, /EL2 S1/u, phase);
    }
  });

  it("puts a command on a VM on that VM's card, and moves it with the guests", async () => {
    const args = [{ kind: "vm", lo: 0, hi: 3, default: 0, free: false }];
    const command = { ...WORLD.command, ops: [{ name: "stop", args }] };
    const { bridge, ref } = await page(running(1), { command });
    const press = () => {
      const [button, ...more] = walk(ref("cards")).filter((node) => node.tagName === "BUTTON");
      assert.equal(more.length, 0);
      fire(button, "click");
      return bridge.sent.filter(({ topic }) => topic === "cmd").at(-1).data;
    };
    assert.deepEqual(press(), { op: "stop", a: 0, b: 0 });
    bridge.world({ command, guests: [{ slot: 2, name: "other", vcpus: 1 }] });
    assert.deepEqual(press(), { op: "stop", a: 2, b: 0 });
  });

  it("draws a path in the layer the bridge gives it", async () => {
    const { ref } = await page();
    const paths = walk(ref("wires")).filter((node) => node.getAttribute("class") === `edge ${EDGE.grade}`);
    assert.deepEqual(paths.map((line) => line.dataset.layer), [EDGE.layer]);
  });

  it("redraws the path the bridge grades anew, and leaves what the reader was typing", async () => {
    const args = [{ kind: "plain", lo: 32, hi: 63, default: 32, free: false }];
    const command = { ...WORLD.command, ops: [{ name: "spi", args }] };
    const { bridge, ref } = await page(running(1), { command });
    const typed = () => find(ref("drive"), "dnum");
    typed().value = "40";
    bridge.world({ command, board: { ...WORLD.board, edges: [{ ...EDGE, grade: "direct" }] } });
    assert.ok(walk(ref("wires")).some((node) => node.getAttribute("class") === "edge direct"));
    assert.equal(typed().value, "40");
  });

  /* What a page shows and offers, however it came to hear of it. */
  const facts = ({ ref }) => ({
    badge: ref("phase-text").textContent, tone: ref("phase").dataset.tone, booted: !ref("boot").hidden,
    banner: ref("banner").hidden ? "" : ref("banner").textContent,
    controls: ["run", "pause", "step", "abort", "cin-text"].map((id) => [id, ref(id).textContent, ref(id).disabled, ref(id).hidden]),
  });

  it("says the same to a page that watched and to one that just joined", async () => {
    const seen = {
      "실행 중": ["live", {}],
      "정지 · bind": ["held", { booted: true, rest: "bind", can: ["launch", "stop", "inspect", "advance"] }],
      "일시정지 (H)": ["held", { rest: "", hold: "step", can: ["launch", "stop", "abort"] }],
      "게스트 종료 — 머신 유지": ["idle", { booted: true, halted: true }],
      "종료 (code=3)": ["idle", { phase: "exited", code: 3, panic: "PANIC here", can: ["launch", "stop"] }],
      "빌드 중": ["busy", { phase: "building", booted: true, can: ["stop"] }],
    };
    for (const [badge, [tone, now]] of Object.entries(seen)) {
      const watched = await page();
      watched.bridge.launches(1);
      watched.bridge.is(now);
      const shown = facts(watched);
      assert.deepEqual([shown.badge, shown.tone], [badge, tone]);
      assert.equal(shown.booted, Boolean(now.booted) && now.phase !== "building", badge);
      assert.deepEqual(facts(await page({ ...running(1), ...now })), shown, badge);
    }
  });

  it("shows what a stop moved only until the machine runs again, joined late or not", async () => {
    const { bridge, ref } = await page(running(1));
    const moved = () => findAll(ref("panel-tabs"), "moved").length;
    const stop = () => bridge.says("sysreg", { values: { 0: { pc: "0x1004" } }, changed: { 0: { pc: true } } }, { kind: "snapshot" });
    stop();
    assert.ok(moved() > 0, "nothing on screen says what moved");
    for (const event of [{ event: "resumed" }, { event: "armed", stops: ["bind"] }]) {
      stop();
      bridge.says("life", event);
      assert.equal(moved(), 0, event.event);
    }
  });

  it("still says the guests ended after a pause over them", async () => {
    const { bridge, ref } = await page(running(1));
    bridge.is({ halted: true });
    bridge.is({ rest: "" });
    bridge.is({ rest: null });
    assert.equal(ref("phase-text").textContent, "게스트 종료 — 머신 유지");
  });

  it("holds a request down until something answers it", async () => {
    const kit = await page();
    kit.ref("target").value = "one";
    const run = kit.ref("run");
    fire(run, "click");
    kit.bridge.world({ memory: { regimes: [] } });
    fire(run, "click");
    const [asked, ...again] = kit.bridge.sent.filter(({ topic }) => topic === "target");
    assert.deepEqual(again, []);
    const refuses = (of) => kit.bridge.says("life", { event: "uplink-rejected", reason: "busy" }, of);
    for (const other of [{}, { reply_to: `${asked.request_id}9` }]) refuses(other);
    assert.equal(run.disabled, true, "a refusal of another request, or of nobody's, answered this one");
    refuses({ reply_to: asked.request_id });
    assert.equal(run.disabled, false);
  });

  it("says why a command was refused beside the button that sent it", async () => {
    const { bridge, ref, log } = await page(running(1));
    fire(find(ref("drive"), "btn"), "click");
    const { topic, request_id: mine } = bridge.sent.at(-1);
    assert.equal(topic, "cmd");
    bridge.says("life", { event: "uplink-rejected", reason: "cmd: EL2 took nothing" }, { reply_to: mine });
    assert.match(ref("drive-note").textContent, /거절 — cmd: EL2 took nothing$/u);
    assert.match(log(), /EL2 took nothing/u);
  });

  it("says why a step was refused in place of the step under way, and gives the button back", async () => {
    const { bridge, ref } = await page(running(1));
    fire(ref("step"), "click");
    assert.match(ref("stop-note").textContent, /명령 진행 중$/u);
    assert.equal(ref("step").disabled, true);
    const { request_id: mine } = bridge.sent.at(-1);
    bridge.says("life", { event: "uplink-rejected", reason: "halt: machine is running" }, { reply_to: mine });
    assert.equal(ref("stop-note").textContent, "거절 — halt: machine is running");
    assert.equal(ref("step").disabled, false);
  });

  it("sends one 일시정지 for two presses", async () => {
    const { bridge, ref } = await page(running(1));
    for (let press = 0; press < 2; press += 1) fire(ref("pause"), "click");
    assert.equal(bridge.sent.filter(({ topic }) => topic === "halt").length, 1);
    bridge.is({ rest: "" });
    assert.equal(ref("pause").disabled, false);
  });

  it("offers next the machine another page launched", async () => {
    const catalog = ["one", "two"].map((name) => ({ id: name, name, variants: [] }));
    const kit = await page({}, { catalog });
    kit.bridge.world({ catalog, demo: "two" });
    kit.bridge.launches(1);
    assert.equal(kit.ref("target").value, "two");
  });

  it("shows a recording's lifecycle without obeying it", async () => {
    const catalog = ["one", "two"].map((name) => ({ id: name, name, variants: [] }));
    const kit = await page({ phase: "replay", run_id: 3, can: ["seek"], panic: "PANIC here" }, { catalog, demo: "two" });
    kit.bridge.says("life", { ...running(3), demo: "two" });
    kit.bridge.says("life", { event: "paused" });
    assert.equal(kit.ref("target").value, "one", "a run read back is no launch to repeat");
    assert.equal(kit.ref("phase-text").textContent, "리플레이");
    assert.match(kit.ref("banner").textContent, /PANIC here/u);
    assert.equal(kit.ref("step").disabled, true);
    assert.match(kit.log(), /실행 중 — two/u);
  });

  it("puts what the stop measured on the badge, the log and the stepper", async () => {
    const kit = await page();
    kit.bridge.launches(1);
    kit.bridge.is({ rest: "bind" });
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

  const wire = (ref) => walk(ref("wires")).find((node) => node.dataset.edge === "trap");
  const chips = (ref) => walk(ref("filters")).filter((node) => node.classes.has("narrowed"));

  it("focuses a path, tours it, and lets go of both", async () => {
    const { bridge, ref } = await page({}, { taxonomy: { badges: [{ name: "TRAP", layer: "el2" }, { name: "GIC", layer: "ic" }] } });
    bridge.says("trace", { span: { n: 3, from: 1, to: 9, freq_hz: 1000 } });
    bubble(wire(ref), "click");
    assert.ok(ref("bands").classes.has("focusing"), "the click that focused the path let it go again");
    assert.match(ref("tl-sel").textContent, /투어/u);
    assert.ok(chips(ref).length);

    bubble(ref("bands"), "keydown", { key: "Escape" });
    assert.equal(ref("bands").classes.has("focusing"), false);
    assert.equal(chips(ref).length, 0);

    /* So does the log's own way back to every badge. */
    bubble(wire(ref), "click");
    bubble(ref("ev-all"), "click");
    assert.equal(ref("bands").classes.has("focusing"), false);
    assert.equal(chips(ref).length, 0);

    /* A board rebuilt under a focus takes the narrowed log with it. */
    bubble(wire(ref), "click");
    bridge.world({ guests: [{ slot: 1, name: "other", vcpus: 1 }] });
    assert.equal(chips(ref).length, 0);
  });

  it("keeps the strip's buttons saying what the strip does", async () => {
    const { bridge, ref } = await page();
    const on = (id) => ref(id).getAttribute("aria-pressed") === "true";
    bridge.launches(1);
    fire(ref("tl-play"), "click");
    assert.deepEqual([on("tl-play"), on("tl-follow")], [true, false]);
    fire(ref("tl-follow"), "click");
    assert.deepEqual([on("tl-play"), on("tl-follow")], [false, true]);
    fire(ref("tl-play"), "click");
    bridge.launches(2);
    assert.deepEqual([on("tl-play"), on("tl-follow")], [false, true]);
  });

  it("opens a recording on all of it", async () => {
    const waiting = [];
    mock.method(globalThis, "setTimeout", (act) => waiting.push(act));
    const { bridge, ref } = await page({ phase: "replay", run_id: 3, can: ["seek"] });
    bridge.says("life", { ...running(3), demo: "one" });
    bridge.says("trace", { span: { n: 7, from: 1, to: 9, freq_hz: 1000 } });
    for (const act of waiting.splice(0)) act();
    const asked = bridge.sent.filter(({ topic }) => topic === "trace").map(({ data }) => data);
    assert.deepEqual(asked, [{ op: "window", from: 1, to: 9, buckets: 64 }]);
    assert.equal(ref("tl-follow").disabled, true);
  });

  it("says what a picked mark holds in the bridge's words", async () => {
    const waiting = [];
    mock.method(globalThis, "setTimeout", (act) => waiting.push(act));
    const { bridge, ref } = await page(running(1));
    const last = (topic) => bridge.sent.filter((sent) => sent.topic === topic).at(-1);
    const answers = (topic, data) => bridge.says(topic, data, { kind: "snapshot", reply_to: last(topic).request_id });
    bridge.says("trace", { span: { n: 1, from: 1, to: 9, freq_hz: 1000 } });
    for (const act of waiting.splice(0)) act();
    const { from, to } = last("trace").data;
    answers("trace", { window: { from, to, n: 1 }, cols: { ts: [4], code: [1], cpu: [0], start: [null], end: [null] } });
    fire(ref("tl-next"), "click");
    assert.deepEqual(last("records").data, { from: from + 4, to: from + 4 });
    answers("records", { records: [{ event: "bind", cpu: 0, ts: from + 4, vm: 1, address: "0xffff800012345678" }] });
    assert.match(ref("tl-sel").textContent, /^bind .* vm=1 address=0xffff800012345678$/u);
  });

  it("returns every view to the moment a replay is pointed at", async () => {
    const memory = { regimes: [{ id: "el2", label: "EL2 S1", role: "self", ground: "live", root: "0x1000" }] };
    const { bridge, ref } = await page({ phase: "replay", run_id: 3, can: ["seek"] }, { memory });
    for (const tab of ref("panel-tabs").children) {
      if (tab.getAttribute("aria-pressed") === "false") fire(tab, "click");
    }
    const [{ request_id: mine }] = bridge.sent; /* the bridge answers only a page that asked */
    bridge.says("probe", { regime: "el2", ground: "live", root: "0x1000", root_age: null, tree: null, isolation: null,
      probe: null, moving: null, through: null, beside: [] }, { reply_to: mine });
    const shown = () => ["bands", "panels", "mmap"].map((id) => ref(id).children.map(visible).join(""));
    const unread = shown();
    for (const [topic, values] of Object.entries(READINGS)) {
      const [data, said] = reading(values);
      bridge.says(topic, data, { ...said, reply_to: mine });
    }
    shown().forEach((text, at) => assert.notEqual(text, unread[at]));
    bridge.says("cursor", { ts: 1, wire: 1, unread: Object.keys(READINGS) });
    assert.deepEqual(shown(), unread);
  });

  it("hides from both logs what a replay's cursor has not reached", async () => {
    const { bridge, ref } = await page({ phase: "replay", run_id: 3, can: ["seek"] });
    const logged = () => ["logs", "elog"].map((id) => ref(id).children.map(visible).join(""));
    bridge.says("console", { vm: 0, text: "[VM 0] hello" });
    bridge.says("ev", { badge: "TRAP", severity: "INFO", message: "a trap of that run", fields: {} });
    logged().forEach((text, at) => assert.match(text, [/hello/u, /a trap of that run/u][at]));
    bridge.says("cursor", { ts: 1, wire: 1, unread: [] });
    logged().forEach((text) => assert.doesNotMatch(text, /hello|a trap of that run/u));
  });

  it("lights a path for a reading that arrived, and not for one a cursor returned to or one drawn again", async () => {
    const poll = { ...EDGE, id: "mail", grade: "poll", badges: [], topic: "smp.mail" };
    const memory = { regimes: [{ id: "el2", label: "EL2 S1", role: "self", ground: "live", root: "0x1000" }] };
    const { bridge, ref } = await page({ phase: "replay", run_id: 3, can: ["seek"] }, {
      board: { ...WORLD.board, edges: [poll] }, memory,
    });
    const [{ request_id: mine }] = bridge.sent; /* the bridge answers only a page that asked */
    const lit = () => walk(ref("wires")).filter(({ classList }) => classList.contains("lit-a") || classList.contains("lit-b"));
    const [data, said] = reading([{ req: { count: 1 } }]);
    bridge.says("smp.mail", data, said);
    assert.equal(lit().length, 1);

    for (const line of lit()) line.classList.remove("lit-a", "lit-b"); /* its pulse has ended */
    bridge.says("trace", { span: { n: 1, from: 1, to: 9, freq_hz: 1000 } }); /* the clock: every topic is drawn again */
    bridge.says("smp.mail", data, { ...said, reply_to: mine }); /* the reading at a cursor */
    bridge.says("cursor", { ts: 1, wire: 1, unread: ["smp.mail"] });
    assert.deepEqual(lit(), []);
  });

  it("reads ticks as time once this run's drains say the counter's rate", async () => {
    const observations = { ...WORLD.observations, "sched.slice": { durations: [""] } };
    const { bridge, ref } = await page(running(1), { observations });
    const says = () => bridge.says("sched.slice", { values: 10_000 }, { kind: "snapshot", src: "S" });
    says();
    assert.match(ref("panels").textContent, /slice: 10000/u);
    bridge.says("trace", { span: { n: 1, from: 1, to: 9, freq_hz: 1e6 } });
    assert.match(ref("panels").textContent, /slice: 10\.0ms/u);

    /* The next machine's clock is its own to say, as a page opened on it would have it. */
    bridge.is(running(2));
    says();
    assert.match(ref("panels").textContent, /slice: 10000/u);
  });

  it("lets a time on screen pass while its own topic says nothing", async () => {
    const observations = { ...WORLD.observations, "sched.cpu": { stamps: ["since"] } };
    const { bridge, ref } = await page(running(1), { observations });
    const says = (topic, ts, values) => bridge.says(topic, { ts, values }, { kind: "snapshot", src: "S" });
    bridge.says("trace", { span: { n: 1, from: 1, to: 9, freq_hz: 1e6 } });
    says("sched.cpu", 5000, [{ current: 0, since: 1000 }]);
    assert.match(ref("panels").textContent, /4\.0ms 전/u);
    says("smp.online", 9000, [true]);
    assert.match(ref("panels").textContent, /8\.0ms 전/u);
  });

  /* A view draws as it is told, so one told before the values were let go would show the last run's. */
  it("never draws the last run's readings beside the next run", async () => {
    const { bridge, ref } = await page(running(1));
    for (const tab of ref("panel-tabs").children) if (tab.getAttribute("aria-pressed") === "false") fire(tab, "click");
    const empty = ref("panels").textContent;
    const blank = ref("cards").textContent;
    const prompt = ref("cin-text").placeholder;
    for (const [topic, values] of Object.entries(READINGS)) bridge.says(topic, ...reading(values));
    assert.notEqual(ref("panels").textContent, empty);
    assert.notEqual(ref("cards").textContent, blank);
    assert.match(ref("cin-text").placeholder, /^\[vm0 · /u);

    /* The run changes and nothing settles after it: what is on screen is what the change itself drew. */
    let drew = null;
    const proto = Object.getPrototypeOf(ref("panels"));
    const { append } = proto;
    proto.append = function spied(...nodes) {
      if (nodes.some((node) => /^src S/u.test(node?.textContent ?? ""))) drew = nodes[0].textContent;
      return append.apply(this, nodes);
    };
    try {
      bridge.is(running(2));
    } finally {
      proto.append = append;
    }
    assert.equal(drew, null, "a drawer was drawn from the run that had ended");
    assert.equal(ref("panels").textContent, empty);
    assert.equal(ref("cards").textContent, blank);
    assert.equal(ref("cin-text").placeholder, prompt);
  });

  it("takes a pointer that is not set yet in every drawer", async () => {
    const { bridge, ref } = await page(running(1));
    for (const tab of ref("panel-tabs").children) if (tab.getAttribute("aria-pressed") === "false") fire(tab, "click");
    for (const topic of Object.keys(READINGS)) bridge.says(topic, ...reading(null));
    for (const [topic, values] of Object.entries(READINGS)) bridge.says(topic, ...reading(values));
    assert.match(ref("panels").textContent, /0x9000000/u);
  });

  it("switches the view slot to every tab the page offers, and stays as tall", async () => {
    globalThis.innerHeight = 1080;
    const { ref } = await page(running(1));
    const [column, header, bands] = [ref("view").parentElement, ref("view-h"), ref("bands")];
    const tall = () => ref("view").style.getPropertyValue("--wb-view");
    column.rect.height = 1000;
    header.rect.height = 40;
    bands.scrollHeight = 300;
    resized(bands);
    resized(column);
    const before = tall();
    assert.equal(before, "340px");
    for (const tab of globalThis.document.querySelectorAll(".vtab[data-view]")) {
      fire(tab, "click", gesture());
      assert.equal(tab.getAttribute("aria-selected"), "true");
      assert.equal([ref("board"), ref("mmap")].filter((node) => !node.hidden).length, 1);
      bands.scrollHeight = ref("board").hidden ? 0 : 300; /* what a browser says of a node out of sight */
      resized(header);
      assert.equal(tall(), before);
    }
  });
});
