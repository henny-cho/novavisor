/* What the page remembers between visits, on a browser that may refuse to:
   a choice that cannot be kept simply lasts as long as the page. */

export function load(key) {
  try {
    return localStorage.getItem(key);
  } catch {
    return null;
  }
}

export function save(key, value) {
  try {
    localStorage.setItem(key, value);
  } catch {
    /* private mode */
  }
}

/* A structured choice; one that no longer parses reads as none. */
export function loadJson(key) {
  try {
    return JSON.parse(load(key));
  } catch {
    return null;
  }
}
