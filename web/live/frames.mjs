/* What the page reads of the frames it was sent, against what they held. A field read and never sent is a name the
   two sides spell differently: the page draws its absence as an ordinary empty place, so nothing else says so. */

/* Where an object's keys are data rather than names: a topic, a family, a code, an address. */
const KEYED = new Set(["topo.observations", "topo.taxonomy", "topo.taxonomy.*", "topo.timers"]);

const held = new Set();
const asked = new Map(); // field -> the line that read it first
const twins = new WeakMap();

const isTree = (value) => value !== null && typeof value === "object";

/* What a reading carries beside its values: one shape whatever was read, each part sent only when it has something
   to say. The mask of what moved is shaped by the values, so its own fields are theirs. */
const BESIDE = new Set(["changed", "ts"]);
const MASK = "reading.changed";

/* A field by the topic and the place it stands at. A row holding rows of its own kind is one shape however deep. */
function fieldOf(tree, at, name) {
  if (Array.isArray(tree)) return `${at}[]`;
  if ("values" in tree && BESIDE.has(name)) return `reading.${name}`;
  const field = `${at}.${KEYED.has(at) ? "*" : name}`;
  return field.replace(/(\.children\[\])+(?=\.children$)/u, "");
}

function hold(tree, at) {
  if (!isTree(tree) || at === MASK) return;
  for (const name of Object.keys(tree)) {
    const field = fieldOf(tree, at, name);
    held.add(field);
    hold(tree[name], field);
  }
}

/* The same tree, noting each field the page reads of it. */
function noted(tree, at) {
  if (!isTree(tree) || at === MASK) return tree;
  if (twins.has(tree)) return twins.get(tree);
  const twin = new Proxy(tree, {
    get(target, name) {
      const got = Reflect.get(target, name);
      if (typeof name === "symbol" || typeof got === "function" || name === "toJSON") return got;
      const field = fieldOf(target, at, name);
      if (!Array.isArray(target) && !asked.has(field)) {
        asked.set(field, new Error().stack.match(/workbench\/js\/([^)\n]*)/u)?.[1]);
      }
      return noted(got, field);
    },
  });
  twins.set(tree, twin);
  return twin;
}

/* Every batch the page decodes from here on is noted. */
export function watchFrames() {
  const parse = JSON.parse;
  JSON.parse = (text, ...rest) => {
    const got = parse(text, ...rest);
    if (!Array.isArray(got) || !got[0]?.topic) return got;
    return got.map((frame) => {
      hold(frame.data, frame.topic);
      return { ...frame, data: noted(frame.data, frame.topic) };
    });
  };
}

export const neverSent = () =>
  [...asked].filter(([field]) => !held.has(field)).map(([field, line]) => `${field} (${line})`);
