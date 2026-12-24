/* The time axis: what the firmware recorded, in the order it happened.
 *
 * Drawn on a canvas, which costs one size query and no layout, from records
 * held here: the canvas is output, never storage.
 */

import { blend, micros } from "./format.mjs";

/* Records held for redrawing, at 32 bytes each across the columns —
   about two megabytes. Beyond it the oldest go, as everywhere else in
   this layer. */
const HOLD = 1 << 16;
/* How often following asks for what has arrived since last time. */
const FOLLOW_MS = 250;
/* Resolution asked for when the point is the records: a response carries
   records or density, never both, so asking high only means "enumerate if you
   can". The real ceiling is the bridge's and travels with the topology. */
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
  /* Parallel columns rather than objects: one array of 65536 records
     as objects is several megabytes of headers, and every field here
     is a number. */
  const held = {
    ts: new Float64Array(HOLD),
    code: new Uint16Array(HOLD),
    cpu: new Uint8Array(HOLD),
    a: new Float64Array(HOLD),
    b: new Float64Array(HOLD),
    c: new Float64Array(HOLD),
  };
  let head = 0; /* total ever appended; the live window is the last HOLD */

  let byCode = new Map(); /* record code -> catalogue entry */
  let byId = new Map(); /* event id -> catalogue entry */
  let endByCode = new Map(); /* record code -> where its band ends */
  let order = []; /* catalogue order, for stable lane placement */
  const lanes = []; /* event ids seen this run, in catalogue order */
  let freq = 0; /* CNTFRQ, for the microsecond axis */
  let cpus = 1; /* cores the board published; a span lane holds one sub-lane each */
  let ceiling = FALLBACK_BUCKETS; /* what the bridge will answer in */
  let span = null; /* what the bridge still holds */
  /* A chosen window is kept apart from the follow tail, which is append-only
     in time order; an older window dropped into it would send following back
     to re-fetch everything since. */
  let chosen = null; /* {from,to,cols} for an explicit window */
  let dense = null; /* that window too busy to enumerate: {from,to,hist} */
  let follow = true;
  let recorded = false; /* a recording: all of it is here already, and no tail grows */
  let view = null; /* {from,to} being drawn; null means "the tail" */
  let painting = false;
  let pending = 0; /* ts already asked for, so a slow answer is not re-asked */
  let timer = null;

  const cols_length = (cols) => (cols && cols.ts ? cols.ts.length : 0);
  const held_count = () => Math.min(head, HOLD);
  const slot = (index) => (head - held_count() + index) % HOLD;
  const newest = () => (held_count() ? held.ts[slot(held_count() - 1)] : 0);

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
    endByCode = new Map();
    order = [];
    for (const stop of stops || []) {
      if (!stop.code) continue;
      byCode.set(stop.code, stop);
      byId.set(stop.id, stop);
      const ends = bandEnd(stop);
      if (ends) endByCode.set(stop.code, ends);
      order.push(stop.id);
    }
    indexLanes();
  }

  function newRun() {
    head = 0;
    seen.clear();
    lanes.length = 0;
    span = null;
    chosen = null;
    dense = null;
    view = null;
    pending = 0;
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
  function noteLane(id) {
    if (!id || lanes.includes(id)) return;
    lanes.length = 0;
    for (const candidate of order) {
      if (seen.has(candidate)) lanes.push(candidate);
    }
    indexLanes();
  }

  /* The lane index, from the two things that decide it: the catalogue
     that names codes and the lanes seen so far. Both can move, so both
     callers come here rather than each keeping the map in step. */
  function indexLanes() {
    laneByCode = new Map();
    for (const entry of byCode.values()) {
      const lane = lanes.indexOf(entry.id);
      if (lane >= 0) laneByCode.set(entry.code, lane);
    }
  }

  function append(cols, from) {
    const count = cols.ts.length;
    for (let index = 0; index < count; index += 1) {
      const at = head % HOLD;
      held.ts[at] = from + cols.ts[index];
      held.code[at] = cols.code[index];
      held.cpu[at] = cols.cpu[index];
      held.a[at] = cols.a[index];
      held.b[at] = cols.b[index];
      held.c[at] = cols.c[index];
      head += 1;
      const entry = byCode.get(cols.code[index]);
      if (entry) {
        seen.add(entry.id);
        noteLane(entry.id);
      }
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

  /* A window answer. Either the records or the density that stands in
     for them — the bridge sends one, never both. */
  function apply(data) {
    if (!data || !data.window) return;
    if (data.span) span = data.span;
    if (data.window.freq_hz) freq = data.window.freq_hz;
    pending = 0;
    const { from, to } = data.window;
    const forView = view && view.from === from && view.to === to;
    if (!forView && view) return; /* a tail answer that a drag overtook */
    const toured = view !== null && touring === view;
    touring = null;
    if (data.cols) {
      if (forView) {
        /* A different set of records answers for this window now, and
           an index into the old one means nothing against it. */
        dropSelection();
        chosen = { from, to, cols: data.cols };
        dense = null;
        /* The tour's answer arrived: start at its first passage and
           walk. Through the same cursor as everything else. */
        if (toured && cols_length(data.cols)) {
          requestAnimationFrame(() => {
            select(0);
            play();
          });
        }
      } else {
        append(data.cols, from);
      }
      noteLanes(data.cols.code);
    } else if (data.hist) {
      /* Too many records in the window to enumerate at the resolution
         asked for. Drawn as density, rather than as a sample of its
         marks that would read as a quiet stretch. */
      dense = { from, to, hist: data.hist };
      chosen = null;
      for (const id of Object.keys(data.hist)) {
        seen.add(id);
        noteLane(id);
      }
    }
    draw();
  }

  function noteLanes(codes) {
    for (const code of codes) {
      const entry = byCode.get(code);
      if (!entry) continue;
      seen.add(entry.id);
      noteLane(entry.id);
    }
  }

  /* ---------------- following ---------------- */

  function schedule() {
    if (timer !== null || !follow) return;
    timer = setTimeout(() => {
      timer = null;
      tick();
    }, FOLLOW_MS);
  }

  function tick() {
    if (!span || !span.n) return;
    if (recorded) {
      showAll();
      return;
    }
    if (!follow) return;
    /* From the present when nothing is held: asking from the history's start
       asks for the whole run, which always comes back as density. */
    const from = held_count() ? newest() + 1 : span.to;
    if (span.to < from || pending === span.to) {
      schedule();
      return;
    }
    /* Only what has arrived since last time. Re-asking for the whole
       visible window at this rate would move more bytes than streaming
       every record, which is the thing the summary exists to avoid. */
    pending = span.to;
    request({ op: "window", from, to: span.to, buckets: ceiling });
    schedule();
  }

  function setFollow(on) {
    follow = on;
    if (follow) {
      stop(); /* playing the tail while the tail keeps moving is two cursors chasing each other */
      view = null;
      chosen = null;
      dense = null;
      schedule();
    }
    strip.dataset.follow = follow ? "on" : "off";
    followButton.setAttribute("aria-pressed", String(follow));
    draw();
  }

  /* ---------------- drawing ---------------- */

  /* Following shows the last few seconds; a chosen window shows itself.
     Density stands in only while there are no records for the window —
     the first thing a fresh strip has, and what a zoomed-out one keeps. */
  function bounds() {
    if (view) return view;
    const count = held_count();
    if (!count) return dense ? { from: dense.from, to: dense.to } : null;
    const last = newest();
    const first = held.ts[slot(0)];
    const width = freq ? LIVE_SECONDS * freq : last - first;
    return { from: Math.max(first, last - width), to: Math.max(last, first + 1) };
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

  /* Always from the held records, never from what is already painted:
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

  /* Which lane a record's code draws in, so binning a record costs one
     lookup rather than a scan of the lane list. */
  let laneByCode = new Map();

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
    const place = (lane, ts, cpu) => {
      if (lane < 0 || ts < window_.from || ts > window_.to) return;
      const column = Math.min(columns - 1, Math.floor(((ts - window_.from) / width) * columns));
      counts[lane][column] += 1;
      owner[lane][column] = cpu;
    };
    if (chosen) {
      const cols = chosen.cols;
      for (let index = 0; index < cols.ts.length; index += 1) {
        place(laneByCode.get(cols.code[index]) ?? -1, chosen.from + cols.ts[index], cols.cpu[index]);
      }
      return { counts, owner };
    }
    if (dense) {
      for (const [id, column] of Object.entries(dense.hist)) {
        const lane = lanes.indexOf(id);
        if (lane < 0) continue;
        const step = (dense.to - dense.from) / Math.max(1, column.length);
        for (let index = 0; index < column.length; index += 1) {
          if (!column[index]) continue;
          const ts = dense.from + index * step;
          const at = Math.floor(((ts - window_.from) / width) * columns);
          if (at >= 0 && at < columns) counts[lane][at] += column[index];
        }
      }
      return { counts, owner };
    }
    const total = held_count();
    for (let index = 0; index < total; index += 1) {
      const at = slot(index);
      place(laneByCode.get(held.code[at]) ?? -1, held.ts[at], held.cpu[at]);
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
    const rows = onScreen();
    const sub = (at.lane - 4 * at.scale) / cpus;
    for (let index = 0; index < rows.n; index += 1) {
      const code = rows.codeAt(index);
      const ends = endByCode.get(code);
      if (!ends) continue;
      const lane = laneByCode.get(code);
      if (lane === undefined) continue;
      const record = rows.read(index);
      const from = Math.max(at.gutter, record.b ? x(record.b) : at.gutter);
      const to = Math.min(at.gutter + at.plot, x(ends(record)));
      /* Clamped because the count is 1 until a topology arrives, and a
         band has to stay inside its own lane. */
      const cpu = Math.min(record.cpu, cpus - 1);
      context.fillStyle = hatch(colours.marks[lane][cpu], at.scale);
      context.fillRect(
        from,
        lane * at.lane + 2 * at.scale + cpu * sub,
        Math.max(1, to - from),
        Math.max(1, sub),
      );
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

  /* The half-open index range covering [from,to] in whichever buffer answers.
     Both are in time order, so a window is found by search and never sorted. */
  function range(count, tsAt, from, to) {
    const seek = (want) => {
      let low = 0;
      let high = count;
      while (low < high) {
        const middle = (low + high) >> 1;
        if (tsAt(middle) < want) low = middle + 1;
        else high = middle;
      }
      return low;
    };
    let hi = seek(to);
    while (hi < count && tsAt(hi) === to) hi += 1; /* `to` is inclusive */
    return [seek(from), hi];
  }

  /* Nothing to be on. Every caller tests `n` before reading a position,
     so there is none to answer for. */
  const EMPTY_CURSOR = { n: 0 };

  /* The marks on screen as positions in the answering buffer, one reader for
     click, gap band and cursor. Filtered to the catalogue as `bin()` is, so no
     step lands on an invisible mark. */
  function onScreen() {
    const window_ = bounds();
    if (!window_) return EMPTY_CURSOR;
    const cols = chosen ? chosen.cols : null;
    const base = chosen ? chosen.from : 0;
    const count = cols ? cols.ts.length : held_count();
    const tsOf = cols
      ? (index) => base + cols.ts[index]
      : (index) => held.ts[slot(index)];
    const codeOf = cols ? (index) => cols.code[index] : (index) => held.code[slot(index)];
    const cpuOf = cols ? (index) => cols.cpu[index] : (index) => held.cpu[slot(index)];
    const [lo, hi] = range(count, tsOf, window_.from, window_.to);
    const pos = new Int32Array(hi - lo);
    let n = 0;
    for (let index = lo; index < hi; index += 1) {
      if (byCode.has(codeOf(index))) pos[n++] = index;
    }
    const read = (at) => {
      if (at < 0 || at >= n) return null;
      const index = pos[at];
      if (cols) {
        return { ts: base + cols.ts[index], code: cols.code[index], cpu: cols.cpu[index],
                 a: cols.a[index], b: cols.b[index], c: cols.c[index] };
      }
      const where = slot(index);
      return { ts: held.ts[where], code: held.code[where], cpu: held.cpu[where],
               a: held.a[where], b: held.b[where], c: held.c[where] };
    };
    return { n, read, tsAt: (at) => tsOf(pos[at]), codeAt: (at) => codeOf(pos[at]),
             cpuAt: (at) => cpuOf(pos[at]) };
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
      next: named(rows.read(at + 1)),
      /* The gap from the previous mark, in real microseconds. */
      dt: at > 0 ? micros(record.ts - rows.tsAt(at - 1), freq) : null,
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

  /* Everything a path carried this run, in order: the bridge's event-filtered
     window walked by the same cursor, so a tour adds no second way to draw. */
  let touring = null; /* the window a tour asked for: its answer starts the walk while `view` is still it */
  function tour(eventIds) {
    if (!span || !span.n || !eventIds.length) return false;
    dropSelection();
    setFollow(false);
    view = touring = { from: span.from, to: span.to };
    request({
      op: "window",
      from: view.from,
      to: view.to,
      buckets: ceiling,
      events: eventIds,
    });
    draw();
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
      view = { from: Math.round(Math.min(from, to)), to: Math.round(Math.max(from, to)) };
      setFollow(false);
      request({ op: "window", from: view.from, to: view.to, buckets: ceiling });
      draw();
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
    view = { from: span.from, to: span.to };
    setFollow(false);
    request({ op: "window", from: view.from, to: view.to, buckets: ceiling });
    draw();
  }

  canvas.addEventListener("dblclick", showAll);

  /* ---------------- chrome ---------------- */

  function setFolded(folded) {
    strip.classList.toggle("folded", folded);
    foldButton.setAttribute("aria-expanded", String(!folded));
    foldButton.textContent = folded ? "펼치기" : "접기";
    if (!folded) draw();
  }

  foldButton.addEventListener("click", () => {
    setFolded(!strip.classList.contains("folded"));
  });

  new ResizeObserver(() => draw()).observe(canvas);

  return { setCatalogue, setLimits, setBoard, setState, note, apply, newRun, draw, tour };
}
