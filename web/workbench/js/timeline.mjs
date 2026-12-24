/* The time axis: what the firmware recorded, in the order it happened.
 *
 * Drawn on a canvas, which costs one size query and no layout, from records
 * held here: the canvas is output, never storage.
 */

import { blend, micros } from "./format.mjs";

/* How often following asks for what has arrived since last time. */
const FOLLOW_MS = 250;
/* The most records or columns one answer carries. The real ceiling is the
   bridge's and travels with the topology. */
const FALLBACK_BUCKETS = 4096;
/* How much of the recent past a following strip shows. Following means
   following the end, so the window is a duration rather than "whatever
   has accumulated" — which would start at nothing and grow without
   bound. */
const LIVE_SECONDS = 5;
/* Lane geometry. A lane thinner than this is a smudge; thicker than
   that and four lanes fill the strip. */
const LANE_MIN = 9;
const LANE_MAX = 20;
const GUTTER = 96; /* lane captions */
const MARK_W = 2;
/* How far off a mark a click may land and still mean it. */
const SLACK_PX = 6;
/* Playback pacing: the delay tracks the real gap within these bounds, so idle
   time is compressed while a burst still reads as a burst. */
const STEP_MIN_MS = 90;
const STEP_MAX_MS = 900;

export function createTimeline({
  strip, canvas, foldButton, followButton, playButton, prevButton, nextButton, request, onSelect,
}) {
  const context = canvas.getContext("2d");
  let byCode = new Map(); /* record code -> catalogue entry */
  let byId = new Map(); /* event id -> catalogue entry */
  let endOf = []; /* record code -> where its band ends */
  let order = []; /* catalogue order, for stable lane placement */
  const lanes = []; /* event ids seen this run, in catalogue order */
  let freq = 0; /* CNTFRQ, for the microsecond axis */
  let cpus = 1; /* cores the board published; a span lane holds one sub-lane each */
  let ceiling = FALLBACK_BUCKETS; /* what the bridge will answer in */
  let span = null; /* what the bridge still holds */
  /* What the bridge answered, always as one shape: a stretch of the run, as its records or, where they
     are too many, as their density — {from, to, cols} or {from, to, hist}. */
  let tail = []; /* following: the stretches the live window still reaches, oldest first */
  let due = null; /* the tail's question still unanswered */
  let view = null; /* a window the reader chose: {from, to, asked, stretches, tour}; null means the tail */
  let follow = true;
  let recorded = false; /* a recording: all of it is here already, and no tail grows */
  let painting = false;
  let timer = null;

  const shown = () => (view ? view.stretches : tail);
  const edge = () => tail.at(-1)?.to ?? -Infinity; /* how far the tail has been answered */
  const live = () => (freq ? LIVE_SECONDS * freq : Infinity);
  const folded = () => strip.classList.contains("folded");

  /* ---------------- data in ---------------- */

  function setLimits(limits) {
    if (limits && limits.buckets) ceiling = limits.buckets;
  }

  function setState({ phase }) {
    recorded = phase === "replay";
    followButton.disabled = recorded;
  }

  /* How many cores to split a span lane across. The board publishes the
     count, so a run on a wider machine divides its lanes differently
     without a number being retyped here. */
  function setBoard(board) {
    cpus = Math.max(1, Number(board && board.cpus) || 1);
  }

  /* Where a record's band ends: its own stamp, or the argument word the
     catalogue names for an end the firmware did not write it at. Read
     once per code so the paint loop asks a number, not a name. */
  function bandEnd(entry) {
    if (!entry.span) return null;
    if (entry.span === "ts") return (record) => record.ts;
    const word = ["a", "b", "c"][entry.fields.indexOf(entry.span)];
    return (record) => record[word];
  }

  function setCatalogue(stops) {
    byCode = new Map();
    byId = new Map();
    endOf = [];
    order = [];
    for (const stop of stops || []) {
      if (!stop.code) continue;
      byCode.set(stop.code, stop);
      byId.set(stop.id, stop);
      const ends = bandEnd(stop);
      if (ends) endOf[stop.code] = ends;
      order.push(stop.id);
    }
    indexLanes();
  }

  function newRun() {
    tail = [];
    due = null;
    seen.clear();
    lanes.length = 0;
    span = null;
    view = null;
    /* A selection is an index into a set of records that no longer
       exists. Carrying it across would point the cursor at whatever
       happens to land in that slot on the new machine. */
    dropSelection();
    setFollow(true);
  }

  const seen = new Set(); /* event ids observed this run */

  /* A lane appears the first time its event does and then stays, in
     catalogue order. Every catalogued lane up front would start the
     strip mostly empty; lanes that came and went would move under the
     reader mid-read. */
  function noteLanes({ cols, hist }) {
    const ids = cols ? cols.code.map((code) => byCode.get(code)?.id) : Object.keys(hist);
    const known = seen.size;
    for (const id of ids) if (byId.has(id)) seen.add(id);
    if (seen.size === known) return;
    lanes.length = 0;
    for (const id of order) if (seen.has(id)) lanes.push(id);
    indexLanes();
  }

  /* The lane index, from the two things that decide it: the catalogue
     that names codes and the lanes seen so far. Both can move, so both
     callers come here rather than each keeping the map in step. */
  function indexLanes() {
    laneOf = [];
    for (const entry of byCode.values()) {
      const lane = lanes.indexOf(entry.id);
      if (lane >= 0) laneOf[entry.code] = lane;
    }
  }

  /* The bridge's per-drain summary. Only the span matters here: it says
     what still exists to be asked about, and where the newest edge is. */
  function note(data) {
    if (!data || !data.span) return;
    const next = data.span;
    span = next;
    /* The clock those timestamps are in travels with them: a range of
       counter values is not a duration without it, and the live window
       is stated in seconds. */
    if (next.freq_hz) freq = next.freq_hz;
    schedule();
  }

  /* The answer to `asked`: the records or the density that stands in for them, never both. Whose it is
     goes by the question itself: another run's, or a window's the reader has left, may cover the same span. */
  function apply(data, asked) {
    if (!data?.window || !asked) return;
    const { from, to } = data.window;
    const stretch = data.cols ? { from, to, cols: data.cols } : { from, to, hist: data.hist ?? {} };
    if (asked === due) {
      due = null;
      tail = [...tail, stretch].filter((old) => old.to >= to - live());
    } else if (asked === view?.asked) {
      view.stretches = [stretch];
      if (stretch.cols) dropSelection(); /* other records answer for this window now */
    } else return;
    if (data.span) span = data.span;
    if (data.window.freq_hz) freq = data.window.freq_hz;
    noteLanes(stretch);
    draw();
    /* A tour's answer is walked from its first passage, by the same cursor as everything else. */
    if (view?.tour && view.asked === asked && stretch.cols?.ts.length) play();
  }

  /* The bridge would not answer `asked`; the next tick asks afresh. */
  function refused(asked) {
    if (asked === due) due = null;
  }

  /* ---------------- following ---------------- */

  function schedule() {
    if (timer !== null || !follow || folded()) return;
    timer = setTimeout(() => {
      timer = null;
      tick();
    }, FOLLOW_MS);
  }

  function tick() {
    if (!span || !span.n || folded()) return;
    if (recorded) {
      showAll();
      return;
    }
    if (!follow) return;
    if (due) {
      schedule();
      return;
    }
    /* Only what has arrived since last time, and never further back than the strip shows or the bridge
       holds: a reader back from an old window, or one that just arrived, wants the present. */
    const from = Math.max(edge() + 1, span.from, span.to - live());
    if (from <= span.to) {
      due = { op: "window", from, to: span.to, buckets: columnsFor(span.to - from), limit: ceiling };
      request(due);
    }
    schedule();
  }

  /* The columns `ticks` of the live window are drawn in: a density any finer is not seen. */
  function columnsFor(ticks) {
    if (!freq) return ceiling;
    const share = Math.ceil((geometry(1).plot * ticks) / live());
    return Math.min(ceiling, Math.max(1, share));
  }

  function setFollow(on) {
    follow = on;
    /* The question goes with the following it was for: a stopped strip stays as it was, and a chosen
       window's may have taken its place in the queue. */
    due = null;
    if (follow) {
      stop(); /* playing the tail while the tail keeps moving is two cursors chasing each other */
      view = null;
      schedule();
    }
    strip.dataset.follow = follow ? "on" : "off";
    followButton.setAttribute("aria-pressed", String(follow));
    draw();
  }

  /* ---------------- drawing ---------------- */

  /* Following shows the last few seconds of what is held; a chosen window shows itself. */
  function bounds() {
    if (view) return view;
    return tail.length ? { from: Math.max(tail[0].from, edge() - live()), to: edge() } : null;
  }

  /* All geometry in one place: `scale` is where the two unit systems meet,
     1 for CSS pixels (the pointer) and the device ratio for the paint. */
  function geometry(scale) {
    const box = canvas.getBoundingClientRect();
    const width = Math.max(1, box.width * scale);
    const height = Math.max(1, box.height * scale);
    const gutter = GUTTER * scale;
    const rows = Math.max(1, lanes.length);
    return {
      width,
      height,
      gutter,
      plot: Math.max(1, width - gutter),
      lane: Math.min(LANE_MAX * scale, Math.max(LANE_MIN * scale, height / rows)),
      scale,
    };
  }

  function measure() {
    const ratio = window.devicePixelRatio || 1;
    const view_ = geometry(ratio);
    const width = Math.round(view_.width);
    const height = Math.round(view_.height);
    if (canvas.width !== width || canvas.height !== height) {
      canvas.width = width;
      canvas.height = height;
    }
    return view_;
  }

  function palette() {
    const style = getComputedStyle(canvas);
    const token = (name, other = "#888888") => style.getPropertyValue(name).trim() || other;
    const ink = token("--ink");
    /* A lane is in the colour of the layer whose work it is, and a further core's marks nearer the ink. */
    const marks = lanes.map((id) => {
      const hue = token(`--${byId.get(id)?.layer || "ink2"}`);
      return Array.from({ length: cpus }, (_, cpu) => blend(hue, ink, (0.6 * cpu) / cpus));
    });
    return { ink: token("--ink3"), line: token("--line"), act: token("--act"), marks, font: token("--mono", "monospace") };
  }

  /* Diagonal hatching, built once per colour and kept, since a band's
     colour now changes per record. A stretch covers an interval rather
     than a moment, and stripes say so where a solid fill would read as
     one very wide mark. */
  const hatchFor = new Map();
  function hatch(colour, ratio) {
    const key = `${colour}@${ratio}`;
    if (hatchFor.has(key)) return hatchFor.get(key);
    const step = Math.max(4, Math.round(5 * ratio));
    const tile = document.createElement("canvas");
    tile.width = tile.height = step;
    const pen = tile.getContext("2d");
    pen.strokeStyle = colour;
    pen.globalAlpha = 0.55;
    pen.lineWidth = Math.max(1, ratio);
    pen.beginPath();
    pen.moveTo(-step, step);
    pen.lineTo(step, -step);
    pen.moveTo(0, step * 2);
    pen.lineTo(step * 2, 0);
    pen.stroke();
    const pattern = context.createPattern(tile, "repeat");
    hatchFor.set(key, pattern);
    return pattern;
  }

  /* Always from the stretches held, never from what is already painted:
     the x mapping moves every frame while following, and a resize
     rescales it. */
  function draw() {
    if (painting) return;
    painting = true;
    requestAnimationFrame(() => {
      painting = false;
      paint();
    });
  }

  /* Which lane a record's code draws in: an array, since every record on screen is looked up at every paint. */
  let laneOf = [];

  /* The bins, kept between paints and rebuilt only when lanes or the canvas
     change. `owner` is not cleared; only cells this pass counted are read. */
  let bins = null;
  function binsFor(columns) {
    if (!bins || bins.columns !== columns || bins.rows !== lanes.length) {
      bins = {
        columns,
        rows: lanes.length,
        counts: lanes.map(() => new Uint32Array(columns)),
        owner: lanes.map(() => new Uint8Array(columns)),
      };
    } else {
      for (const column of bins.counts) column.fill(0);
    }
    return bins;
  }

  /* Records binned into the strip's columns, one path for every zoom, so a
     dense window reads as counts rather than a solid block of marks. */
  function bin(window_, columns) {
    const width = Math.max(1, window_.to - window_.from);
    const { counts, owner } = binsFor(columns);
    const scale = columns / width;
    for (const stretch of shown()) {
      const { from, to, cols, hist } = stretch;
      const start = from - window_.from;
      if (cols) {
        const { ts, code, cpu } = cols;
        const [lo, hi] = within(stretch, window_);
        for (let index = lo; index < hi; index += 1) {
          const lane = laneOf[code[index]];
          if (lane === undefined) continue;
          const at = Math.min(columns - 1, Math.floor((start + ts[index]) * scale));
          counts[lane][at] += 1;
          owner[lane][at] = cpu[index];
        }
        continue;
      }
      for (const [id, column] of Object.entries(hist)) {
        const lane = lanes.indexOf(id);
        if (lane < 0) continue;
        const step = (to - from) / Math.max(1, column.length);
        for (let index = 0; index < column.length; index += 1) {
          if (!column[index]) continue;
          const at = Math.floor((start + index * step) * scale);
          if (at < 0 || at >= columns) continue;
          if (!counts[lane][at]) owner[lane][at] = 0; /* a density does not say whose */
          counts[lane][at] += column[index];
        }
      }
    }
    return { counts, owner };
  }

  function paint() {
    const at = measure();
    const { gutter, plot, lane: laneHeight, scale: ratio } = at;
    const colours = palette();
    context.clearRect(0, 0, at.width, at.height);
    const window_ = bounds();
    if (!window_ || !lanes.length) return;

    context.font = `${9.5 * ratio}px ${colours.font}`;
    context.textBaseline = "middle";
    for (let lane = 0; lane < lanes.length; lane += 1) {
      const middle = lane * laneHeight + laneHeight / 2;
      context.fillStyle = colours.line;
      context.fillRect(gutter, Math.round(middle), plot, 1);
      context.fillStyle = colours.ink;
      context.fillText(lanes[lane], 4 * ratio, middle);
    }

    bands(window_, at, colours);

    const bar = MARK_W * ratio;
    const columns = Math.max(1, Math.floor(plot / bar));
    const { counts, owner } = bin(window_, columns);
    const inner = laneHeight - 4 * ratio;
    for (let lane = 0; lane < lanes.length; lane += 1) {
      const column = counts[lane];
      let peak = 0;
      for (const value of column) if (value > peak) peak = value;
      if (!peak) continue;
      for (let index = 0; index < columns; index += 1) {
        const value = column[index];
        if (!value) continue;
        /* A lane whose columns all hold one event is a row of plain
           ticks; where they differ, height and weight say by how much,
           against that lane's own busiest column. A shared scale would
           flatten every lane but the loudest. */
        const share = peak > 1 ? 0.55 + 0.45 * (value / peak) : 1;
        const tall = inner * share;
        context.globalAlpha = peak > 1 ? 0.45 + 0.55 * (value / peak) : 1;
        context.fillStyle = colours.marks[lane][owner[lane][index] % cpus];
        context.fillRect(
          gutter + index * bar,
          lane * laneHeight + laneHeight - 2 * ratio - tall,
          Math.max(1, bar - ratio),
          tall,
        );
      }
    }
    context.globalAlpha = 1;
    cursorLine(window_, at, colours);
  }

  /* Where the selection is, taken from the record itself: an unasked-for
     paint (a resize, a theme change, an arriving batch) must not draw
     the line at whatever now sits at some index. */
  function cursorLine(window_, at, colours) {
    if (!picked) return;
    const width = Math.max(1, window_.to - window_.from);
    const x = at.gutter + ((picked.ts - window_.from) / width) * at.plot;
    if (x < at.gutter || x > at.gutter + at.plot) return;
    context.fillStyle = colours.act;
    context.fillRect(Math.round(x), 0, 2 * at.scale, at.height);
  }

  /* Records covering a stretch are drawn as the stretch, one hatched sub-lane
     per core, under the marks. A `from` of zero means the hole opened before
     anything was recorded, so the band runs off the left edge. */
  function bands(window_, at, colours) {
    if (!lanes.some((id) => byId.get(id)?.span)) return;
    const width = Math.max(1, window_.to - window_.from);
    const x = (ts) => at.gutter + ((ts - window_.from) / width) * at.plot;
    const sub = (at.lane - 4 * at.scale) / cpus;
    const last = new Map(); /* sub-lane -> the band drawn there last */
    for (const stretch of shown()) {
      const [lo, hi] = within(stretch, window_);
      for (let index = lo; index < hi; index += 1) {
        const ends = endOf[stretch.cols.code[index]];
        if (!ends) continue;
        const record = recordAt(stretch, index);
        const lane = laneOf[record.code];
        if (lane === undefined) continue; /* it came before the catalogue that names it */
        const from = Math.max(at.gutter, record.b ? x(record.b) : at.gutter);
        const end = Math.min(at.gutter + at.plot, x(ends(record)));
        /* Clamped because the count is 1 until a topology arrives, and a
           band has to stay inside its own lane. */
        const cpu = Math.min(record.cpu, cpus - 1);
        const row = lane * cpus + cpu;
        const covered = last.get(row);
        if (covered && from >= covered.from && end <= covered.to) continue; /* thousands can share a pixel */
        const to = Math.max(from + 1, end);
        last.set(row, { from, to });
        context.fillStyle = hatch(colours.marks[lane][cpu], at.scale);
        context.fillRect(from, lane * at.lane + 2 * at.scale + cpu * sub, to - from, Math.max(1, sub));
      }
    }
  }

  /* ---------------- interaction ---------------- */

  /* Timestamp under a pointer, and the record nearest it. Both work off
     the same geometry the paint uses, so what a reader clicks is what
     they saw rather than a second guess at where it was drawn. */
  function timeAt(event) {
    const window_ = bounds();
    if (!window_) return null;
    const box = canvas.getBoundingClientRect();
    const at = geometry(1);
    const share = Math.min(1, Math.max(0, (event.clientX - box.left - at.gutter) / at.plot));
    return window_.from + share * (window_.to - window_.from);
  }

  function laneAt(event) {
    if (!lanes.length) return null;
    const box = canvas.getBoundingClientRect();
    return lanes[Math.floor((event.clientY - box.top) / geometry(1).lane)] ?? null;
  }

  /* Nearest in time within the pointer's lane and a few pixels: an exact hit
     is out of a mouse's reach, an unbounded one answers empty space with a
     far record. A position, so the cursor moves straight to it. */
  function nearest(rows, ts, lane, slack) {
    let best = -1;
    let distance = slack;
    for (let index = 0; index < rows.n; index += 1) {
      if (lane && byCode.get(rows.codeAt(index)).id !== lane) continue;
      const gap = Math.abs(rows.tsAt(index) - ts);
      if (gap <= distance) {
        distance = gap;
        best = index;
      }
    }
    return best;
  }

  let dragFrom = null;
  let marked = null; /* the record last clicked, for a second one to measure against */

  /* ---------------- selection ---------------- */

  /* One cursor over the records on screen, shared by click, key, tour and
     playback. It holds the record, not an index: the list is rebuilt from the
     window, so "the next one" re-finds the record and moves. */
  let picked = null; /* the record the cursor is on */
  let playing = null; /* the playback timer */

  /* The half-open index range of one stretch's records inside a window, both ends included; none where it is
     a density. They are in time order, so it is found by search. */
  function within({ from, cols }, window_) {
    if (!cols) return [0, 0];
    const first = (past) => {
      let low = 0;
      let high = cols.ts.length;
      while (low < high) {
        const middle = (low + high) >> 1;
        if (past(from + cols.ts[middle])) high = middle;
        else low = middle + 1;
      }
      return low;
    };
    return [first((ts) => ts >= window_.from), first((ts) => ts > window_.to)];
  }

  const recordAt = ({ from, cols }, index) => ({
    ts: from + cols.ts[index], code: cols.code[index], cpu: cols.cpu[index],
    a: cols.a[index], b: cols.b[index], c: cols.c[index],
  });

  /* The marks on screen, one reader for click, gap band and cursor: `at` counts them across the stretches
     shown. Filtered to the catalogue as `bin()` is, so no step lands on an invisible mark. */
  function onScreen() {
    const window_ = bounds();
    const stretches = window_ ? shown() : [];
    const ranges = stretches.map((stretch) => within(stretch, window_));
    const most = ranges.reduce((sum, [lo, hi]) => sum + hi - lo, 0);
    const home = new Uint16Array(most); /* which stretch a mark is in */
    const pos = new Uint32Array(most); /* and where in its columns */
    let n = 0;
    ranges.forEach(([lo, hi], which) => {
      for (let index = lo; index < hi; index += 1) {
        if (!byCode.has(stretches[which].cols.code[index])) continue;
        home[n] = which;
        pos[n++] = index;
      }
    });
    const column = (name, at) => stretches[home[at]].cols[name][pos[at]];
    const tsAt = (at) => stretches[home[at]].from + column("ts", at);
    const codeAt = (at) => column("code", at);
    const cpuAt = (at) => column("cpu", at);
    const read = (at) => (at < 0 || at >= n ? null : recordAt(stretches[home[at]], pos[at]));
    /* Whether nothing is known to lie between a mark and the one before it: not where a density or a hole
       does, since what happened there was counted or lost rather than listed. */
    const follows = (at) => {
      if (at <= 0 || at >= n) return false;
      for (let which = home[at - 1] + 1; which <= home[at]; which += 1) {
        if (!stretches[which].cols || stretches[which].from !== stretches[which - 1].to + 1) return false;
      }
      return true;
    };
    return { n, read, tsAt, codeAt, cpuAt, follows };
  }

  /* Where the cursor's record sits in the list as it stands now, read
     off the buffer rather than off rebuilt objects. A record is its
     timestamp, its kind and the ring it came from — two records can
     share a timestamp across cores. */
  function positionOf(rows) {
    if (!picked) return -1;
    for (let at = 0; at < rows.n; at += 1) {
      if (rows.tsAt(at) !== picked.ts) continue;
      if (rows.codeAt(at) === picked.code && rows.cpuAt(at) === picked.cpu) return at;
    }
    return -1;
  }

  /* A record joined with what the catalogue says about it, in one place, so a
     per-event fact reaches every consumer of a mark; `stop` says the firmware
     has a symbol to halt at. */
  function named(record) {
    const entry = record && byCode.get(record.code);
    if (!entry) return null;
    return {
      id: entry.id,
      edge: entry.edge,
      stop: entry.stop,
      fields: entry.fields || [],
      timer: entry.timer || "",
      ...record,
    };
  }

  /* Move the cursor to `index` and say what is there, with what came
     before and after it. The neighbours travel with the selection
     because the caption a reader wants is the chain — `bind -> +111 us
     inject` — and reassembling it from a bare record means keeping a
     second copy of the order somewhere. */
  function select(index, rows = onScreen()) {
    if (!rows.n) return false;
    const at = Math.min(rows.n - 1, Math.max(0, index));
    const here = rows.read(at);
    const record = named(here);
    if (!record) return false;
    picked = here;
    marked = record;
    onSelect({
      kind: "mark",
      record,
      /* True of the list this was chosen from, which is what a reader
         is looking at. Not stored: the next move recomputes it. */
      index: at,
      total: rows.n,
      next: rows.follows(at + 1) ? named(rows.read(at + 1)) : null,
      /* The gap from the previous mark, in real microseconds. */
      dt: rows.follows(at) ? micros(record.ts - rows.tsAt(at - 1), freq) : null,
      micros: micros(record.ts - (bounds()?.from ?? record.ts), freq),
    });
    draw();
    return true;
  }

  /* Returns where it landed, so playback does not rebuild the list to
     ask. Null when there was nowhere to go. */
  function step(by) {
    const rows = onScreen();
    if (!rows.n) return null;
    const from = positionOf(rows);
    const at = from < 0 ? (by > 0 ? 0 : rows.n - 1) : from + by;
    return select(at, rows) ? { rows, at: Math.min(rows.n - 1, Math.max(0, at)) } : null;
  }

  /* Auto-advance. Not a second renderer: it pushes the same cursor the
     click pushes, so everything downstream of a selection happens for
     free and cannot disagree with the manual case. */
  function play() {
    stop();
    const rows = onScreen();
    if (positionOf(rows) < 0) select(0, rows);
    const tick = () => {
      /* The step reports where it landed and in which list, so the
         pause is taken against the records actually there — a following
         strip grows underneath playback — without rebuilding it. */
      const landed = step(+1);
      if (!landed || landed.at >= landed.rows.n - 1) return stop();
      const gap = landed.rows.tsAt(landed.at + 1) - landed.rows.tsAt(landed.at);
      const real = freq ? (gap * 1000) / freq : STEP_MIN_MS;
      playing = setTimeout(tick, Math.min(STEP_MAX_MS, Math.max(STEP_MIN_MS, real)));
    };
    playing = setTimeout(tick, STEP_MIN_MS);
    showPlaying();
  }

  function stop() {
    if (playing !== null) clearTimeout(playing);
    playing = null;
    showPlaying();
  }

  function showPlaying() {
    playButton.setAttribute("aria-pressed", String(playing !== null));
    playButton.textContent = playing !== null ? "정지" : "재생";
  }

  /* A reader moving the selection, by key or by button: neither the tail nor
     a playback may move it too. */
  function take(move) {
    stop();
    if (follow) setFollow(false);
    move();
  }

  function togglePlay() {
    if (playing !== null) stop();
    else take(play);
  }

  prevButton.addEventListener("click", () => take(() => step(-1)));
  nextButton.addEventListener("click", () => take(() => step(+1)));
  playButton.addEventListener("click", togglePlay);
  followButton.addEventListener("click", () => setFollow(!follow));

  /* Show a window of the reader's choosing. What is held stands in for it until its answer comes. */
  function choose(from, to, { tour = false, ...filter } = {}) {
    const stretches = shown();
    setFollow(false);
    const asked = { op: "window", from, to, buckets: ceiling, ...filter };
    view = { from, to, asked, stretches, tour };
    request(asked);
    draw();
  }

  /* Everything a path carried this run, in order: the bridge's event-filtered
     window walked by the same cursor, so a tour adds no second way to draw. */
  function tour(eventIds) {
    if (!span || !span.n || !eventIds.length) return false;
    dropSelection();
    choose(span.from, span.to, { tour: true, events: eventIds });
    return true;
  }

  function dropSelection() {
    stop();
    picked = null;
    marked = null;
    /* Said, not just done: a line naming the mark and a drawer
       measuring from it are now describing one nothing is on. */
    onSelect({ kind: "none" });
  }

  canvas.addEventListener("pointerdown", (event) => {
    dragFrom = timeAt(event);
    if (dragFrom !== null) canvas.setPointerCapture(event.pointerId);
  });

  canvas.addEventListener("pointerup", (event) => {
    const to = timeAt(event);
    const from = dragFrom;
    dragFrom = null;
    if (from === null || to === null) return;
    const window_ = bounds();
    const dragged = window_ && Math.abs(to - from) > (window_.to - window_.from) / 200;
    if (dragged) {
      /* Narrowing is a request for records the client may not hold: the
         window it leaves may reach back past the tail that following
         has been collecting. */
      choose(Math.round(Math.min(from, to)), Math.round(Math.max(from, to)));
      return;
    }
    /* Six pixels' worth of time: close enough to forgive a mouse,
       narrow enough that a click on empty space selects nothing. */
    const slack = ((window_.to - window_.from) / geometry(1).plot) * SLACK_PX;
    const rows = onScreen();
    const index = nearest(rows, to, laneAt(event), slack);
    if (index < 0) return;
    if (event.shiftKey && marked) {
      const hit = named(rows.read(index));
      onSelect({ kind: "delta", from: marked, to: hit, micros: micros(hit.ts - marked.ts, freq) });
      return;
    }
    /* Through the cursor, not around it: a click is one of the three
       ways to move the same selection. */
    stop();
    select(index, rows);
  });

  /* Arrow keys walk the selection, Space plays it, Home and End are the
     two ends. On the canvas because that is what a reader has just
     clicked; the strip is focusable so the keys work before any click. */
  canvas.tabIndex = 0;
  canvas.addEventListener("keydown", (event) => {
    const act = {
      ArrowRight: () => take(() => step(+1)),
      ArrowLeft: () => take(() => step(-1)),
      Home: () => take(() => select(0)),
      End: () => take(() => select(onScreen().n - 1)),
      " ": togglePlay,
    }[event.key];
    if (!act) return;
    /* Space scrolls a page and the arrows scroll a strip; neither is
       what a reader stepping through events asked for. */
    event.preventDefault();
    act();
  });

  /* Everything the bridge holds: a recording whole, or what a live run has
     left inside the horizon. Following ends here, because this window has a
     fixed left edge. */
  function showAll() {
    if (!span || !span.n) return;
    marked = null;
    choose(span.from, span.to);
  }

  canvas.addEventListener("dblclick", showAll);

  /* ---------------- chrome ---------------- */

  /* Folded, nothing is asked for; unfolding asks for what the strip shows and no more. */
  function setFolded(on) {
    strip.classList.toggle("folded", on);
    foldButton.setAttribute("aria-expanded", String(!on));
    foldButton.textContent = on ? "펼치기" : "접기";
    if (on) return;
    schedule();
    draw();
  }

  foldButton.addEventListener("click", () => {
    setFolded(!folded());
  });

  new ResizeObserver(() => draw()).observe(canvas);

  return { setCatalogue, setLimits, setBoard, setState, note, apply, refused, newRun, draw, tour };
}
