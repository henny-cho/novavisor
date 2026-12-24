/* The launch group (target picker, variant, verify, run/stop and pause) and
   the summary of what is running. Every control the group owns follows the
   shared control state. */

import { clear, el, vmAccent } from "./format.mjs";
import { loadJson, save } from "./primitives/stored.mjs";

const TARGET_KEY = "nv-wb-target";

/* Phases a stop has something to end. `building` counts: the launch after
   the build is what it cancels. */
const ACTIVE = new Set(["building", "running", "verifying"]);

/* The whole launch choice, not only the demo: which variant to build and
   whether to verify are as much a part of what to run as its name. An
   older stored value (a bare demo name) does not parse and reads as none. */
function stored() {
  const held = loadJson(TARGET_KEY);
  return held && typeof held === "object" ? held : {};
}

function store(choice) {
  save(TARGET_KEY, JSON.stringify(choice));
}

export function createTopology({
  select,
  variantSelect,
  verifyBox,
  runButton,
  pauseButton,
  pane,
  world,
  send,
  stops,
  onStart,
  onPending,
  onNotice,
}) {
  /* One button, two meanings. Its text is the machine's presence and its
     click is whichever of launch and stop that presence leaves open. */
  let active = false;
  let building = false;
  let paused = false;
  /* The one memory of what 실행 sends next: the last launch this page
     made or saw. Held here for the picker, stored for the next reload. */
  let held = stored();
  let adoptedRun; /* the run whose launch the picker last took as its own */
  const variants = new Map();
  verifyBox.checked = Boolean(held.verify);

  function remember(choice) {
    held = choice;
    store(choice);
  }

  /* A demo's own variants, or nothing to pick between: the catalogue
     names only real ones, so a plain manifest hides the picker. */
  function fillVariants(demo, keep = variantSelect.value || (demo === held.demo ? held.variant : "")) {
    const names = variants.get(String(demo || "")) || [];
    clear(variantSelect);
    for (const name of names) {
      const option = el("option", "", name);
      option.value = name;
      variantSelect.append(option);
    }
    /* Said rather than left to the browser's default selection: this is
       the value `start` sends, so it has to be the one on screen. */
    variantSelect.value = names.includes(keep) ? keep : names[0] || "";
    variantSelect.hidden = !names.length;
  }

  function fillPicker() {
    const keep = select.value || held.demo;
    clear(select);
    variants.clear();
    for (const { id, name, variants: named } of world.catalog()) {
      const option = el("option", "", `${id} · ${name}`);
      option.value = name;
      select.append(option);
      variants.set(name, named);
    }
    if (keep) select.value = keep;
    if (!select.value && select.options.length) select.selectedIndex = 0;
    fillVariants(select.value);
  }

  function describe() {
    clear(pane);
    const demo = world.demo();
    if (!demo) {
      pane.append(
        el("div", "empty", `실행 중인 타깃이 없습니다. 데모 ${world.catalog().length}개 중 하나를 선택해 실행하세요.`),
      );
      return;
    }
    const entry = world.catalog().find((item) => item.name === demo);
    const variant = world.variant() ? ` · variant ${world.variant()}` : "";
    pane.append(el("div", "demo-id", `ID ${entry?.id ?? "-"}${variant}`));
    pane.append(el("div", "demo-name", demo));
    if (world.description()) pane.append(el("div", "demo-desc", world.description()));

    const guests = world.guests();
    pane.append(el("div", "rail-sec", `게스트 ${guests.length}`));
    if (!guests.length) {
      pane.append(el("div", "empty", "게스트 정의 없음"));
      return;
    }
    const glist = el("div", "glist");
    for (const { slot, name, vcpus } of guests) {
      const item = el("div", `gitem ${vmAccent(slot)}`);
      item.append(el("span", "gi", `vm${slot}`));
      if (name) {
        const label = el("span", "gn", name);
        label.title = name;
        item.append(label);
      }
      item.append(el("span", "gv", `vCPU ${vcpus ?? "?"}`));
      glist.append(item);
    }
    pane.append(glist);
  }

  function reshape(parts) {
    if (parts.has("catalog")) fillPicker();
    if (["catalog", "demo", "variant", "description", "guests"].some((part) => parts.has(part))) describe();
  }

  /* Whoever launched the machine — this page, another, the CLI — its
     launch is what 실행 sends next. Once per run, and only a target the
     catalogue offers, so the reader's later pick stands. Only a running
     machine is a launch to repeat: not a verify run, nor one read back
     from a file. */
  function adoptLaunch({ phase, run_id }) {
    const demo = world.demo();
    if (phase !== "running" || run_id === adoptedRun || !variants.has(demo)) return;
    adoptedRun = run_id;
    remember({ demo, variant: world.variant() || null, verify: false });
    select.value = demo;
    fillVariants(demo, world.variant());
    verifyBox.checked = false;
  }

  function start(demo) {
    const target = demo ? String(demo) : "";
    if (!target) {
      onNotice?.("실행할 타깃이 없습니다");
      return;
    }
    /* Three knobs the uplink has always taken and the page never sent:
       which variant to build, whether to run the verification scenario
       instead of an interactive machine, and a stop armed at launch —
       before the guest can reach the event and pass it by. */
    const data = { demo: target, variant: variantSelect.value || null, verify: verifyBox.checked };
    const armed = stops?.() || [];
    if (armed.length) data.stops = armed;
    if (!send("target", data)) {
      onNotice?.("브리지에 연결되지 않아 실행 요청을 보내지 못했습니다");
      return;
    }
    remember({ demo: target, variant: data.variant, verify: data.verify });
    onPending?.("launch");
    onStart?.(target);
  }

  function stop() {
    if (!send("stop", {})) {
      onNotice?.("브리지에 연결되지 않아 정지 요청을 보내지 못했습니다");
      return;
    }
    onPending?.("stop");
    // A build runs to its end; what the stop drops is the launch after it.
    onNotice?.(building ? "정지 요청 — 빌드가 끝나면 실행하지 않습니다" : "정지 요청 — 머신을 정지합니다");
  }

  /* A replay has no machine for any of this group to act on, so the
     whole of it stands down. The two buttons are what the bridge says it
     would take now, less a request of ours it has not answered, so a
     click storm is one. */
  function setState(state) {
    const { phase, can, pending } = state;
    adoptLaunch(state);
    const replaying = phase === "replay";
    active = ACTIVE.has(phase);
    building = phase === "building";
    paused = state.rest !== null;
    select.disabled = replaying;
    variantSelect.disabled = replaying;
    verifyBox.disabled = replaying;
    runButton.textContent = active ? "정지" : "실행";
    /* Filled is the one thing to press next: start a machine, or let a held one go on. */
    runButton.classList.toggle("primary", !active);
    pauseButton.classList.toggle("primary", paused);
    runButton.disabled = Boolean(pending) || !can.includes(active ? "stop" : "launch");
    pauseButton.hidden = phase !== "running";
    pauseButton.textContent = paused ? "재개" : "일시정지";
    pauseButton.disabled = Boolean(pending) || !can.includes("inspect");
  }

  select.addEventListener("change", () => fillVariants(select.value));
  runButton.addEventListener("click", () => (active ? stop() : start(select.value)));

  /* One button, two directions, read from the state the wire reports. */
  pauseButton.addEventListener("click", () => {
    if (!send("halt", { cmd: paused ? "cont" : "stop" })) {
      onNotice?.("브리지에 연결되지 않아 요청을 보내지 못했습니다");
    }
  });

  return { reshape, setState };
}
