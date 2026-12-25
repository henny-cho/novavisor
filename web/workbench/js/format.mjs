/* Small shared helpers: time on the protocol's axis, the words a reading
   is drawn with, and safe DOM building. Nothing here holds state or
   touches the wire — what the topology said lives in `world.mjs`. */

const NS_PER_SECOND = 1e9;

/* One carried verification step as a line. A kind this build does not
   name still reads as itself rather than as a blank label, so the bridge
   may add one without the screen going quiet. */
const STEP_LABEL = { pattern: (subject) => `/${subject}/` };

export function describeStep({ kind, subject, elapsed: took } = {}) {
  const text = subject ?? "";
  const label = STEP_LABEL[kind];
  const said = label ? label(text) : `${kind ?? "?"} ${text}`.trim();
  /* How long the step waited, in the seconds its budget is written in —
     which is what names the slow step in a scenario that ran long. */
  return took > 0 ? `${said} · ${Number(took).toFixed(1)}s` : said;
}

/* Protocol timestamps are session-monotonic nanoseconds. */
export function stamp(ns, digits = 3) {
  const seconds = Number(ns) / NS_PER_SECOND;
  if (!Number.isFinite(seconds)) return "—";
  return `${seconds.toFixed(digits)}s`;
}

/* Top-bar session clock: one decimal is enough to read at a glance. */
export function clockLabel(ns) {
  return stamp(ns, 1);
}

/* Counter ticks as whole microseconds: every duration on screen is this one
   division by CNTFRQ. Null while the rate is unknown, since ticks shown as a
   duration would be wrong by whatever the clock turns out to be. */
export function micros(ticks, hz) {
  return hz ? Math.round((Number(ticks) * 1e6) / hz) : null;
}

/* What one stream table entry lets a device do: whose memory it reaches, or
   nothing at all, which is what a quarantine after a fault leaves behind. */
export function streamWords({ stream, state, vmid }) {
  if (state === "translate") return `S${stream} → vmid ${vmid}`;
  return state === "abort" ? `S${stream} 차단` : `S${stream} ${state}`;
}

/* A measured duration, at the precision it deserves: past a millisecond
   the microseconds are noise, and past a second the milliseconds are.
   Unsigned, because a caller that shows a direction says so in its own words. */
export function elapsed(us) {
  const size = Math.abs(us);
  if (size >= 999_950) return `${(size / 1e6).toFixed(1)}s`; /* below it a millisecond still rounds to under 1000 */
  return size >= 1000 ? `${(size / 1000).toFixed(1)}ms` : `${size}us`;
}

/* An instant against the present: gone by, or still to come. */
export const placed = (us) => `${elapsed(us)} ${us > 0 ? "뒤" : "전"}`;

/* An instant against one a reader picked, which is no present: its distance, by sign. */
export const signed = (us) => `${us >= 0 ? "+" : "-"}${elapsed(us)}`;

/* What the image calls a value of one of its enums, "" where it does not name it. */
export const enumName = (taxonomy, family, value) => taxonomy?.[family]?.[value] ?? "";

/* A size in the largest unit that holds it whole, so what is read is what is there. */
export function bytes(value) {
  const units = ["B", "KiB", "MiB", "GiB"];
  let size = Number(value);
  let at = 0;
  for (; size && size % 1024 === 0 && at < units.length - 1; at += 1) size /= 1024;
  return `${size} ${units[at]}`;
}

/* A VM's power state as its claim word says it: on or off while no lifecycle owns it, else how far that one is. */
export function vmState(word, taxonomy) {
  if (!word) return "";
  const phase = enumName(taxonomy, "lifecycle_phase", word.phase);
  if (phase === "Idle") return word.on ? "켜짐" : "꺼짐";
  if (phase === "Isolated") return "격리됨";
  return phase ? `전환 중 · ${phase}` : `phase ${word.phase}`; /* no image to name it by */
}

/* A soft timer's address as the image names its holder; one it does not name stays an address. */
function timerName(timers, address) {
  const key = `0x${Number(address).toString(16)}`;
  return timers?.[key] || key;
}

/* The raw facts of a seal, chipped only when they are not what a whole
   run shows: a chip for the normal value would ride every run. */
const RAW_CHIP = {
  tail_drained: [true, "꼬리", "미회수"],
  producer_dead: [true, "기록자", "생존"],
  absent: [false, "링", "없음"],
};

/* The word a counted key is broken down by, as a reader can name it.
   Keyed by catalogue id, so an event whose breakdown has a vocabulary
   in the topology gets it and every other number reads as itself. */
const GROUP_WORD = {
  trap: (arg, { taxonomy }) => enumName(taxonomy, "esr_ec", arg) || `EC ${arg}`,
  "timer.late": (arg, { timers }) => timerName(timers, arg),
  "vm.lifecycle": (arg) => `vm${arg}`,
  "vcpu.wait": (arg) => `s${arg}`,
};

/* One counted key — the code and the word it was broken down by — as
   the catalogue names it. An unknown code keeps its number: a build the
   reader does not know an event of is a newer build, not an error. */
function keyLabel(key, byCode, world) {
  const [code, arg] = String(key).split(":").map(Number);
  const id = byCode.get(code)?.id || `code ${code}`;
  const word = GROUP_WORD[id] ? GROUP_WORD[id](arg, world) : arg ? String(arg) : "";
  return word ? `${id} ${word}` : id;
}

/* A sealed run as event-log chips: whether its trace is whole, what it
   counted, and the quantile its span samples support. Pure, so the row
   is pinned by a test rather than by opening a browser after a run. */
export function sealedFields(data = {}, stops = [], taxonomy = {}, timers = {}) {
  const world = { taxonomy, timers: timers && typeof timers === "object" ? timers : {} };
  const byCode = new Map(
    (Array.isArray(stops) ? stops : []).map((entry) => [entry.code, entry]),
  );
  const fields = { 트레이스: data.complete ? "완전" : "불완전" };
  if (data.lost) fields.유실 = `${data.lost}건`;
  for (const [name, [normal, key, text]] of Object.entries(RAW_CHIP)) {
    if (Boolean(data[name]) !== normal) fields[key] = text;
  }
  for (const [key, count] of Object.entries(data.events || {})) {
    fields[keyLabel(key, byCode, world)] = count;
  }
  for (const [key, ticks] of Object.entries(data.latency || {})) {
    /* Ticks until the clock is known: a duration computed at a
       frequency of zero would be wrong by whatever it turns out to be. */
    const us = micros(ticks, data.freq_hz);
    fields[`${keyLabel(key, byCode, world)} p99.9`] =
      us === null ? `${ticks}틱` : elapsed(us);
  }
  return fields;
}

/* What the ring depth buys on this host and what its worst stall was
   made of, as the line and the tooltip of one note. Whether there is a
   stall to speak of is decided once, here, for both: a tooltip that
   explained a stall the line had dropped was two decisions disagreeing. */
export function budgetWords(budget) {
  const rate = budget.peak_rate;
  const depth = rate
    ? `링 ${(budget.horizon_ms / 1000).toFixed(1)}초 @ ${rate >= 1000 ? `${Math.round(rate / 1000)}k/s` : `${rate}/s`}`
    : `링 ${budget.capacity}건`;
  const gap = Number(budget.worst_gap_ms) || 0;
  if (!gap) return { text: depth, title: "" };
  /* The worst stall alone cannot say whether it happened once or all the
     time, so it carries its own band's count and the bridge's total; the
     band comes from the bridge's ordering, which bins in one place. */
  const bands = budget.gaps || {};
  const edges = Object.keys(bands).map(Number);
  const looks = edges.reduce((total, edge) => total + bands[edge], 0);
  const band = edges.length ? ` (${bands[Math.max(...edges)]}/${looks})` : "";
  /* One word for whether the stall was the machine's or the instrument's:
     the largest term as a share of the gap. The three raw terms go to the
     tooltip; self CPU is process_time, the whole process, so it says so. */
  const parts = stallParts(budget);
  const [name, ms] = parts.reduce((most, part) => (part[1] > most[1] ? part : most));
  const terms = parts.map(([term, value]) => `${term} ${value.toFixed(1)}ms`).join(" · ");
  return {
    text: `${depth} · 최악 정체 ${Math.round(gap)}ms${band} · ${name} ${Math.round((ms / gap) * 100)}%`,
    title: `${terms} (자기 CPU는 드레인 루프가 아닌 프로세스 전체)`,
  };
}

/* What the stall was made of. The remainder is time the process was not
   running at all; the bridge rounds the three apart, so it can subtract
   to just under zero. */
function stallParts(budget) {
  const gap = Number(budget.worst_gap_ms) || 0;
  const cpu = Number(budget.worst_cpu_ms) || 0;
  const gc = Number(budget.worst_gc_ms) || 0;
  return [
    ["자기 CPU", cpu],
    ["GC", gc],
    ["미실행", Math.max(0, gap - cpu - gc)],
  ];
}

/* Element factory: text always lands in textContent, so firmware output
   can never be parsed as markup. */
export function el(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined && text !== null) node.textContent = String(text);
  return node;
}

export function clear(node) {
  while (node.firstChild) node.removeChild(node.firstChild);
}

/* Accent class for a VM slot. The classes cycle v0..v3, one per --vm
   token in the palette, so the count is stated here beside the palette
   and derived from it nowhere else. */
const VM_SLOTS = 4;
export const vmAccent = (slot) => `v${slot % VM_SLOTS}`;

/* How full a shared ring is, or that its indices are no ring's. */
export const ringFill = ({ used, slots }) => (used === null ? "링 아님" : `${used}/${slots.length}`);

/* Dress a node in one guest's accent, or in none: what it shows can move from guest to guest. */
export function wear(node, slot) {
  for (let index = 0; index < VM_SLOTS; index += 1) node.classList.remove(`v${index}`);
  if (slot !== null) node.classList.add(vmAccent(slot));
}

/* `share` of the way from one `#rrggbb` to another, for a canvas that repaints too often to parse a mix. */
export function blend(from, to, share) {
  const part = (hex, at) => parseInt(hex.slice(at, at + 2), 16);
  const mixed = [1, 3, 5].map((at) => Math.round(part(from, at) + (part(to, at) - part(from, at)) * share));
  return `#${mixed.map((value) => value.toString(16).padStart(2, "0")).join("")}`;
}
