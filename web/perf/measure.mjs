/* What the workbench UI costs in a real browser: the page served unmodified,
   only `WebSocket` stubbed. Script and leftover style/layout are reported
   apart; `share` is cost times the real publish rate, as a fraction of one
   core. Prints JSON, and what counts as too slow is the caller's to say. */

import { createServer } from "node:http";
import { readFile } from "node:fs/promises";
import { text } from "node:stream/consumers";
import { extname, join, normalize } from "node:path";
import { fileURLToPath } from "node:url";

import { chromium } from "playwright";

import * as wire from "./session.mjs";

const UI = fileURLToPath(new URL("../workbench/", import.meta.url));
const TYPES = {
  ".html": "text/html; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".mjs": "text/javascript; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
};
/* One frame at 60Hz. A batch costing more than this cannot be absorbed
   between two paints, whatever else the page is doing. */
const FRAME_MS = 1000 / 60;

async function serve() {
  const server = createServer(async (request, response) => {
    const path = normalize(decodeURI(request.url.split("?")[0]));
    const file = join(UI, path === "/" ? "index.html" : path);
    try {
      const body = await readFile(file);
      response.writeHead(200, { "content-type": TYPES[extname(file)] ?? "text/plain" });
      response.end(body);
    } catch {
      response.writeHead(404).end("not found");
    }
  });
  await new Promise((ok) => server.listen(0, "127.0.0.1", ok));
  return { server, port: server.address().port };
}

/* The socket the page opens, answered from here. Installed before any
   module runs, so `net.mjs` connects to it as it would to a bridge. */
function harness() {
  class Socket {
    constructor() {
      this.readyState = 1;
      this.listeners = { open: [], message: [], close: [], error: [] };
      window.__socket = this;
      setTimeout(() => this.listeners.open.forEach((fn) => fn({})), 0);
    }

    addEventListener(type, fn) {
      (this.listeners[type] ??= []).push(fn);
    }

    /* The strip's questions, so that a window is answered to the one that asked for it. */
    send(payload) {
      const { topic, request_id } = JSON.parse(payload);
      if (topic === "trace") window.__asked = request_id;
    }

    close() {}
  }
  Socket.OPEN = 1;
  window.WebSocket = Socket;
  window.WebSocket.OPEN = 1;

  /* The receiver drops a sequence it has already seen, so a batch fed
     twice is a batch handled once. Each feed is renumbered and restamped
     the way a bridge numbers what it sends, which is also what keeps the
     clock, the log stamps and the cut moving. */
  window.__wire = { seq: 0, ts: 0 };
  window.__feed = (frames) => {
    for (const frame of frames) {
      if ("seq" in frame) frame.seq = window.__wire.seq += 1;
      frame.ts = window.__wire.ts += 1_000_000;
      if (frame.topic === "cursor") frame.data.wire = frame.ts - frame.data.back * 1_000_000;
    }
    const text = JSON.stringify(frames);
    for (const fn of window.__socket.listeners.message) fn({ data: text });
  };

  /* What drawing costs, which happens in the frame and not in the batch that asked for it. */
  const nextFrame = window.requestAnimationFrame.bind(window);
  window.__drawn = 0;
  window.requestAnimationFrame = (draw) => nextFrame((at) => {
    const started = performance.now();
    draw(at);
    window.__drawn += performance.now() - started;
  });

  /* A strip following drain after drain: `held` of them to fill what it shows, then the ones measured. It asks
     by its own timer, so every answer waits for its question. */
  window.__follow = async ({ summary, window: answer }, held, samples) => {
    const { from: first, to } = answer.data.window;
    const width = to - first + 1;
    const script = [];
    const render = [];
    for (let round = 0; round < held + samples; round += 1) {
      const from = first + round * width;
      const span = { ...summary.data.span, to: from + width - 1 };
      summary.data.span = span;
      window.__asked = null;
      window.__feed([summary]);
      while (!window.__asked) await new Promise((ok) => setTimeout(ok, 5));
      Object.assign(answer, { reply_to: window.__asked });
      Object.assign(answer.data, { span, window: { ...answer.data.window, from, to: span.to } });
      if (round) answer.data.cols.b = answer.data.cols.b.map((since) => since && since + width);
      window.__drawn = 0;
      const started = performance.now();
      window.__feed([answer]);
      const fed = performance.now();
      void document.body.offsetHeight;
      const laid = performance.now() - fed;
      await new Promise((ok) => nextFrame(() => setTimeout(ok, 0)));
      if (round < held) continue;
      script.push(fed - started);
      render.push(laid + window.__drawn);
    }
    const median = (values) => values.sort((a, b) => a - b)[values.length >> 1];
    return { script: median(script), render: median(render) };
  };

  /* The browser's own view of main-thread blocking, so a scenario that
     stalls is reported as a stall and not only as a median. */
  window.__long = [];
  new PerformanceObserver((list) => {
    for (const entry of list.getEntries()) window.__long.push(Math.round(entry.duration));
  }).observe({ entryTypes: ["longtask"] });

  /* Timed in the page: a round trip per sample would measure the driver.
     The two halves are separated by forcing the layout the batch left
     pending — that work is the batch's, and letting whatever paints next
     absorb it is how it stays hidden. */
  window.__measure = (batches, warm, samples) => {
    const pick = (index) => batches[index % batches.length];

    for (let index = 0; index < warm; index += 1) window.__feed(pick(index));
    const script = [];
    const render = [];
    for (let index = 0; index < samples; index += 1) {
      const started = performance.now();
      window.__feed(pick(warm + index));
      const fed = performance.now();
      void document.body.offsetHeight;
      render.push(performance.now() - fed);
      script.push(fed - started);
    }
    const median = (values) => values.sort((a, b) => a - b)[values.length >> 1];
    return { script: median(script), render: median(render) };
  };
}

/* Wire events worth timing, each named for what causes it. `rate` is how
   often the bridge publishes it — from the observation manifest, or the
   protocol's flush window for what the machine emits. */
function scenarios() {
  const rated = (hz) => wire.topics().filter((topic) => wire.rate(topic) === hz);
  const drain = wire.traceDrain(2048);
  const flush = [
    ...wire.consoleLines(40),
    ...wire.events(10),
    ...wire.tick([...rated(20), ...rated(10)]),
    drain.summary,
  ];
  return [
    { name: "console-burst", rate: 20,
      what: "a boot burst: 200 console lines in one flush window",
      batches: [wire.consoleLines(200)] },
    { name: "event-burst", rate: 20,
      what: "50 classified events — log rows and the paths they light",
      batches: [wire.events(50)] },
    { name: "snapshot-20hz", rate: 20,
      what: "the S-layer topics that publish twenty times a second",
      batches: [wire.tick(rated(20))] },
    { name: "snapshot-all", rate: 2,
      what: "every observed topic in one tick, as a stop publishes them",
      batches: [wire.tick(wire.topics())] },
    { name: "busy-window", rate: 20,
      what: "one flush of a running machine: output, events, readings and a drain together",
      batches: [flush] },
    { name: "cursor-step", rate: 20,
      what: "the replay cursor moving one mark: both logs re-cut",
      /* Back and forth over the busy window's flushes, whose rows are the newest in both logs. */
      batches: [1, 2, 3, 4, 3, 2].map((flushes) => [wire.cursor(flushes * flush.length)]) },
  ];
}

/* A session that has been running a while: the board built and both logs filled past their caps on purpose, so every
   scenario measures the steady state rather than whatever ran before it. */
const OVER_CAP = 8000;

function session() {
  return [
    wire.topology(),
    wire.life({ phase: "running", run_id: 1, demo: "07-shm" }),
    wire.life({ event: "booted" }),
    ...wire.consoleLines(OVER_CAP),
    ...wire.events(OVER_CAP),
    ...Object.entries(wire.readings()).map(([topic, value]) => wire.snapshot(topic, value)),
    wire.traceDrain(2048).summary,
  ];
}

/* Staging leaves deferred work behind, and a scenario measured while it
   lands times the staging instead of itself. Waited out by the long
   tasks it raises rather than by a constant, which stops being enough
   without saying so as the world grows. */
async function quiet(page, still = 300, cap = 30_000) {
  const until = Date.now() + cap;
  for (;;) {
    const seen = await page.evaluate(() => window.__long.length);
    await page.waitForTimeout(still);
    const now = await page.evaluate(() => window.__long.length);
    if (now === seen || Date.now() > until) return;
  }
}

function report({ name, what, rate = null, once = false, samples, result, long = [] }) {
  const total = result.script + result.render;
  return {
    name,
    what,
    rate_hz: rate,
    once,
    samples,
    script_ms: Number(result.script.toFixed(2)),
    render_ms: Number(result.render.toFixed(2)),
    total_ms: Number(total.toFixed(2)),
    budget_ms: Number(FRAME_MS.toFixed(2)),
    /* Of one core, at the rate this batch really arrives. */
    share: rate ? Number(((total * rate) / 1000).toFixed(3)) : null,
    longtasks: long.length,
    worst_longtask_ms: long.length ? Math.max(...long) : 0,
  };
}

async function main() {
  const samples = Number(process.argv[2] ?? 21);
  /* The observation manifest, from the caller that owns it. */
  wire.install(JSON.parse(await text(process.stdin)));
  const warm = Math.max(3, Math.round(samples / 3));
  const { server, port } = await serve();
  const browser = await chromium.launch({ args: ["--no-sandbox", "--disable-gpu"] });
  const faults = [];
  const open = async () => {
    const page = await browser.newPage({ viewport: { width: 1600, height: 1000 } });
    page.on("pageerror", (error) => faults.push(`pageerror: ${error.message}`));
    page.on("console", (message) => {
      if (message.type() === "error") faults.push(`console: ${message.text()}`);
    });
    await page.addInitScript(harness);
    await page.goto(`http://127.0.0.1:${port}/index.html`);
    await page.waitForFunction(() => window.__socket?.listeners.message.length > 0);
    return page;
  };

  /* The first topology a reader ever gets, on a page that has drawn
     nothing. Measured on fresh pages rather than by re-feeding one: the
     views recognise a topology they already hold and rebuild nothing,
     which is correct of them and useless here. */
  const opening = [];
  const first = [wire.topology(), wire.life({ phase: "running", run_id: 1, demo: "07-shm" })];
  for (let round = 0; round < 5; round += 1) {
    const page = await open();
    opening.push(await page.evaluate((frames) => {
      const started = performance.now();
      window.__feed(frames);
      const fed = performance.now();
      void document.body.offsetHeight;
      return { script: fed - started, render: performance.now() - fed };
    }, first));
    await page.close();
  }
  opening.sort((a, b) => a.script + a.render - (b.script + b.render));
  const measured = [
    report({
      name: "connect",
      what: "the first topology: board, cards, rail, panels and controls built",
      once: true,
      samples: opening.length,
      result: opening[opening.length >> 1],
    }),
  ];

  /* The memory view with an answered walk on screen, moved by S-layer frames.
     Run on fresh pages: the shared page never gets a probe answer. What is measured is an S-layer
     frame after the answer, which must not rebuild the walk the answer drew. */
  const walking = [];
  const walkFrames = [
    wire.topology(),
    wire.life({ phase: "running", run_id: 1, demo: "07-shm" }),
    wire.memoryAnswer(),
  ];
  for (let round = 0; round < 5; round += 1) {
    const page = await open();
    await page.evaluate((frames) => window.__feed(frames), walkFrames);
    await page.click(".vtab[data-view=memory]");
    await quiet(page);
    walking.push(await page.evaluate(
      ({ batches, warm: w, samples: n }) => window.__measure(batches, w, n),
      { batches: [[wire.syncedTick()]], warm, samples },
    ));
    await page.close();
  }
  walking.sort((a, b) => a.script + a.render - (b.script + b.render));
  measured.push(report({
    name: "memory-walk",
    what: "a reader's walk on screen, moved by the stamp topic at its rate",
    rate: 10,
    samples: walking.length,
    result: walking[walking.length >> 1],
  }));

  /* The strip on a page of its own, at the most records a second a demo has been seen to make. */
  const strip = await open();
  await strip.evaluate((frames) => window.__feed(frames), first);
  await quiet(strip);
  measured.push(report({
    name: "trace-follow",
    what: "a quarter second at 20 000 records a second, answered and drawn with the five seconds before it",
    rate: 4,
    samples,
    result: await strip.evaluate(
      ({ drain, held, samples: n }) => window.__follow(drain, held, n),
      { drain: wire.traceDrain(5000, 50), held: 20, samples },
    ),
    long: await strip.evaluate(() => window.__long),
  }));
  await strip.close();

  const page = await open();
  await page.evaluate((frames) => window.__feed(frames), session());
  await quiet(page);
  for (const scenario of scenarios()) {
    const before = await page.evaluate(() => window.__long.length);
    const result = await page.evaluate(
      ({ batches, warm: w, samples: n }) => window.__measure(batches, w, n),
      { batches: scenario.batches, warm, samples },
    );
    const long = await page.evaluate((n) => window.__long.slice(n), before);
    measured.push(report({ ...scenario, samples, result, long }));
  }

  const version = browser.version();
  await browser.close();
  server.close();
  process.stdout.write(
    `${JSON.stringify({ browser: `chromium ${version}`, samples, faults, scenarios: measured }, null, 1)}\n`,
  );
  return faults.length ? 1 : 0;
}

process.exitCode = await main();
