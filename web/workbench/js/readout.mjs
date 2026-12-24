/* The words beside the strip: what the run holds, what the reader picked,
   and the offer to stop the machine where that mark is. */

import { budgetWords, elapsed, enumName } from "./format.mjs";

const WAITING = "트레이스 대기";

export function createReadout({ held, picked, stopButton, readings, request, onStop }) {
  let marked = null; /* the event a picked mark names, for "stop here" */
  let chosen = null; /* the mark on the line, and the question asked about it */

  stopButton.addEventListener("click", () => {
    if (marked) onStop(marked);
  });

  /* What the bridge decoded, as `name=value`. A duration reads as one, an exception class by its name, and a
     field holding nothing says so. */
  function said(name, value, taxonomy) {
    if (value === null) return "—";
    if (name === "ticks") {
      const us = readings.micros(value);
      return us === null ? value : elapsed(us);
    }
    return (name === "ec" && enumName(taxonomy, "esr_ec", value)) || value;
  }

  function mark(event) {
    marked = event;
    stopButton.hidden = !event;
    stopButton.title = event ? `다음 ${event}에서 정지` : "";
  }

  /* The tip belongs to the line it explains: one without the other
     would outlive it across a run boundary. It opens with the line
     itself, which a narrow window cuts. */
  function holds(text, title = "", overrun = false) {
    held.textContent = text;
    held.title = title ? `${text}\n${title}` : text;
    /* The declared horizon and the observed stall side by side, with the
       crossing marked. */
    held.classList.toggle("over", overrun);
  }

  function say(text) {
    picked.textContent = text;
    chosen = null; /* whatever is still on its way is about a line no longer here */
  }

  function clear() {
    say("");
    mark(null);
  }

  return {
    summary({ span, budget }) {
      const count = span.full ? `${span.n} 레코드 · 지평선 도달` : `${span.n} 레코드`;
      const words = budget ? budgetWords(budget) : { text: "", title: "" };
      holds(words.text ? `${count} · ${words.text}` : count, words.title, Boolean(budget?.overrun));
    },
    say,
    /* The chain, not the mark. What a reader takes from the strip is
       `bind → +111us inject`, and the neighbours arrive with the
       selection precisely so this line can say it. The gap is always
       the real one, whatever rate the cursor is being moved at. What the
       record holds follows, once the bridge has said it. */
    record(choice) {
      const { record } = choice;
      const ahead = choice.next ? ` → ${choice.next.id}` : "";
      const gap = choice.dt === null || choice.dt === undefined ? "" : ` · Δt ${choice.dt}us`;
      const where = choice.total ? ` · ${choice.index + 1}/${choice.total}` : "";
      say(`${record.id}${ahead} · cpu${record.cpu}${gap}${where}`);
      chosen = { record, asked: { from: record.ts, to: record.ts } };
      request(chosen.asked);
      /* The picked moment is a stop point too, where the catalogue says
         the firmware has a symbol for it; arming a lane without one would
         clear every breakpoint. */
      mark(record.stop ? record.id : null);
    },
    /* The records of one instant: the picked one is told from the rest by its kind and its core. */
    answer({ records = [] }, asked, taxonomy) {
      if (!chosen || asked !== chosen.asked) return;
      const { id, cpu } = chosen.record;
      const found = records.find((record) => record.event === id && record.cpu === cpu);
      const words = Object.entries(found ?? {})
        .filter(([name]) => !["event", "cpu", "ts"].includes(name))
        .map(([name, value]) => `${name}=${said(name, value, taxonomy)}`);
      if (words.length) picked.textContent += ` · ${words.join(" ")}`;
      chosen = null;
    },
    clear,
    /* Stopping at the mark is a run toward it, so it is offered as one. */
    setState({ can, pending }) {
      stopButton.disabled = !can.includes("advance") || Boolean(pending);
    },
    newRun() {
      holds(WAITING);
      clear();
    },
  };
}
