/* The words beside the strip: what the run holds, what the reader picked,
   and the offer to stop the machine where that mark is. */

import { budgetWords, timerName } from "./format.mjs";

const WAITING = "트레이스 대기";

export function createReadout({ held, picked, stopButton, onStop }) {
  let marked = null; /* the event a picked mark names, for "stop here" */

  stopButton.addEventListener("click", () => {
    if (marked) onStop(marked);
  });

  /* The catalogue names the record's three words; an unnamed position
     holds nothing for that event. Naming happens there and not here, so
     the UI never learns a layout the bridge already knows. */
  function fieldsOf(record, timers) {
    const values = [record.a, record.b, record.c];
    return (record.fields || [])
      .map((name, index) => {
        if (!name) return "";
        const value = values[index] ?? 0;
        return `${name}=${name === record.timer ? timerName(timers, value) : value}`;
      })
      .filter(Boolean)
      .join(" ");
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

  function clear() {
    picked.textContent = "";
    mark(null);
  }

  return {
    summary({ span, budget }) {
      const count = span.full ? `${span.n} 레코드 · 지평선 도달` : `${span.n} 레코드`;
      const words = budget ? budgetWords(budget) : { text: "", title: "" };
      holds(words.text ? `${count} · ${words.text}` : count, words.title, Boolean(budget?.overrun));
    },
    say(text) {
      picked.textContent = text;
    },
    /* The chain, not the mark. What a reader takes from the strip is
       `bind → +111us inject`, and the neighbours arrive with the
       selection precisely so this line can say it. The gap is always
       the real one, whatever rate the cursor is being moved at. */
    record(choice, timers) {
      const { record } = choice;
      const ahead = choice.next ? ` → ${choice.next.id}` : "";
      const gap = choice.dt === null || choice.dt === undefined ? "" : ` · Δt ${choice.dt}us`;
      const where = choice.total ? ` · ${choice.index + 1}/${choice.total}` : "";
      picked.textContent =
        `${record.id}${ahead} · cpu${record.cpu}${gap}${where} · ${fieldsOf(record, timers)}`;
      /* The picked moment is a stop point too, where the catalogue says
         the firmware has a symbol for it; arming a lane without one would
         clear every breakpoint. */
      mark(record.stop ? record.id : null);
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
