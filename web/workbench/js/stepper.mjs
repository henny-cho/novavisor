/* The stepper: which event to stop the machine at, and the three ways to
   reach one. Every control here follows the shared control state — a
   machine that is there, not held by the bridge for a command already,
   and no request of this page's still unanswered. */

import { clear, el } from "./format.mjs";
import { load, save } from "./primitives/stored.mjs";

/* Instructions, not events: this is for looking *inside* one. At about
   700us per instruction over the debug socket, forty is a fraction of a
   second — the count a reader starts from, not the one they are held to. */
const STEP_COUNT = 40;
const STEP_KEY = "nv-wb-steps";
/* The period is in seconds but the unit of progress is an event — a
   fixed slice of time holds anywhere from zero of them to thousands. */
const AUTO = { repeat: 50, period: 1 };

export function createStepper({
  pick,
  countInput,
  advanceButton,
  stepButton,
  autoButton,
  abortButton,
  note,
  world,
  send,
  request,
  onNotice,
}) {
  let autoRunning = false;
  let ready = false; /* whether the machine would take an advance now */
  let asked = null; /* the last advance sent, which a refusal may name */
  let lastArmed = null; /* the stops the current hold last armed, as one key */

  /* One line beside the controls saying what the machine is doing right
     now. The event log keeps the history; this answers "is it stuck?",
     which a scrolling log answers badly. */
  function say(text) {
    note.textContent = text || "";
    note.hidden = !text;
  }

  function reached(went) {
    if (!went) onNotice?.("브리지에 연결되지 않아 요청을 보내지 못했습니다");
    return went;
  }

  /* Every command but 중지 ends in an answer, which the controls wait for. */
  function halt(data) {
    asked = request("halt", data);
    return reached(asked !== null);
  }

  /* What the note said was under way is not. */
  function refused(which, reason) {
    if (asked !== null && which === asked) say(`거절 — ${reason}`);
  }

  /* 중지 only raises a flag at the bridge. The hold it ends is what takes it off screen. */
  function abort() {
    if (reached(send("halt", { cmd: "abort" }) !== null)) setAuto(false);
  }

  /* A pressed 자동 stays live whatever the machine would take, since pressing it again is 중지. */
  function setAuto(next) {
    autoRunning = next;
    autoButton.setAttribute("aria-pressed", String(next));
    autoButton.disabled = !ready && !next;
  }

  /* What the bridge says it would take now, less a request of ours it has
     not answered. */
  function setState(state) {
    const held = state.hold !== null;
    if (!held) lastArmed = null;
    /* 자동 ends with the hold it asked for, or with a request the bridge
       refused before any hold began. */
    ready = state.can.includes("advance") && !state.pending;
    setAuto(autoRunning && (held || Boolean(state.pending)));
    advanceButton.disabled = !ready;
    stepButton.disabled = !ready;
    abortButton.hidden = !state.can.includes("abort");
  }

  /* Whether an arming restates the last one of the same hold — the
     repeats of an 자동 run — which the log can then say quietly. */
  function armed(stops) {
    const key = stops.join(",");
    const again = key === lastArmed;
    lastArmed = key;
    return again;
  }

  function fillStops() {
    const previous = pick.value;
    const offered = new Set([""]);
    clear(pick);
    /* No stop is a choice, not merely the initial state: it is what
       launches a run that is meant to keep going. */
    const none = el("option", "", "정지 없음");
    none.value = "";
    pick.append(none);
    for (const stop of world.stops()) {
      /* One catalogue, two uses. Everything in it names a lane; only the
         entries backed by a firmware function name a place to halt, and
         the bridge says which those are rather than the client guessing
         from an id. */
      if (stop.stop === false) continue;
      const option = el("option", "", stop.label ? `${stop.id} — ${stop.label}` : stop.id);
      option.value = stop.id;
      pick.append(option);
      offered.add(stop.id);
    }
    /* A republish keeps the reader's choice; one this catalogue no longer
       offers is dropped, or a launch arms a stop the run cannot reach. */
    pick.value = offered.has(previous) ? previous : "";
  }

  const chosen = () => (pick.value ? [pick.value] : []);

  function reshape(parts) {
    if (parts.has("stops")) fillStops();
    if (!parts.has("limits")) return;
    countInput.max = String(world.limits().steps ?? "");
    count();
  }

  /* The reader's count, held inside the band and written back, so an
     entry outside it is corrected where it was typed. An empty box is
     not zero steps; it is the count they have not chosen. How far one
     request may reach is the bridge's to say, and nothing bounds it before. */
  function count() {
    const typed = Math.trunc(Number(countInput.value));
    const held = Math.min(typed >= 1 ? typed : STEP_COUNT, world.limits().steps ?? Infinity);
    countInput.value = String(held);
    return held;
  }

  /* Advancing needs an event to advance to: with nothing armed the machine
     would run on until the wait budget expired and stop nowhere. */
  function runTo(extra) {
    const stops = chosen();
    if (!stops.length) {
      say("정지 지점을 선택하세요");
      return false;
    }
    if (!halt({ cmd: "run", stops, ...extra })) return false;
    say(`대기 · ${stops.join(", ")}`);
    return true;
  }

  /* A timeline mark and the picker name the same catalogue entry, so
     stopping at a mark is the picker being set and advanced. */
  function stopAt(id) {
    pick.value = id;
    return runTo();
  }

  /* The machine moved past whatever the note and the 자동 toggle described. */
  function released() {
    setAuto(false);
    say("");
  }

  /* A refusal still on its way is of the last machine. */
  function newRun() {
    asked = null;
    released();
  }

  advanceButton.addEventListener("click", () => runTo());

  /* The bridge takes the batch one instruction at a time, each with its
     own timeout, so a large count holds the forward controls down for as
     long as it runs. */
  stepButton.addEventListener("click", () => {
    const steps = count();
    if (!halt({ cmd: "step", count: steps })) return;
    say(`${steps} 명령 진행 중`);
  });

  countInput.addEventListener("change", () => {
    save(STEP_KEY, String(count()));
  });

  autoButton.addEventListener("click", () => {
    if (autoRunning) {
      abort();
      return;
    }
    setAuto(true); /* before the request, which leaves live only the toggle that would end it */
    if (!runTo(AUTO)) setAuto(false);
  });

  abortButton.addEventListener("click", abort);

  /* Before the wire says anything: no machine to drive, no 자동 running,
     and nothing to say about either. The count a reader last chose is a
     reading habit, so it opens where they left it. */
  released();
  setState({ hold: null, can: [], pending: null });
  countInput.value = load(STEP_KEY) || "";
  count();

  return { setState, reshape, chosen, say, stopAt, released, newRun, armed, refused };
}
