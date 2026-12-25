/* One view over what a run is made of and the newest values, told of both the way the session tells every view.
   The page test holds the session itself to this. */

import { createReadings } from "../workbench/js/readings.mjs";
import { createWorld } from "../workbench/js/world.mjs";

/* What the drawers draw, and then all that any view reads by name: a manifest that lacks one is a fault to say. */
export const DRAWN = [
  "sched.cpu", "sched.slots", "sched.run", "sched.affinity", "sched.slice", "vgic.resident",
  "timer.queue", "timer.programmed", "timer.cntvoff", "ctx.trap", "ctx.el1", "ctx.syndrome", "ivc.page",
  "smp.lifecycle", "smp.claim", "smp.online", "smp.mail", "smp.budget", "dev.uart", "dev.dma", "dev.watchdog",
];
export const NAMED = [
  ...DRAWN, "vgic.token", "vgic.capacity", "vgic.dist", "vgic.lr", "smmu.stream", "vm.generation", "dev.focus", "dev.heartbeat",
];

export function fed(create) {
  const world = createWorld();
  const readings = createReadings(world);
  const view = create({ world, readings });
  return {
    view,
    readings,
    shapes(topology) {
      const changed = world.adopt(topology);
      view.reshape?.(changed); /* a view that draws nothing of the world itself is not told */
    },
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
