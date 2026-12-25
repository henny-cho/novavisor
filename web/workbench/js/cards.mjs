/* VM cards: one per guest in the topology snapshot, each showing what the
   bridge knows of it — identity, vCPU count, power state and who last
   changed it, console volume and the last line that guest printed — under a
   line saying what the run they belong to is. No state is inferred here. A
   card also seats the commands that name its guest, which are not its own. */

import { clear, el, placed, vmAccent, vmState } from "./format.mjs";

const ACTIVE_MS = 700;
const IDLE_TEXT = "출력 없음";
const TOPICS = new Set(["smp.claim", "vm.generation", "smp.budget", "dev.heartbeat"]);

export function createCards({ root, about, world, readings }) {
  const cards = new Map();
  /* Cards a line landed on since the last settle. */
  const touched = new Set();
  let stale = false; /* a reading a card shows has changed since the last settle */

  function emptyState() {
    if (cards.size) return;
    clear(root);
    root.append(el("div", "empty", "게스트 정보 없음 — 타깃을 실행하면 표시됩니다."));
  }

  /* id is the VM slot the firmware tags console lines with. */
  function makeCard(id, name, vcpus) {
    if (!cards.size) clear(root); /* drop the empty state */
    const node = el("article", `card ${vmAccent(id)}`);
    node.setAttribute("aria-label", [`vm${id}`, name].filter(Boolean).join(" "));
    const head = el("div", "ch");
    head.append(el("span", "cvm", `vm${id}`));
    if (name) head.append(el("span", "cnm", name));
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
    const seat = el("div", "cops");
    node.append(head, life, watchdog, last, foot, seat);
    root.append(node);

    const card = { node, seat, state, life, watchdog, last, count, lines: 0, text: "", timer: 0 };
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
    return us > 0 ? `워치독 ${placed(us)}` : "워치독 마감 지남";
  }

  function drawStates() {
    stale = false;
    const held = (topic) => readings.at(topic).shown ?? [];
    const claims = held("smp.claim");
    const generations = held("vm.generation");
    const spent = held("smp.budget");
    const deadlines = held("dev.heartbeat");
    const { restarts } = world.limits(); /* warm resets allowed between cold starts, unsaid by an older recording */
    const limit = Number.isFinite(restarts) ? `/${restarts}` : "";
    for (const [id, card] of cards) {
      const claim = claims[id];
      card.state.textContent = vmState(claim, world.taxonomy());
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

  function dropCards() {
    for (const card of cards.values()) clearTimeout(card.timer);
    cards.clear();
    touched.clear();
    clear(root);
  }

  /* What is running, which the target picker need not show: a pick made meanwhile is the next launch. */
  function describe() {
    const run = [world.demo(), world.variant()].filter(Boolean).join(" · ");
    about.textContent = [run, world.description()].filter(Boolean).join(" — ");
    about.title = about.textContent; /* one line, whatever its length */
    about.hidden = !run;
  }

  /* A card is its guest's: what it has counted outlives any other change to the world. */
  function reshape(parts) {
    if (parts.has("observations")) world.expectTopics(TOPICS);
    if (["demo", "variant", "description"].some((part) => parts.has(part))) describe();
    stale = true;
    if (!parts.has("guests")) return;
    dropCards();
    for (const { slot, name, vcpus } of world.guests()) makeCard(slot, name, Number(vcpus));
    emptyState();
  }

  /* One console line attributed to a guest. A card is a slot the board
     can host; guest text that merely looks tagged mints nothing.
     Counting is the line's and writing is the batch's — a card shows a
     total and the last line, and a burst only ever paints its last. */
  function touch(vm, text) {
    if (!world.hosts(vm)) return;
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
    dropCards();
    emptyState();
  }

  emptyState();
  return {
    reshape,
    /* Where a command on this guest is drawn: in place until the guests change. */
    seatOf: (slot) => cards.get(slot).seat,
    touch,
    arrived: (topic) => touchTopics([topic]),
    redraw: touchTopics,
    settle,
    newRun,
    newSession,
  };
}
