/* The slot the page's views take turns in: which one is in it, how tall it is and whether it is folded.
   A view says what it needs and never what it gets. */

import { createRoving } from "./primitives/roving.mjs";
import { load, save } from "./primitives/stored.mjs";

const SIZE_KEY = "nv-wb-view-h";
const FOLD_KEY = "nv-wb-view-folded";
/* What a view keeps between the slot's header and its strip. */
const BODY_FLOOR = 60;
/* What the console keeps when the slot sizes itself: its header, a readable number of lines and the input row.
   A reader who drags may take more, down to the second. */
const CONSOLE_FLOOR = 300;
const DRAG_FLOOR = 220;
/* Below this the console has no room left worth sharing. */
const SHORT_WINDOW = 800;

/* The slot's height, and the band a reader may drag it in. `chosen` is where they left it, or null; `need` is what
   the content asks for, `chrome` what surrounds it and `room` what slot and console have between them. */
export function share({ chosen, need, chrome, room }) {
  const min = chrome + BODY_FLOOR;
  const max = Math.max(min, room - DRAG_FLOOR);
  const wanted = chosen ?? Math.min(chrome + need, room - CONSOLE_FLOOR);
  return { min, max, now: Math.round(Math.min(max, Math.max(min, wanted))) };
}

/* `views` maps each tab's id to its {node, name, opened}. `needs()` is asked whichever of them is on screen, so
   that changing between them moves nothing. */
export function createViewSlot({ slot, header, strip, split, foldButton, title, tablist, tabs, views, needs }) {
  let active = Object.keys(views)[0];
  let folded = Boolean(load(FOLD_KEY)) || window.innerHeight < SHORT_WINDOW;
  let chosen = Number(load(SIZE_KEY)) || null;
  let fitting = false;

  /* A tab reached is a tab chosen: showing a view costs nothing worth a second key. */
  const roving = createRoving(tablist, { items: () => [...tabs], onMove: (tab) => tab.click() });

  const heightOf = (node) => node.getBoundingClientRect().height;

  function size() {
    const edges = heightOf(slot) - slot.clientHeight;
    const { min, max, now } = share({
      chosen,
      need: chosen === null ? needs() : 0,
      chrome: heightOf(header) + heightOf(strip) + edges,
      room: heightOf(slot.parentElement),
    });
    slot.style.setProperty("--wb-view", `${now}px`);
    for (const [name, value] of Object.entries({ min, max, now })) {
      split.setAttribute(`aria-value${name}`, String(Math.round(value)));
    }
    return now;
  }

  /* Once per frame, after the layout that moved something has settled. */
  function fit() {
    if (fitting) return;
    fitting = true;
    requestAnimationFrame(() => {
      fitting = false;
      if (!folded) size();
    });
  }

  function arrange() {
    const { name, opened } = views[active];
    for (const [id, { node }] of Object.entries(views)) node.hidden = folded || id !== active;
    for (const tab of tabs) {
      const on = tab.dataset.view === active;
      tab.setAttribute("aria-selected", String(on));
      if (on) roving.hold(tab);
    }
    title.textContent = name;
    slot.dataset.view = active;
    slot.classList.toggle("folded", folded);
    split.hidden = folded;
    foldButton.textContent = folded ? "펼치기" : "접기";
    foldButton.title = `${name} 접기 / 펼치기`;
    foldButton.setAttribute("aria-expanded", String(!folded));
    if (folded) return;
    opened();
    fit();
  }

  function fold(on) {
    folded = on;
    save(FOLD_KEY, on ? "1" : "");
    arrange();
  }

  function drag(px) {
    chosen = px;
    chosen = size();
    save(SIZE_KEY, String(chosen));
  }

  foldButton.addEventListener("click", () => fold(!folded));
  for (const tab of tabs) {
    tab.addEventListener("click", () => {
      active = tab.dataset.view;
      if (folded) fold(false); /* a view chosen is a view to look at */
      else arrange();
    });
  }

  let dragging = false;
  split.addEventListener("pointerdown", (event) => {
    dragging = true;
    split.setPointerCapture(event.pointerId);
  });
  split.addEventListener("pointermove", (event) => {
    if (dragging) drag(event.clientY - slot.getBoundingClientRect().top);
  });
  split.addEventListener("pointerup", () => {
    dragging = false;
  });
  split.addEventListener("keydown", (event) => {
    const way = { ArrowUp: -1, ArrowDown: 1 }[event.key];
    if (!way) return;
    event.preventDefault();
    drag(heightOf(slot) + way * (event.shiftKey ? 40 : 12));
  });

  const watch = new ResizeObserver(fit);
  for (const node of [slot.parentElement, header, strip]) watch.observe(node);
  arrange();

  return { fit };
}
