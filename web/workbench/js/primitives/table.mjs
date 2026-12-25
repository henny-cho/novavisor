/* Shared table engine: live tables with provenance tracking and mask-based
   moved cell highlighting. Values render exactly as decoded. */

import { el } from "../format.mjs";
import { Cell, plain, read } from "../cursor.mjs";

/* A cell handed to table() with no provenance: an authoring fault. */
export class BareCell extends TypeError {}

export function table(headers, rows, options = {}) {
  const node = el("table", options.className || "ptable");
  const head = el("tr");
  for (const header of headers) head.append(el("th", "", header));
  node.append(head);
  for (const cells of rows) {
    const row = el("tr");
    for (const cell of cells) {
      if (!(cell instanceof Cell)) {
        throw new BareCell(`table cell is neither a cursor nor plain(): ${String(cell)}`);
      }
      const shown = el("td", cell.moved ? "moved" : "", read(cell));
      if (cell.title) shown.title = cell.title;
      row.append(shown);
    }
    node.append(row);
  }
  return node;
}

/* A line of text carrying the provenance mark, and the raw reading
   behind it where the words on screen are a conversion of one. */
const line = (className, text, moved, hint) => {
  const node = el("div", moved ? `${className} moved` : className, text);
  if (hint) node.title = hint;
  return node;
};

export const section = (title, moved = false, hint = "") => line("psec-h", title, moved, hint);

export const note = (text, moved = false, hint = "") => line("pnote", text, moved, hint);

/* Every field name the records in a list carry, in first-seen order. */
const columnsOf = (items) => [
  ...new Set(
    items.flatMap((item) =>
      item && typeof item === "object" && !Array.isArray(item) ? Object.keys(item) : [],
    ),
  ),
];

/* Generic table renderer for a topic no drawer draws itself. `entries` are the elements of its outer list to draw,
   each under its name, and `dated`, for one that shadows something else, says how old an element is. */
export function generic(cursor, entries, dated = null) {
  const age = dated ? ["시점"] : [];
  const aged = (at) => (dated ? [plain(dated(at) ?? "—")] : []);
  const held = cursor.shown;
  if (Array.isArray(held)) {
    const drawn = entries.map(({ at }) => held[at]);
    /* A list per core or per VM of records — a list register shadow, a
       timer queue — flattened with the outer index as its first column,
       so the reading is one table and not a JSON blob per core. Elements
       that are not records fall through to the two-column form below. */
    const inner = drawn.some(Array.isArray) ? columnsOf(drawn.flat()) : [];
    const columns = inner.length ? inner : columnsOf(drawn);
    const cells = (row) => (columns.length ? columns.map((key) => row.get(key)) : [row]);
    return table(
      ["#", ...(columns.length ? columns : ["value"]), ...age],
      entries.flatMap(({ at, name }) => {
        const row = cursor.get(at);
        return (inner.length ? row.rows() : [row]).map((item) => [plain(name), ...cells(item), ...aged(at)]);
      }),
    );
  }
  if (held && typeof held === "object") {
    return table(
      ["key", "value"],
      cursor.keys().map((key) => [plain(key), cursor.get(key)]),
    );
  }
  return note(read(cursor), cursor.moved, cursor.title);
}
