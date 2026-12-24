/* What the bridge says a run is made of (its guests, its board, its manifest and vocabularies) in one copy for
   every view. The session writes; a view reads, and redraws when told that a part it draws has changed. */

/* The parts of a topology a view may ask for, each as it reads until a topology has said it. */
const UNSAID = {
  demo: "", variant: "", description: "", guests: [], board: null, catalog: [], stops: [],
  taxonomy: {}, timers: {}, limits: {}, command: null, memory: null, observations: null,
};
const PARTS = Object.keys(UNSAID);

/* Some manifests name a guest after its slot, which every view already says beside the name. */
const named = (guest) => ({ ...guest, name: guest.name === `vm${guest.slot}` ? "" : (guest.name ?? "") });

export function createWorld() {
  let held = UNSAID;
  let told = {}; /* each part as text, by which a change is known */
  const unknown = new Set(); /* topics a view asked about that the manifest does not declare */

  return {
    /* Answers with the parts that changed, which is every one of them for the first topology of a session. */
    adopt(topology) {
      const changed = new Set();
      const next = { ...held };
      for (const part of PARTS) {
        const said = topology[part] ?? UNSAID[part];
        const text = JSON.stringify(said);
        if (text === told[part]) continue;
        told[part] = text;
        next[part] = part === "guests" ? said.map(named) : said;
        changed.add(part);
      }
      held = next;
      if (changed.has("observations")) unknown.clear();
      return changed;
    },

    clear() {
      held = UNSAID;
      told = {};
    },

    ...Object.fromEntries(PARTS.map((part) => [part, () => held[part]])),

    /* Console lines carry a firmware-tagged VM slot; one the board cannot host is guest text that merely looks
       like a tag, and mints no tab and no card. */
    hosts: (vm) => Number.isInteger(vm) && vm >= 0 && vm < (held.board?.max_guests ?? 0),

    observationOf: (topic) => held.observations?.[topic],

    /* A view names what it reads, once a manifest has arrived. An undeclared topic would draw an ordinary surface
       that never fills, so it is said, once per name per manifest. */
    expectTopics(topics) {
      if (held.observations === null) return;
      for (const topic of topics) {
        if (topic in held.observations || unknown.has(topic)) continue;
        unknown.add(topic);
        console.error(`the screen asks about ${topic}, which the manifest does not declare`);
      }
    },
  };
}
