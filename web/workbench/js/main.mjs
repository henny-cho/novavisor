/* The composition root: the page's elements, the views built on them, and
   the one session that decides what they show. Only the theme and the
   choice between board and map are this module's own. */

import { connect } from "./net.mjs";
import { createBoard } from "./board.mjs";
import { createCards } from "./cards.mjs";
import { createConsole } from "./console.mjs";
import { createDrive } from "./drive.mjs";
import { createEvents } from "./events.mjs";
import { createHeader } from "./header.mjs";
import { createMemory } from "./memory.mjs";
import { createPanels } from "./panels.mjs";
import { createReadout } from "./readout.mjs";
import { createSession } from "./session.mjs";
import { createStepper } from "./stepper.mjs";
import { createTimeline } from "./timeline.mjs";
import { createTopology } from "./topology.mjs";

const THEME_KEY = "nv-wb-theme";
const ref = (id) => document.getElementById(id);

/* Built after the views it speaks to, and before anything can call back. */
let session = null;
let link = { send: () => false, ask: () => false };
const send = (topic, data) => link.send(topic, data);
const ask = (topic, data) => link.ask(topic, data);
const onNotice = (message) => session.notify(message);
const onPending = (what) => session.pending(what);

const header = createHeader({
  phase: ref("phase"),
  phaseText: ref("phase-text"),
  boot: ref("boot"),
  conn: ref("conn"),
  connText: ref("conn-text"),
  loss: ref("loss"),
  lossNumber: ref("loss-n"),
  clock: ref("clock"),
});

const events = createEvents({
  list: ref("elog"),
  filters: ref("filters"),
  resetButton: ref("ev-all"),
  clearButton: ref("ev-clear"),
});

const cards = createCards(ref("cards"));

const board = createBoard({
  view: ref("view"),
  board: ref("board"),
  bands: ref("bands"),
  wires: ref("wires"),
  split: ref("split"),
  foldButton: ref("fold"),
  /* Focusing a block narrows the log to the subsystems that explain it.
     The board decides which those are, from the paths touching it; the
     log keeps that separate from what the reader muted by hand. */
  onFocus: (badges) => events.narrow(badges),
  onTour: (edge) => {
    if (session.tour(edge)) setPlaying(true);
  },
});

const panels = createPanels({ tabs: ref("panel-tabs"), host: ref("panels") });

const memory = createMemory({
  pick: ref("mmap-pick"),
  form: ref("mmap-probe"),
  input: ref("mmap-at"),
  note: ref("mmap-note"),
  body: ref("mmap-body"),
  /* Same topic out as in: the kind already says which direction a
     frame went. */
  request: (data) => ask("probe", data),
});

const drive = createDrive({
  root: ref("drive"),
  note: ref("drive-note"),
  send: (data) => send("cmd", data),
});

const readout = createReadout({
  held: ref("tl-note"),
  picked: ref("tl-sel"),
  stopButton: ref("tl-stop"),
  onStop: (event) => session.stopAt(event),
});

const timeline = createTimeline({
  strip: ref("tl"),
  canvas: ref("tl-canvas"),
  foldButton: ref("tl-fold"),
  followButton: ref("tl-follow"),
  request: (data) => ask("trace", data),
  onSelect: (choice) => session.picked(choice),
});

const terminal = createConsole({
  tabs: ref("tabs"),
  logs: ref("logs"),
  banner: ref("banner"),
  form: ref("cin"),
  input: ref("cin-text"),
  focusButton: ref("cin-focus"),
  send,
  onNotice,
});

const stepper = createStepper({
  pick: ref("stop-at"),
  countInput: ref("step-count"),
  advanceButton: ref("advance"),
  stepButton: ref("step"),
  autoButton: ref("auto"),
  abortButton: ref("abort"),
  note: ref("stop-note"),
  send,
  onPending,
  onNotice,
});

const topology = createTopology({
  select: ref("target"),
  variantSelect: ref("variant"),
  verifyBox: ref("verify"),
  runButton: ref("run"),
  pauseButton: ref("pause"),
  pane: ref("topo"),
  send,
  /* The stepper's own read of the stop picker, so a stop armed at launch
     and one advanced to are always the same chosen event. */
  stops: () => stepper.chosen(),
  onStart: (demo) => onNotice(`실행 요청 — ${demo}`),
  onPending,
  onNotice,
});

session = createSession({
  views: {
    header, readout, terminal, events, cards, board, panels, memory, timeline, topology, stepper, drive,
  },
  ask,
});

/* ---------------- the view slot ---------------- */

const VIEWS = {
  board: { node: ref("board"), name: "실행 보드", shown: () => board.reveal() },
  memory: { node: ref("mmap"), name: "메모리 맵", shown: () => memory.refresh() },
};
const viewTabs = document.querySelectorAll(".vtab[data-view]");

function showView(wanted) {
  for (const [id, view] of Object.entries(VIEWS)) view.node.hidden = id !== wanted;
  for (const tab of viewTabs) tab.setAttribute("aria-selected", String(tab.dataset.view === wanted));
  ref("view-name").textContent = VIEWS[wanted].name;
  VIEWS[wanted].shown();
}

for (const tab of viewTabs) tab.addEventListener("click", () => showView(tab.dataset.view));

/* ---------------- the strip's buttons ---------------- */

/* The strip owns the state — a drag turns following off from inside —
   so the button asks for a change and the strip decides what it says. */
ref("tl-follow").addEventListener("click", (event) => {
  timeline.setFollow(event.currentTarget.getAttribute("aria-pressed") !== "true");
});

/* The same three movers the keys use. Buttons because a reader who has
   not clicked the strip yet has nowhere to press a key, and stepping is
   the first thing they want. */
const playButton = ref("tl-play");
function setPlaying(on) {
  playButton.setAttribute("aria-pressed", String(on));
  playButton.textContent = on ? "정지" : "재생";
}
function stepBy(delta) {
  timeline.stop();
  setPlaying(false);
  timeline.setFollow(false);
  timeline.step(delta);
}
ref("tl-prev").addEventListener("click", () => stepBy(-1));
ref("tl-next").addEventListener("click", () => stepBy(+1));
playButton.addEventListener("click", () => {
  const on = !timeline.isPlaying();
  if (on) {
    /* Playing the tail while the tail keeps moving is two cursors
       chasing each other. */
    timeline.setFollow(false);
    timeline.play();
  } else {
    timeline.stop();
  }
  setPlaying(on);
});

/* ---------------- theme ---------------- */

const themeButton = ref("theme");

function applyTheme(theme) {
  const dark = theme !== "light";
  document.documentElement.dataset.nvTheme = dark ? "dark" : "light";
  themeButton.textContent = dark ? "☀ Light" : "☾ Dark";
  themeButton.setAttribute("aria-pressed", String(dark));
}

function storedTheme() {
  try {
    return localStorage.getItem(THEME_KEY);
  } catch {
    return null;
  }
}

themeButton.addEventListener("click", () => {
  const next = document.documentElement.dataset.nvTheme === "light" ? "dark" : "light";
  applyTheme(next);
  try {
    localStorage.setItem(THEME_KEY, next);
  } catch {
    /* private mode: the theme simply does not persist */
  }
});

applyTheme(storedTheme() || "dark");
link = connect(session.wire);
