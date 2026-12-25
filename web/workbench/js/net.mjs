/* WebSocket client: one socket, one receiver, and bounded query state.
   Downlink messages are arrays of envelopes; uplinks are single objects. */

const WS_PATH = "/ws";
export const PROTOCOL_VERSION = 10;
const BACKOFF_MIN_MS = 500;
const BACKOFF_MAX_MS = 5000;
const SEEN_LIMIT = 8192;
const PAGE = typeof location === "undefined"
  ? { protocol: "http:", host: "localhost", search: "" }
  : location;
const DEBUG = new URLSearchParams(PAGE.search).has("debug");
const REFUSALS = new Set(["uplink-rejected", "query-cancelled"]);

function endpoint() {
  const scheme = PAGE.protocol === "https:" ? "wss://" : "ws://";
  return `${scheme}${PAGE.host}${WS_PATH}`;
}

function debug(...args) {
  if (DEBUG) console.info("[wb]", ...args);
}

function randomPrefix() {
  if (globalThis.crypto?.randomUUID) {
    return `wb:${globalThis.crypto.randomUUID().replaceAll("-", "")}`;
  }
  if (globalThis.crypto?.getRandomValues) {
    const words = new Uint32Array(4);
    globalThis.crypto.getRandomValues(words);
    const value = [...words].map((word) => word.toString(16).padStart(8, "0")).join("");
    return `wb:${value}`;
  }
  return `wb:${Date.now().toString(36)}${Math.random().toString(16).slice(2)}`;
}

function requestIds(prefix = randomPrefix()) {
  let next = 0;
  return {
    make: () => `${prefix}:${++next}`,
    owns: (requestId) =>
      typeof requestId === "string" && requestId.startsWith(`${prefix}:`),
  };
}

function createQueryBroker(transmit) {
  const slots = new Map();

  function issue(topic, slot, data) {
    const requestId = transmit(topic, data);
    if (requestId === null) {
      slot.replacement = data;
      return false;
    }
    slot.active = { requestId, data };
    slot.replacement = null;
    return true;
  }

  function ask(topic, data) {
    let slot = slots.get(topic);
    if (!slot) {
      slot = { active: null, replacement: null };
      slots.set(topic, slot);
    }
    if (slot.active) {
      slot.replacement = data;
      return true;
    }
    return issue(topic, slot, data);
  }

  /* The topic and slot whose question this frame ends, by answering or by refusing it. */
  function ended(frame) {
    const replyTo = frame?.reply_to;
    if (typeof replyTo !== "string") return null;
    if (frame.topic !== "life") {
      const slot = slots.get(frame.topic);
      return slot?.active?.requestId === replyTo ? [frame.topic, slot] : null;
    }
    if (!REFUSALS.has(frame.data?.event)) return null;
    return [...slots].find(([, slot]) => slot.active?.requestId === replyTo) || null;
  }

  /* That question, the very object it was asked with: two questions can read alike and only one be answered. */
  const questionOf = (frame) => ended(frame)?.[1].active.data ?? null;

  function terminal(frame) {
    const entry = ended(frame);
    if (!entry) return;
    const [topic, slot] = entry;
    slot.active = null;
    const replacement = slot.replacement;
    slot.replacement = null;
    if (replacement !== null) issue(topic, slot, replacement);
  }

  function disconnected() {
    for (const slot of slots.values()) {
      if (!slot.active) continue;
      if (slot.replacement === null) slot.replacement = slot.active.data;
      slot.active = null;
    }
  }

  function reconnected() {
    for (const [topic, slot] of slots) {
      if (!slot.active && slot.replacement !== null) {
        const data = slot.replacement;
        issue(topic, slot, data);
      }
    }
  }

  return { ask, questionOf, terminal, disconnected, reconnected };
}

export function createReceiver(callbacks = {}, options = {}) {
  let lastSeq = 0; /* the newest broadcast delivered */
  let counted = 0; /* the newest one accounted for, delivered here or folded into an opening frame */
  let floorSeq = 0;
  let seen = new Set();
  let sessionToken = null;
  let faultKind = null;
  let faultCount = 0;
  let batchFaulted = false;
  const ownsReply = options.ownsReply || (() => true);
  const questionOf = options.questionOf || (() => null);

  function fault(kind, detail) {
    batchFaulted = true;
    faultCount = kind === faultKind ? faultCount + 1 : 1;
    faultKind = kind;
    try {
      callbacks.onFault?.({ kind, detail: String(detail), count: faultCount });
    } catch (error) {
      debug("fault handler failed", error);
    }
  }

  function healthy() {
    if (faultKind === null) return;
    faultKind = null;
    faultCount = 0;
    try {
      callbacks.onHealthy?.();
    } catch (error) {
      debug("healthy handler failed", error);
    }
  }

  function reset() {
    lastSeq = 0;
    counted = 0;
    floorSeq = 0;
    seen = new Set();
    sessionToken = null;
  }

  /* The frame a connection opens with: the world as it stands, made for this socket alone. Another token is
     another bridge, whose numbers say nothing about this one's. */
  function opening(frame) {
    const token = frame.data?.bridge ?? null;
    if (sessionToken !== null && token !== sessionToken) {
      debug("new bridge", { token });
      reset();
      callbacks.onReset?.();
    } else if (sessionToken !== null && frame.as_of > counted) {
      callbacks.onGap?.();
    }
    sessionToken = token;
    counted = Math.max(counted, frame.as_of);
  }

  function accept(seq) {
    if (seq <= floorSeq || seen.has(seq)) return false;
    seen.add(seq);
    if (seq > lastSeq) lastSeq = seq;
    if (seen.size > SEEN_LIMIT) {
      floorSeq = Math.max(floorSeq, lastSeq - SEEN_LIMIT / 2);
      for (const value of seen) if (value <= floorSeq) seen.delete(value);
    }
    return true;
  }

  function dispatch(frame) {
    const broadcast = Number.isSafeInteger(frame?.seq) && frame.seq >= 1;
    if (!broadcast && !(Number.isSafeInteger(frame?.as_of) && frame.as_of >= 0)) {
      fault("envelope", "missing or invalid frame sequence");
      return;
    }
    if (broadcast) {
      const { seq } = frame;
      if (seq > counted + 1) callbacks.onLoss?.(seq - counted - 1);
      counted = Math.max(counted, seq);
      if (!accept(seq)) return;
    }
    if (frame.v !== undefined && frame.v !== PROTOCOL_VERSION) {
      fault("protocol", `received version ${frame.v}; expected ${PROTOCOL_VERSION}`);
      return;
    }
    if (!broadcast) opening(frame);
    if (frame.reply_to !== undefined && !ownsReply(frame.reply_to)) return;
    try {
      callbacks.onFrame?.(frame, questionOf(frame));
    } catch (error) {
      debug("frame handler failed", frame.topic, error);
      fault("handler", `${frame.topic || "?"}: ${error}`);
    } finally {
      options.onTerminal?.(frame);
    }
  }

  function ingest(payload) {
    batchFaulted = false;
    let frames;
    try {
      frames = JSON.parse(payload);
    } catch (error) {
      debug("undecodable message", error);
      fault("payload", error);
      return;
    }
    if (!Array.isArray(frames)) {
      debug("non-batch message ignored");
      fault("batch", "message is not an array");
      return;
    }
    for (const frame of frames) dispatch(frame);
    /* What an opening batch left out it left out on purpose: a broadcast it accounts for, still queued when
       this page joined, would put an older reading over the newest. */
    const opened = frames.find((frame) => Number.isSafeInteger(frame?.as_of));
    if (opened) floorSeq = Math.max(floorSeq, opened.as_of);
    try {
      callbacks.onBatch?.();
    } catch (error) {
      debug("batch handler failed", error);
      fault("handler", `batch: ${error}`);
    }
    if (!batchFaulted) healthy();
  }

  return {
    fault,
    ingest,
    opened() {
      faultKind = null;
      faultCount = 0;
    },
    reset,
  };
}

export function connect(callbacks = {}, options = {}) {
  const ids = requestIds(options.requestPrefix);
  let socket = null;
  let backoffMs = BACKOFF_MIN_MS;
  let retryTimer = 0;

  function transmit(topic, data) {
    if (!socket || socket.readyState !== WebSocket.OPEN) return null;
    const requestId = ids.make();
    try {
      socket.send(JSON.stringify({ topic, data, request_id: requestId }));
    } catch (error) {
      receiver.fault("socket", error);
      return null;
    }
    return requestId;
  }

  const broker = createQueryBroker(transmit);
  const receiver = createReceiver(callbacks, {
    ownsReply: ids.owns,
    questionOf: broker.questionOf,
    onTerminal: broker.terminal,
  });

  function scheduleRetry() {
    clearTimeout(retryTimer);
    retryTimer = setTimeout(open, backoffMs);
    backoffMs = Math.min(BACKOFF_MAX_MS, backoffMs * 2);
  }

  function open() {
    const ws = new WebSocket(endpoint());
    socket = ws;
    let healthyTimer = 0;
    ws.addEventListener("open", () => {
      receiver.opened();
      healthyTimer = setTimeout(() => {
        backoffMs = BACKOFF_MIN_MS;
      }, BACKOFF_MAX_MS);
      callbacks.onStatus?.("connected");
      broker.reconnected();
      debug("connected");
    });
    ws.addEventListener("message", (event) => receiver.ingest(event.data));
    ws.addEventListener("close", () => {
      clearTimeout(healthyTimer);
      if (socket !== ws) return;
      socket = null;
      broker.disconnected();
      callbacks.onStatus?.("reconnecting");
      scheduleRetry();
    });
    ws.addEventListener("error", (event) => {
      debug("socket error", event);
      receiver.fault("socket", event?.message || "WebSocket transport error");
    });
  }

  open();
  return {
    ask: broker.ask,
    send: transmit, /* the id the bridge's answer will name, or null where the link is down */
  };
}
