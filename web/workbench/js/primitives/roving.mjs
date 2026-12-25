/* A set of controls as one tab stop. Tab lands on the one in use, and the arrow keys, Home and End move from it:
   thirty blocks are not thirty presses of Tab. */

const STEP = { ArrowRight: 1, ArrowDown: 1, ArrowLeft: -1, ArrowUp: -1 };

/* `items` gives the set in order, asked each time since it is rebuilt with what it stands for. `onMove` is told of
   the one an arrow reached. */
export function createRoving(root, { items, onMove }) {
  /* The one Tab lands on; the first where the one asked for is gone. */
  function hold(wanted) {
    const set = items();
    const stop = set.includes(wanted) ? wanted : set[0];
    for (const item of set) item.tabIndex = item === stop ? 0 : -1;
  }

  root.addEventListener("keydown", (event) => {
    const set = items();
    const here = set.indexOf(event.target);
    const last = set.length - 1;
    const to = { Home: 0, End: last }[event.key] ?? here + STEP[event.key];
    /* With a modifier an arrow is the browser's: Alt and Left goes back a page. */
    if (here < 0 || Number.isNaN(to) || event.altKey || event.ctrlKey || event.metaKey) return;
    event.preventDefault();
    const next = set[to < 0 ? last : to > last ? 0 : to];
    hold(next);
    next.focus();
    onMove?.(next);
  });
  /* A click lands the keyboard too. */
  root.addEventListener("focusin", ({ target }) => {
    if (items().includes(target)) hold(target);
  });

  return { hold };
}
