/* VM cards: one per guest in the topology snapshot, each showing what the
   bridge knows of it — identity, vCPU count, power state and who last
   changed it, console volume and the last line that guest printed. No
   state is inferred here. */

import { clear, el, elapsed, vmAccent, vmState } from "./format.mjs";
import { expectTopics, hostsGuest } from "./world.mjs";

const ACTIVE_MS = 700;
const IDLE_TEXT = "출력 없음";
const TOPICS = new Set(["smp.claim", "vm.generation", "smp.budget", "dev.heartbeat"]);

export function createCards(root, readings) {
  const cards = new Map();
  /* Cards a line landed on since the last settle. */
  const touched = new Set();
  let stale = false; /* a reading a card shows has changed since the last settle */
  let signature = null;
  let taxonomy = null;
  let restarts = null; /* warm resets allowed between cold starts, unknown to a recording older than the limit */

  function emptyState() {
    if (cards.size) return;
    clear(root);
    root.append(el("div", "empty", "게스트 정보 없음 — 타깃을 실행하면 표시됩니다."));
  }

  /* id is the VM slot the firmware tags console lines with. */
  function makeCard(id, name, vcpus) {
    if (!cards.size) clear(root); /* drop the empty state */
    const label = `vm${id}`;
    const node = el("article", `card ${vmAccent(id)}`);
    const head = el("div", "ch");
    head.append(el("span", "cvm", label));
    /* Some manifests name a guest after its slot; repeating it adds nothing. */
    if (name && name !== label) head.append(el("span", "cnm", name));
    head.append(el("span", "cvc", Number.isFinite(vcpus) ? `vCPU ${vcpus}` : "vCPU ?"));
    const state = el("span", "cst");
    head.append(state);
    const life = el("div", "cs");
    const watchdog = el("div", "cs");
    const last = el("div", "cl", IDLE_TEXT);
    const foot = el("div", "cf");
    const count = el("span", "cc", "0줄");
    foot.append(count);
    foot.append(el("span", "live"));
    node.append(head, life, watchdog, last, foot);
    root.append(node);

    const card = { node, state, life, watchdog, last, count, lines: 0, text: "", timer: 0 };
    cards.set(id, card);
    return card;
  }

  function ensure(id) {
    return cards.get(id) || makeCard(id, "", NaN);
  }

  /* How far off a VM's heartbeat deadline is, nothing while it owes none. The present is the newest reading's, so
     one that has just been missed can still be waiting for its reset. */
  function heartbeat(deadline) {
    const now = readings.now();
    if (!deadline || now === null) return "";
    const us = readings.micros(deadline - now);
    if (us === null) return "";
    return us < 0 ? "워치독 마감 지남" : `워치독 ${elapsed(us)} 뒤`;
  }

  function drawStates() {
    stale = false;
    const held = (topic) => readings.at(topic).shown ?? [];
    const claims = held("smp.claim");
    const generations = held("vm.generation");
    const spent = held("smp.budget");
    const deadlines = held("dev.heartbeat");
    const limit = Number.isFinite(restarts) ? `/${restarts}` : "";
    for (const [id, card] of cards) {
      const claim = claims[id];
      card.state.textContent = vmState(claim, taxonomy);
      card.life.textContent = [
        generations[id] ? `세대 ${generations[id]}` : "",
        Number.isFinite(spent[id]) ? `재시작 ${spent[id]}${limit}` : "",
        claim?.by ? `마지막 요청 ${claim.by}` : "",
      ].filter(Boolean).join(" · ");
      card.watchdog.textContent = heartbeat(deadlines[id]);
    }
  }

  function touchTopics(topics) {
    stale ||= topics.some((topic) => TOPICS.has(topic));
  }

  /* Rebuild only on a real topology change so a reconnect replay keeps the
     counters it already accumulated. */
  function setTopology(topology) {
    expectTopics(TOPICS);
    taxonomy = topology?.taxonomy;
    restarts = topology?.limits?.restarts;
    stale = true;
    const list = Array.isArray(topology?.guests) ? topology.guests : [];
    const next = list
      .map((guest) => `${guest.slot}:${guest.name || ""}:${guest.vcpus || ""}`)
      .join("|");
    if (next === signature) return;
    signature = next;
    for (const card of cards.values()) clearTimeout(card.timer);
    cards.clear();
    touched.clear();
    clear(root);
    for (const guest of list) makeCard(guest.slot, String(guest.name || ""), Number(guest.vcpus));
    emptyState();
  }

  /* One console line attributed to a guest. A card is a slot the board
     can host; guest text that merely looks tagged mints nothing.
     Counting is the line's and writing is the batch's — a card shows a
     total and the last line, and a burst only ever paints its last. */
  function touch(vm, text) {
    if (!hostsGuest(vm)) return;
    const card = ensure(vm);
    card.lines += 1;
    card.text = text === undefined || text === null ? "" : String(text);
    touched.add(card);
  }

  /* End of a batch: every card a line landed on says so, once. */
  function settle() {
    if (stale) drawStates();
    for (const card of touched) {
      card.count.textContent = `${card.lines}줄`;
      card.last.textContent = card.text.trim() ? card.text : IDLE_TEXT;
      card.node.classList.add("act");
      clearTimeout(card.timer);
      card.timer = setTimeout(() => card.node.classList.remove("act"), ACTIVE_MS);
    }
    touched.clear();
  }

  /* Run boundary: the cards stay, their accumulation starts over. */
  function newRun() {
    touched.clear();
    for (const card of cards.values()) {
      clearTimeout(card.timer);
      card.timer = 0;
      card.lines = 0;
      card.text = "";
      card.count.textContent = "0줄";
      card.last.textContent = IDLE_TEXT;
      card.node.classList.remove("act");
    }
    drawStates();
  }

  function newSession() {
    for (const card of cards.values()) clearTimeout(card.timer);
    cards.clear();
    touched.clear();
    signature = null;
    clear(root);
    emptyState();
  }

  emptyState();
  return {
    setTopology,
    touch,
    arrived: (topic) => touchTopics([topic]),
    redraw: touchTopics,
    settle,
    newRun,
    newSession,
  };
}
