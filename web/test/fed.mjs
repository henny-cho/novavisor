/* One view over the newest values, told of them the way the session tells every view. The page test holds the
   session itself to this. */

import { createReadings } from "../workbench/js/readings.mjs";
import { setObservations } from "../workbench/js/world.mjs";

export function fed(create) {
  setObservations(null); /* the manifest is the page's, and the last test's is over */
  const readings = createReadings();
  const view = create(readings);
  return {
    view,
    says: (frame) => readings.apply(frame).forEach((topic) => view.arrived(topic)),
    clock: (hz) => view.redraw(readings.setClock(hz)),
    forgets: (topics) => view.redraw(readings.forget(topics)),
    resumes: () => view.redraw(readings.clearMoved()),
    settles() {
      view.redraw(readings.aged());
      view.settle();
    },
  };
}
