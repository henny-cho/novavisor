/* What the topology said about the machine, installed once for anything that
   asks: the slot rule, asked of every console line, and the manifest, asked
   of every topic a screen names. The rest goes to the view that draws it. */

/* Console lines carry a firmware-tagged VM slot; anything the board
   cannot host is guest text that merely looks like a tag, and must not
   mint tabs or cards. How many slots exist is the board's own answer, so
   nothing is hostable before a topology arrives. */
let guestSlots = 0;

export function setGuestSlots(board) {
  guestSlots = Number(board && board.max_guests) || 0;
}

export const hostsGuest = (vm) => Number.isInteger(vm) && vm >= 0 && vm < guestSlots;

/* The topics the manifest declares; null until one has arrived. */
let declared = null;
const unknown = new Set();

export function setObservations(observations) {
  declared = observations && typeof observations === "object" ? observations : null;
  unknown.clear();
}

export const observedTopics = () => Object.keys(declared ?? {});

export const observationOf = (topic) => declared?.[topic];

/* A view names what it reads, once a manifest has arrived. An undeclared
   topic reads exactly like one declared without a rate, so a renamed one
   would draw an ordinary surface that never fills: it is said once per
   name per manifest, and the screen goes on drawing. */
export function expectTopics(topics) {
  if (declared === null) return;
  for (const topic of topics) {
    if (topic in declared || unknown.has(topic)) continue;
    unknown.add(topic);
    console.error(`the screen asks about ${topic}, which the manifest does not declare`);
  }
}
