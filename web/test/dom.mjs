/* A DOM small enough to read: a tree with identity, holding only members some
   module under test touches. Where a browser's behaviour would hide a fault it
   is copied, not approximated: a <select> reports its first option's value. */

class Style {
  constructor() {
    this.properties = new Map();
  }

  setProperty(name, value) {
    this.properties.set(name, value);
  }

  getPropertyValue(name) {
    return this.properties.get(name) ?? "";
  }
}

/* A child that is text and nothing else: it carries its own string and
   answers to none of the element accessors. */
class Text {
  constructor(data) {
    this.own = String(data);
    this.parentNode = null;
  }

  get textContent() {
    return this.own;
  }

  set textContent(value) {
    this.own = String(value);
  }
}

/* Every node asked for its geometry since a test last cleared the list. In a
   browser each is a layout forced on the spot. */
export const layoutReads = [];

class Element {
  constructor(tagName) {
    this.tagName = String(tagName).toUpperCase();
    this.children = [];
    this.parentNode = null;
    this.attributes = new Map();
    this.handlers = new Map();
    this.dataset = {};
    this.style = new Style();
    this.classes = new Set();
    this.own = ""; /* text set directly on this node */
    this.hidden = false;
    this.focused = false;
    this._scrollHeight = 0;
    this._clientHeight = 0;
    this._scrollTop = 0;
    /* What getBoundingClientRect answers; a test that cares sets it. */
    this.rect = { left: 0, top: 0, width: 0, height: 0 };
    /* A text field reads back as empty before anything is typed, as the
       real one does; a view that sends `${input.value}` must not be able
       to send the word "undefined" here and pass. A <select> keeps
       reporting undefined — that is what the option rule below reads. */
    if (this.tagName === "INPUT") this.value = "";
    this.classList = {
      add: (...names) => names.forEach((name) => this.classes.add(name)),
      remove: (...names) => names.forEach((name) => this.classes.delete(name)),
      contains: (name) => this.classes.has(name),
      toggle: (name, force) => {
        const on = force === undefined ? !this.classes.has(name) : Boolean(force);
        if (on) this.classes.add(name);
        else this.classes.delete(name);
        return on;
      },
    };
  }

  /* A scroller lands where it can, as a browser's does: told to go past
     the bottom, it stops at scrollHeight − clientHeight — and when the
     bottom moves above it, it is moved there and says so with a scroll. */
  get scrollTop() {
    layoutReads.push(this);
    return this._scrollTop;
  }

  set scrollTop(value) {
    const bottom = Math.max(0, this._scrollHeight - this._clientHeight);
    this._scrollTop = Math.max(0, Math.min(Number(value) || 0, bottom));
  }

  get scrollHeight() {
    layoutReads.push(this);
    return this._scrollHeight;
  }

  set scrollHeight(value) {
    this._scrollHeight = value;
    this.reclamp();
  }

  get clientHeight() {
    layoutReads.push(this);
    return this._clientHeight;
  }

  set clientHeight(value) {
    this._clientHeight = value;
    this.reclamp();
  }

  reclamp() {
    const was = this._scrollTop;
    this.scrollTop = was;
    if (this._scrollTop !== was) fire(this, "scroll");
  }

  get className() {
    return [...this.classes].join(" ");
  }

  set className(value) {
    this.classes = new Set(String(value).split(/\s+/u).filter(Boolean));
  }

  get textContent() {
    return this.own + this.children.map((child) => child.textContent).join("");
  }

  set textContent(value) {
    this.children = [];
    this.own = String(value);
  }

  get firstChild() {
    return this.children[0] ?? null;
  }

  get firstElementChild() {
    return this.elementChildren[0] ?? null;
  }

  get lastElementChild() {
    return this.elementChildren.at(-1) ?? null;
  }

  get childElementCount() {
    return this.elementChildren.length;
  }

  /* Text nodes are children too, and every accessor with "element" in
     its name skips them, as a browser's does. */
  get elementChildren() {
    return this.children.filter((child) => child instanceof Element);
  }

  /* Sibling links and connectedness, for the log cut: it walks out from
     the boundary it last found rather than over every row, and drops
     the boundary when the cap has trimmed it away. */
  get nextElementSibling() {
    return this.#sibling(1);
  }

  get previousElementSibling() {
    return this.#sibling(-1);
  }

  get isConnected() {
    return this.parentNode !== null;
  }

  get parentElement() {
    return this.parentNode instanceof Element ? this.parentNode : null;
  }

  #sibling(step) {
    const kin = this.parentNode?.elementChildren;
    if (!kin) return null;
    return kin[kin.indexOf(this) + step] ?? null;
  }

  /* A picker's choices; no other element has them. */
  get options() {
    return this.tagName === "SELECT" ? this.elementChildren : undefined;
  }

  append(...nodes) {
    for (const node of nodes) {
      node.parentNode = this;
      this.children.push(node);
      /* A picker with no selection answers with its first option. */
      if (this.tagName === "SELECT" && node.tagName === "OPTION" && this.value === undefined) {
        this.value = node.value;
      }
    }
  }

  remove() {
    this.parentNode?.removeChild(this);
  }

  removeChild(node) {
    this.children = this.children.filter((child) => child !== node);
    node.parentNode = null;
    return node;
  }

  setAttribute(name, value) {
    this.attributes.set(name, String(value));
  }

  getAttribute(name) {
    return this.attributes.get(name) ?? null;
  }

  addEventListener(type, handler) {
    if (!this.handlers.has(type)) this.handlers.set(type, []);
    this.handlers.get(type).push(handler);
  }

  setPointerCapture() {}

  focus() {
    this.focused = true;
  }

  click() {
    fire(this, "click", { target: this });
  }

  getBoundingClientRect() {
    layoutReads.push(this);
    const { left, top, width, height } = this.rect;
    return { left, top, width, height, right: left + width, bottom: top + height };
  }

  closest(selector) {
    const field = /^\[data-([a-z]+)\]$/u.exec(selector)?.[1];
    if (!field) throw new Error(`unsupported selector: ${selector}`);
    let node = this;
    while (node && !(field in node.dataset)) node = node.parentElement;
    return node;
  }

  /* One class selector, which is all any view asks for. Anything else
     throws rather than answering nothing, so a widened query fails here
     instead of quietly matching. */
  querySelector(selector) {
    if (!selector.startsWith(".")) throw new Error(`unsupported selector: ${selector}`);
    return find(this, selector.slice(1));
  }
}

/* The measurements no view takes today: they answer zero, and count all the same. */
for (const name of [
  "offsetWidth", "offsetHeight", "offsetTop", "offsetLeft",
  "clientWidth", "clientTop", "clientLeft", "scrollWidth", "scrollLeft",
]) {
  Object.defineProperty(Element.prototype, name, {
    get() {
      layoutReads.push(this);
      return 0;
    },
  });
}

/* A canvas is measured and drawn on; nothing reads back what was
   painted, so the context only has to exist and not throw. */
class Canvas extends Element {
  constructor() {
    super("canvas");
    this.width = 0;
    this.height = 0;
    this.tabIndex = 0;
  }

  getContext() {
    const pen = {
      canvas: this,
      clearRect() {},
      fillRect() {},
      fillText() {},
      beginPath() {},
      moveTo() {},
      lineTo() {},
      stroke() {},
      createPattern: () => ({ pattern: true }),
    };
    return pen;
  }
}

class Document {
  constructor() {
    this.documentElement = new Element("html");
    this.body = new Element("body");
    this.pending = null;
  }

  /* Stage a fault where a view is building. No value the bridge can
     send makes a panel renderer throw — that is what the provenance kit
     is for — so this is the only honest way to ask what the drawer does
     when one does. */
  failOn(tag, error) {
    this.pending = { tag, error };
  }

  getElementById(id) {
    return walk(this.documentElement).find((node) => node.id === id) ?? null;
  }

  /* `.class[data-name]`, the one shape a module asks the page for. */
  querySelectorAll(selector) {
    const [, className, field] = /^\.([\w-]+)\[data-([a-z]+)\]$/u.exec(selector) ?? [];
    if (!className) throw new Error(`unsupported selector: ${selector}`);
    return walk(this.documentElement).filter(
      (node) => node.classes.has(className) && field in node.dataset,
    );
  }

  createTextNode(data) {
    return new Text(data);
  }

  /* The wires are SVG. Nothing here depends on the namespace, so the
     element is the same one a tag name makes. */
  createElementNS(_namespace, tag) {
    return this.createElement(tag);
  }

  createElement(tag) {
    if (this.pending && this.pending.tag === tag) {
      const { error } = this.pending;
      this.pending = null;
      throw error;
    }
    return tag === "canvas" ? new Canvas() : new Element(tag);
  }
}

class Storage {
  constructor() {
    this.held = new Map();
  }

  getItem(key) {
    return this.held.has(key) ? this.held.get(key) : null;
  }

  setItem(key, value) {
    this.held.set(key, String(value));
  }
}

/* What the browser tells whoever watches a node's size, once the frame has laid it out. */
export const resized = (node) => {
  for (const observer of node.observers ?? []) observer.notify([]);
};

/* Frames run where they were asked for: nothing under test paints, so a
   deferred frame would only make a test wait to observe the same thing.
   A test about the deferral itself replaces this with a queue. */
export function installDom() {
  const document = new Document();
  globalThis.document = document;
  globalThis.window = globalThis;
  globalThis.devicePixelRatio = 1;
  globalThis.localStorage = new Storage();
  globalThis.getComputedStyle = (node) => {
    layoutReads.push(node);
    const style = Object.assign(new Style(), { paddingTop: "0px", paddingBottom: "0px" });
    style.setProperty("--fs-meta", "11px");
    return style;
  };
  globalThis.requestAnimationFrame = (frame) => {
    frame();
    return 0;
  };
  globalThis.ResizeObserver = class {
    constructor(notify) {
      this.notify = notify;
    }

    observe(node) {
      (node.observers ??= []).push(this);
    }

    unobserve(node) {
      node.observers = node.observers.filter((other) => other !== this);
    }

    disconnect() {}
  };
  return document;
}

const TAG = /<(\/?)([a-z][a-z0-9]*)((?:\s+[\w-]+(?:="[^"]*")?)*)\s*>([^<]*)/gu;
const ATTRIBUTE = /([\w-]+)(?:="([^"]*)")?/gu;
const CHILDLESS = new Set(["input", "link", "meta"]);

/* The document as it ships, so a module reaching for an element finds the
   one the page has, or none. */
export function installPage(html) {
  const document = installDom();
  let at = document.documentElement;
  for (const [, closing, tag, attributes, text] of html.replace(/<!--[^]*?-->/gu, "").matchAll(TAG)) {
    if (closing) {
      at = at.parentNode ?? at;
      continue;
    }
    const node = tag === "html" ? at : document.createElement(tag);
    for (const [, name, value = ""] of attributes.matchAll(ATTRIBUTE)) {
      if (name === "class") node.className = value;
      else if (name === "id" || name === "hidden") node[name] = value || true;
      else if (name.startsWith("data-")) node.dataset[name.slice(5).replace(/-(.)/gu, (_, c) => c.toUpperCase())] = value;
      else node.setAttribute(name, value);
    }
    node.own = text.trim();
    if (node === at) continue;
    if (tag === "body") document.body = node;
    at.append(node);
    if (!CHILDLESS.has(tag)) at = node;
  }
  return document;
}

export const element = (tag) => globalThis.document.createElement(tag);

/* What a listener the module registered would receive. */
export function fire(node, type, event = {}) {
  /* A browser delivers no gesture to a disabled control. Without that
     here, a test could click a button the page had already refused —
     and pass over a control left live by mistake. */
  if (node.disabled) return;
  for (const handler of node.handlers.get(type) ?? []) handler(event);
}

/* The same gesture as the page delivers it: at the node, then at everything
   around it, all of them told where it landed. */
export function bubble(node, type, event = {}) {
  const travelling = { ...gesture(event), target: node, stopPropagation: () => (stopped = true) };
  let stopped = false;
  for (let at = node; at && !stopped; at = at.parentElement) fire(at, type, travelling);
}

/* A gesture that remembers whether the handler stopped the page from
   acting on it — submitting the form, typing the letter. Without this
   the call is a no-op stub and the refusal is invisible. */
export function gesture(fields = {}) {
  const event = { ...fields, prevented: false };
  event.preventDefault = () => {
    event.prevented = true;
  };
  return event;
}

export function walk(node, seen = []) {
  seen.push(node);
  for (const child of node.elementChildren) walk(child, seen);
  return seen;
}

export const findAll = (node, className) =>
  walk(node).filter((found) => found !== node && found.classes.has(className));

export const find = (node, className) => findAll(node, className)[0] ?? null;

const byTag = (node, tagName) =>
  walk(node).filter((found) => found.tagName === tagName.toUpperCase());

/* What a reader sees of a node: a view hides one and leaves its last words in it. */
export const visible = (node) =>
  node.hidden || node.style?.display === "none"
    ? ""
    : node.own + (node.children ?? []).map(visible).join("");

/* A table's body as text, row by row, which is how a reader checks one.
   The header is `th` and drops out by itself. */
export const rowsOf = (table) =>
  byTag(table, "tr")
    .map((row) => byTag(row, "td").map((cell) => cell.textContent))
    .filter((cells) => cells.length);

export const movedIn = (table) =>
  byTag(table, "td")
    .filter((cell) => cell.classes.has("moved"))
    .map((cell) => cell.textContent);
