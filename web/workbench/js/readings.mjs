/* What the machine last said, in one copy for every view: each topic's value, what moved in it between two
   stops, and the clock its instants are on. The session writes, each write answering with the topics whose
   drawing it changed; a view only reads. */

import { Cursor } from "./cursor.mjs";
import { elapsed, micros as lengthOf, placed, signed } from "./format.mjs";

export function createReadings(world) {
  const values = new Map(); /* topic -> the value as decoded */
  const samples = new Map(); /* topic -> {ts, at, src}: when it was taken, and by which layer */
  const moved = new Map(); /* topic -> the mask of what moved, true only of the two stops it was measured across */
  let rate = 0;
  let reckoned = null; /* the instant the words on screen count from */

  const micros = (ticks) => lengthOf(ticks, rate);

  /* The newest instant any reading was taken at, null while none carries one. */
  function now() {
    let found = null;
    for (const { at } of samples.values()) {
      if (at !== undefined && (found === null || at > found)) found = at;
    }
    return found;
  }

  /* How a topic's counter values read, in the manifest's own words: a stamp is an instant against the one given
     or the newest held, a duration is the length it counts. Raw ticks stay in the tooltip, and in the cell until
     the clock's rate is known: dividing by no frequency is a guess. */
  function wordsFor(topic, against) {
    const { stamps = [], durations = [] } = world.observationOf(topic) ?? {};
    if (!stamps.length && !durations.length) return null;
    const from = stamps.length ? (against ?? now()) : null;
    const instantly = against === null ? placed : signed;
    return (key, shown) => {
      const instant = stamps.includes(key);
      if (typeof shown !== "number" || !(instant || durations.includes(key))) return null;
      /* Nothing has been at a stamp of zero, and no stamp can be placed at all until some reading carries an
         instant of its own. */
      if (instant && (!shown || from === null)) return null;
      const us = micros(instant ? shown - from : shown);
      if (us === null) return null;
      return { text: (instant ? instantly : elapsed)(us), title: `${shown}틱` };
    };
  }

  return {
    /* Snapshots only: a delta would stand in for the whole value. */
    apply({ kind, topic, ts, src, data }) {
      if (kind !== "snapshot" || data?.values === undefined) return [];
      values.set(topic, data.values);
      /* `at` is the firmware's clock, the publisher's stamp or a halt sweep's floor. Absent is not zero. */
      samples.set(topic, { ts, src, at: typeof data.ts === "number" ? data.ts : undefined });
      /* Absent on the first stop of a run; `false` or `{}` when a stop genuinely moved nothing. */
      if (data.changed !== undefined) moved.set(topic, data.changed);
      return [topic];
    },

    /* Topics the run had not read yet at the cursor, so no later value shows at that moment. */
    forget(topics) {
      const held = topics.filter((topic) => values.has(topic));
      for (const store of [values, samples, moved]) for (const topic of held) store.delete(topic);
      return held;
    },

    clearMoved() {
      const topics = [...moved.keys()];
      moved.clear();
      return topics;
    },

    setClock(hz) {
      if (!hz || hz === rate) return [];
      rate = hz;
      return [...values.keys()];
    },

    /* The topics that hold an instant, once now() has moved since this was last asked: each is a length from it,
       and grows while its own topic says nothing. */
    aged() {
      const at = now();
      if (at === reckoned) return [];
      reckoned = at;
      return [...values.keys()].filter((topic) => world.observationOf(topic)?.stamps);
    },

    /* The clock goes too: the next machine says its own, and until then ticks are ticks. */
    newRun() {
      for (const store of [values, samples, moved]) store.clear();
      rate = 0;
      reckoned = null;
    },

    /* The only way into a value, and never a bare one: what moved in it and how it reads as time come along. */
    at: (topic, against = null) => new Cursor(values.get(topic), moved.get(topic), wordsFor(topic, against)),
    sample: (topic) => samples.get(topic),
    now,
    /* How long ago an instant was, null until the present and the clock's rate are known. Every instant a reading
       was taken at is a floor, so one that has only just come can lie ahead of them all. */
    since(instant) {
      const at = now();
      return at === null ? null : micros(Math.max(0, at - instant));
    },
    hz: () => rate,
    micros,
  };
}
