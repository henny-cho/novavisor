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

/* Generic table renderer for a topic no drawer draws itself. `dated`, for one that shadows something else, says
   how old an element of its outer list is. */
export function generic(cursor, dated = null) {
  const age = dated ? ["시점"] : [];
  const aged = (index) => (dated ? [plain(dated(index) ?? "—")] : []);
  const held = cursor.shown;
  if (Array.isArray(held)) {
    const rows = cursor.rows();
    /* A list per core or per VM of records — a list register shadow, a
       timer queue — flattened with the outer index as its first column,
       so the reading is one table and not a JSON blob per core. Elements
       that are not records fall through to the two-column form below. */
    const inner = held.some(Array.isArray) ? columnsOf(held.flat()) : [];
    if (inner.length) {
      const flat = [];
      rows.forEach((row, index) =>
        row.rows().forEach((item) => flat.push([plain(index), ...inner.map((key) => item.get(key)), ...aged(index)])),
      );
      return table(["#", ...inner, ...age], flat);
    }
    const columns = columnsOf(held);
    if (!columns.length) {
      return table(["#", "value", ...age], rows.map((row, index) => [plain(index), row, ...aged(index)]));
    }
    return table(
      ["#", ...columns, ...age],
      rows.map((row, index) => [plain(index), ...columns.map((key) => row.get(key)), ...aged(index)]),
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
