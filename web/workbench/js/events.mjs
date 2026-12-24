import { clear, el, stamp } from "./format.mjs";
import { StreamLog, stampOf } from "./primitives/stream_log.mjs";

const ROW_CAP = 2000;
/* UI-local chip for lifecycle rows: not part of the bridge taxonomy. */
const LIFE = "LIFE";

export function createEvents({ list, filters, resetButton, clearButton, world }) {
  /* Badges the user switched off. */
  const muted = new Set();
  /* Badges the board is asking to see, or null for "no narrowing". */
  let narrowed = null;
  const chips = new Map();
  let layers = new Map(); /* badge -> whose work it is, in the bridge's words */
  const hidden = (name) => muted.has(name) || (narrowed !== null && !narrowed.has(name));
  const stream = new StreamLog({ container: list, lineCap: ROW_CAP });

  function placeholder() {
    if (list.childElementCount) return;
    list.append(el("div", "empty", "이벤트 없음 — 타깃을 실행하면 채워집니다."));
  }

  /* Whether a row is on screen. One rule, because two — a badge filter
     and a time cursor — would each decide half of it and the second to
     run would undo the first. An unstamped row sits on no run clock, so
     only the filter can hide it. */
  const shows = (row) => {
    const at = stampOf(row);
    return !hidden(row.dataset.badge) && (at === null || at <= (stream.cut ?? Infinity));
  };

  function refresh() {
    for (const row of stream.rows()) {
      if (row.dataset.badge) row.hidden = !shows(row);
    }
    /* Hidden by this rule rather than by the cut, so the stream has to
       take the count of what is left over again. */
    stream.restyled();
  }

  /* Show only these badges, or pass null to stop narrowing. What the
     user muted stays muted either way. */
  function narrow(names) {
    narrowed = names === null ? null : new Set(names);
    refresh();
    filters.classList.toggle("narrowed", narrowed !== null);
  }

  /* Hide everything after `ts`, the future of where the reader is looking,
     without dropping it: the cursor moves both ways. Only rows that changed
     side are touched, since the badge filter has not moved. */
  function cutAt(ts) {
    stream.cutTo(ts, (row) => {
      row.hidden = !shows(row);
    });
  }

  function makeChip(name) {
    const chip = el("button", "fchip", name);
    chip.type = "button";
    chip.title = `${name} 표시 전환`;
    chip.dataset.layer = layers.get(name) ?? "";
    chip.setAttribute("aria-pressed", String(!muted.has(name)));
    chip.addEventListener("click", () => {
      if (muted.has(name)) muted.delete(name);
      else muted.add(name);
      chip.setAttribute("aria-pressed", String(!muted.has(name)));
      refresh();
    });
    chips.set(name, chip);
    return chip;
  }

  /* The filter row is the bridge's badge vocabulary. */
  function reshape(parts) {
    if (!parts.has("taxonomy")) return;
    layers = new Map((world.taxonomy().badges ?? []).map(({ name, layer }) => [name, layer]));
    const names = [...layers.keys()];
    for (const name of [...muted]) {
      /* Its chip is gone; its rows must not stay hidden. */
      if (name !== LIFE && !names.includes(name)) muted.delete(name);
    }
    clear(filters);
    chips.clear();
    for (const name of names) filters.append(makeChip(name));
    filters.append(makeChip(LIFE));
    if (!names.length) filters.append(el("span", "empty", "배지 정보 대기 중"));
    refresh(); /* a chip that vanished must not leave its rows hidden */
  }

  function addRow({ ts, badge, severity, message, fields, dim, local }) {
    const name = badge ? String(badge) : "?";
    if (list.firstElementChild?.classList.contains("empty")) {
      list.removeChild(list.firstElementChild);
    }
    const row = el("div", dim ? "erow dim" : "erow");
    row.dataset.badge = name;
    if (severity) row.dataset.sev = String(severity);
    row.dataset.layer = layers.get(name) ?? "";
    row.append(el("span", "et", stamp(ts)));
    row.append(el("span", "eb", name));
    row.append(el("span", "em", message === undefined || message === null ? "" : message));
    if (fields && typeof fields === "object") {
      for (const [key, value] of Object.entries(fields)) {
        row.append(el("span", "ef", `${key}=${value}`));
      }
    }
    /* Stamped by the stream with the moment it describes, so a cursor
       moved into the past does not leave the log showing what the
       machine had not done yet. This session's own remarks go unstamped:
       they are not moments in the run. */
    stream.append(row, local ? undefined : (ts ?? 0));
    row.hidden = !shows(row);
  }

  /* One scroll write per batch; `stick` follows the scroll listener. */
  function settle() {
    stream.settle();
  }


  /* A classified console event straight off the wire. */
  function addEvent(ts, data) {
    addRow({
      ts,
      badge: data.badge,
      severity: data.severity,
      message: data.message,
      fields: data.fields,
    });
  }

  /* A lifecycle or bridge notice, rendered under the UI-local chip. */
  function addNotice(ts, message, options = {}) {
    addRow({
      ts,
      badge: LIFE,
      severity: options.severity || "INFO",
      message,
      fields: options.fields,
      dim: Boolean(options.dim),
      local: true,
    });
  }

  function newSession() {
    stream.clear();
    placeholder();
  }

  resetButton.addEventListener("click", () => {
    muted.clear();
    for (const chip of chips.values()) chip.setAttribute("aria-pressed", "true");
    refresh();
  });
  clearButton.addEventListener("click", newSession);

  placeholder();
  return { reshape, addEvent, addNotice, settle, newSession, narrow, cutAt };
}
