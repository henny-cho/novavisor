/* A reading as a view takes it: the value, whether it moved, and the words it
   reads as. No drawing here, so whatever holds the values can hand them out. */

/* How a decoded value reads: a flag as a mark, anything structured as
   its JSON, absent as an em dash. */
function fmt(shown) {
  if (typeof shown === "boolean") return shown ? "●" : "·";
  if (shown !== null && typeof shown === "object") return JSON.stringify(shown);
  return String(shown ?? "—");
}

/* One cell: what to show, and whether it moved. `text` is the words a
   converted value reads as, with `title` keeping the raw reading. */
export class Cell {
  constructor(shown, moved = false) {
    this.shown = shown;
    this.moved = Boolean(moved);
    this.text = null;
    this.title = "";
  }
}

/* What a cell reads as: its own words where it has them, else the value. */
export const read = (cell) => cell.text ?? fmt(cell.shown);

/* A reading and the mask of what moved in it, walked together. `unit` is
   how this topic's numbers read as time — the manifest's own words, since
   a counter value carries none — keyed by where the walk arrived, and
   handed down so every cell gets it wherever a renderer picks it up. */
export class Cursor extends Cell {
  constructor(shown, mask, unit = null, key = "") {
    super(shown, mask === true);
    this.mask = mask;
    this.unit = unit;
    const said = unit?.(key, shown);
    if (said) {
      this.text = said.text;
      this.title = said.title;
    }
  }

  /* A child by key or index. true at a node means the node itself changed shape. */
  get(key) {
    const inner = this.mask === true ? true : this.mask?.[String(key)];
    /* An element of an array is one of the reading's own values, which
       the manifest names ""; a member of a record is its named field. */
    const named = Array.isArray(this.shown) ? "" : String(key);
    return new Cursor(this.shown?.[key], inner, this.unit, named);
  }

  /* An array's elements, as cursors. */
  rows() {
    return Array.isArray(this.shown) ? this.shown.map((_, index) => this.get(index)) : [];
  }

  keys() {
    return this.shown && typeof this.shown === "object" ? Object.keys(this.shown) : [];
  }
}

/* A cell with no provenance (a label, row index, unit, etc.). */
export const plain = (shown) => new Cell(shown, false);
