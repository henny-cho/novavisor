/* Panel drawer: live tables re-rendered from the latest value per S-layer
   topic. A topic's prefix names its drawer, overrides join several topics,
   and drawers toggle independently; only visible ones a change feeds render. */

import { Cell, plain, read } from "./cursor.mjs";
import { clear, el, enumName, placed, ringFill, signed, stamp } from "./format.mjs";
import { loadJson, save } from "./primitives/stored.mjs";
import { BareCell, generic, note, section, table } from "./primitives/table.mjs";

/* Which drawers were open, so a reload does not undo the choice. */
const OPEN_KEY = "nv-wb-panels";

/* The subsystem a topic belongs to, and so the drawer it is drawn in. */
const drawerOf = (topic) => topic.split(".")[0];

export function createPanels({ tabs, host, world, readings }) {
  /* The instant readings are placed against: the mark the reader selected, or
     none for the newest reading held, so a lagging panel shows. */
  let reference = null;
  const visible = new Set(); // drawers switched on; screen order is drawer order
  const dirty = new Set(); // drawers whose topics changed since the last settle
  let ctxSlot = 0;

  /* The drawers a previous session left open, of those that exist. Read at
     every rebuild, not once: derived drawers exist only after a topology
     arrives, so a choice filtered out before then would not survive a
     reload. Nothing stored is a reader who has never chosen. */
  function restore() {
    const saved = loadJson(OPEN_KEY);
    return Array.isArray(saved) ? saved.filter((id) => bodies.has(id)) : ["sched"];
  }

  function remember() {
    save(OPEN_KEY, JSON.stringify([...visible]));
  }

  const at = (topic) => readings.at(topic, reference);

  /* The elements of an array reading this run has, each under its name; every one of them where its type does not say
     what indexes it. */
  const entriesOf = (topic, held) =>
    world.entriesOf(topic) ?? held.rows().map((_, index) => ({ at: index, name: index }));

  /* A heading over some of an array's elements says how many of them it leaves out. */
  const counted = (title, shown, held) => (shown < held ? `${title} ${shown}/${held}` : title);

  /* An array reading as a table, a row to an element: what every drawing of one per core, VM or vCPU goes through.
     One not read yet has no rows, since an empty cell would say the machine holds nothing there. */
  function listed(body, title, topic, headers, cells) {
    const held = at(topic);
    const entries = Array.isArray(held.shown) ? entriesOf(topic, held) : [];
    body.append(section(counted(title, entries.length, held.rows().length)));
    body.append(table(["", ...headers], entries.map((entry) => [plain(entry.name), ...cells(held.get(entry.at), entry.at)])));
  }

  /* Drawings a drawer does itself. Each is a join (Scheduler crosses four
     topics into one table), so the unit is the drawer, not the topic.
     `draws` the body renders itself and the rest of the bundle follows as
     generic tables; `reads` must reach the interest index to redraw. */
  const OVERRIDES = [
    {
      id: "sched",
      title: "Scheduler",
      draws: ["sched.cpu", "sched.slots", "sched.run", "sched.affinity", "sched.slice"],
      reads: ["vgic.resident"],
      render(body) {
        const resident = at("vgic.resident");
        /* `since` is when the resident arrived, so the pair reads as which vCPU is on this core and for how long. */
        listed(body, "pCPU", "sched.cpu", ["resident", "since", "fp", "fp_trap"], (cpu, index) => [
          resident.get(index),
          cpu.get("since"),
          cpu.get("fp"),
          cpu.get("fp_trap"),
        ]);
        const run = at("sched.run");
        const affinity = at("sched.affinity");
        listed(body, "vCPU 슬롯", "sched.slots", ["power", "run", "aff"], (state, slot) => [
          state,
          run.get(slot).get("state"),
          affinity.get(slot),
        ]);
        const slice = at("sched.slice");
        if (slice.shown !== undefined) {
          body.append(note(`slice: ${read(slice)}`, slice.moved, slice.title));
        }
      },
    },
    {
      id: "timer",
      title: "Timer",
      draws: ["timer.queue", "timer.programmed", "timer.cntvoff"],
      render(body) {
        const heads = at("timer.queue");
        listed(body, "pCPU", "timer.programmed", ["programmed", "next"], (deadline, cpu) => {
          const head = heads.get(cpu);
          /* The image's name for the timer this core fires next, published once in the topology. */
          const name = head.shown ? (world.timers()[head.shown] ?? head.shown) : "—";
          return [deadline, new Cell(name, head.moved)];
        });
        listed(body, "VM", "timer.cntvoff", ["cntvoff"], (offset) => [offset]);
      },
    },
    {
      id: "ctx",
      title: "Context",
      draws: ["ctx.trap", "ctx.el1", "ctx.syndrome"],
      render(body) {
        const traps = at("ctx.trap");
        const banks = at("ctx.el1");
        const hits = at("ctx.syndrome");
        const slots = entriesOf("ctx.trap", traps);
        const picked = slots.find((slot) => slot.at === ctxSlot) ?? slots[0];
        if (!picked) return;
        /* Both shadow registers that live in hardware, so the heading
           carries when this slot's copy last became true rather than a
           sentence about when that usually happens. */
        const aged = (topic) => {
          const age = shadowAge(topic, picked.at);
          return age ? ` — ${age}` : "";
        };
        const picker = el("div", "pslots");
        for (const slot of slots) {
          const pick = el("button", "pslot", slot.name);
          pick.type = "button";
          if (slot === picked) pick.classList.add("on");
          pick.addEventListener("click", () => {
            ctxSlot = slot.at;
            render("ctx");
          });
          picker.append(pick);
        }
        body.append(picker);
        const trap = traps.get(picked.at).get("ctx");
        if (trap.shown) {
          /* Two register pairs per row, so the dump reads in a column
             rather than forty rows deep. `named` is [label, cursor]. */
          const named = trap
            .get("x")
            .rows()
            .map((reg, index) => [plain(`x${index}`), reg]);
          for (const name of ["sp", "elr", "spsr", "esr", "far"]) {
            named.push([plain(name), trap.get(name)]);
          }
          const rows = [];
          for (let index = 0; index < named.length; index += 2) {
            rows.push(named.slice(index, index + 2).flat());
          }
          body.append(section(`${picked.name} TrapContext${aged("ctx.trap")}`));
          body.append(table(["reg", "value", "reg", "value"], rows));
        }
        /* Why the trap was taken, as one line: the bridge split the
           syndrome into its words and the topology names the class, so
           nothing here reads a bit of it. */
        const hit = hits.get(picked.at);
        if (hit.shown) {
          const ec = hit.get("ec").shown;
          const said = [
            `EC 0x${ec.toString(16)} ${enumName(world.taxonomy(), "esr_ec", ec)}`.trim(),
            `IL ${read(hit.get("il"))}`,
            `ISS ${read(hit.get("iss"))}`,
            `FAR ${read(hit.get("far"))}`,
            `ELR ${read(hit.get("elr"))}`,
          ].join(" · ");
          body.append(note(said, hit.moved));
        }
        const bank = banks.get(picked.at).get("el1");
        if (bank.shown) {
          body.append(section(`${picked.name} EL1 뱅크${aged("ctx.el1")}`));
          body.append(
            table(
              ["reg", "value"],
              bank.keys().map((name) => [plain(name), bank.get(name)]),
            ),
          );
        }
      },
    },
    {
      id: "ivc",
      title: "IVC",
      draws: ["ivc.page"],
      render(body) {
        const page = at("ivc.page");
        if (!page.shown) return;
        for (const name of page.keys()) {
          const ring = page.get(name);
          const slots = ring.get("slots");
          const width = slots.rows().length;
          const { used, tail, widx, ridx } = ring.shown;
          body.append(section(`${name} — ${ringFill(ring.shown)} · widx ${widx} ridx ${ridx}`));
          /* Not a table: the point of the strip is occupancy at a
             glance, so a cell carries its own class rather than the
             shared `moved` one. Provenance still travels — a slot that
             moved gets the same mark the tables use. */
          const strip = el("div", "pcells");
          slots.rows().forEach((slot, index) => {
            const cell = el("div", "pcell");
            if ((index - tail + width) % width < (used ?? 0)) cell.classList.add("on");
            if (slot.moved) cell.classList.add("moved");
            cell.title = `slot ${index}: ${slot.shown}`;
            strip.append(cell);
          });
          body.append(strip);
        }
      },
    },
    {
      id: "smp",
      title: "PSCI·SMP",
      draws: ["smp.lifecycle", "smp.claim", "smp.online", "smp.mail", "smp.budget"],
      render(body) {
        const claim = at("smp.claim");
        const budget = at("smp.budget");
        const online = at("smp.online");
        const mail = at("smp.mail");
        const bits = Math.max(online.rows().length, 1);
        /* The quiesce tracker is its pending mask alone, so it decodes as the number. */
        const lifecycle = ["phase", "on", "stop", "epoch", "pending", "budget", "by"];
        listed(body, "VM 라이프사이클", "smp.lifecycle", lifecycle, (pending, vm) => {
          const word = claim.get(vm);
          const phase = word.get("phase");
          return [
            /* The firmware's own enum names the phase, published once in the topology. */
            new Cell(enumName(world.taxonomy(), "lifecycle_phase", phase.shown), phase.moved),
            word.get("on"),
            word.get("stop"),
            word.get("epoch"),
            /* Rendered as bits, so the cell is the reading in another base rather than a computed one — it keeps
               the cursor's provenance. */
            new Cell(`0b${(pending.shown ?? 0).toString(2).padStart(bits, "0")}`, pending.moved),
            budget.get(vm),
            word.get("by"),
          ];
        });
        listed(body, "코어", "smp.online", ["online", "mail"], (state, cpu) => [
          state,
          mail.get(cpu).get("req").get("count"),
        ]);
      },
    },
    {
      id: "dev",
      title: "Devices",
      draws: ["dev.uart", "dev.dma", "dev.watchdog"],
      render(body) {
        const fifo = ["count", "head", "imsc"];
        listed(body, "vUART FIFO", "dev.uart", fifo, (uart) => fifo.map((name) => uart.get(name)));
        const device = at("dev.dma");
        if (device.shown) {
          body.append(section("DMA 장치"));
          body.append(
            table(
              ["owner", "state", "gen", "deadline"],
              [["owner", "state", "generation", "deadline"].map((name) => device.get(name))],
            ),
          );
        }
        listed(body, "워치독 갱신 시퀀스", "dev.watchdog", ["seq"], (seq) => [seq]);
      },
    },
    {
      id: "sysreg",
      title: "Sysreg",
      draws: ["sysreg"],
      render(body) {
        const data = at("sysreg");
        if (!data.shown) return;
        const registers = data.get("registers").rows();
        const cpus = data.get("cpus").rows();
        body.append(section("정지 시점 실측 (H)"));
        body.append(
          table(
            ["reg", ...cpus.map((_, index) => `cpu${index}`)],
            /* The register's name is a label, not a reading: it lights
               up only if the *list* changed, which is not a value the
               machine moved. The readings are the columns beside it. */
            registers.map((name) => [
              plain(name.shown),
              ...cpus.map((cpu) => cpu.get(name.shown)),
            ]),
          ),
        );
      },
    },
  ];

  const drawers = new Map(); // id -> {title, override, watch, rest}
  const interest = new Map(); // topic -> Set(drawer ids); vgic.resident feeds two
  const bodies = new Map(); // id -> {tab, body}, in screen order

  /* The drawers, from the manifest's own topic names. An override keeps
     its title and its place; every other prefix published gets a drawer
     named after itself. */
  function project() {
    const topics = Object.keys(world.observations() ?? {});
    /* A topic that dates another one is the header's own ±Δ, so it is
       drawn as no row anywhere — it still feeds that age and the
       placement, which is why it stays in the interest index. */
    const dating = new Set(topics.map((topic) => world.observationOf(topic)?.as_of).filter(Boolean));
    const written = OVERRIDES.map((override) => override.id);
    const ids = [
      ...written,
      ...[...new Set(topics.map(drawerOf))].filter((id) => !written.includes(id)).sort(),
    ];
    drawers.clear();
    interest.clear();
    for (const id of ids) {
      const override = OVERRIDES.find((entry) => entry.id === id) ?? null;
      const draws = override?.draws ?? [];
      const bundle = topics.filter((topic) => drawerOf(topic) === id);
      /* Redrawn for its own bundle and whatever an override reads
         elsewhere (Scheduler reads vgic.resident), or a drawer watching only
         its prefix sits still on the frame that moved it. The moved badge
         reads the same union, so a closed drawer counts right too. */
      const watch = [...new Set([...bundle, ...draws, ...(override?.reads ?? [])])];
      drawers.set(id, {
        title: override?.title ?? id,
        override,
        watch,
        rest: bundle.filter((topic) => !draws.includes(topic) && !dating.has(topic)),
      });
      for (const topic of watch) {
        if (!interest.has(topic)) interest.set(topic, new Set());
        interest.get(topic).add(id);
      }
    }
    build(ids);
  }

  /* Tabs and bodies, rebuilt only when the set of drawers changes: two manifests can differ in a rate alone, and
     rebuilding for that would clear what a reader had open. */
  function build(ids) {
    if (ids.join(" ") === [...bodies.keys()].join(" ")) return;
    clear(tabs);
    clear(host);
    bodies.clear();
    for (const id of ids) {
      const { title } = drawers.get(id);
      /* A toggle, not a tab: several drawers may be open at once, so the
         control reports aria-pressed and the strip is a plain group. */
      const chip = el("button", "tab");
      chip.type = "button";
      chip.setAttribute("aria-pressed", "false");
      chip.title = `${title} 표시 전환`;
      chip.append(el("span", "tt", title));
      /* How many of this drawer's values moved since the previous stop —
         a stop publishes the whole machine, so this is what says which
         drawer to open. Counted over the reading, not what is drawn: a
         drawer may show a subset, and a closed one draws nothing at all. */
      chip.append(el("b", "tmoved", ""));
      chip.addEventListener("click", () => toggle(id));
      tabs.append(chip);

      const body = el("div", "panel-body");
      body.hidden = true;
      host.append(body);
      bodies.set(id, { tab: chip, body });
    }
    /* Bodies sit in drawer order, so what is on screen always reads
       top-to-bottom in that order however the drawers were switched on. */
    host.append(placeholder);
    /* A drawer the manifest stopped publishing cannot stay open, and
       one it has just named opens if the reader had it open before. */
    for (const id of [...visible]) if (!bodies.has(id)) visible.delete(id);
    for (const id of restore()) visible.add(id);
  }

  const placeholder = el("div", "pnote", "표시할 패널을 위에서 선택하세요");

  function sync() {
    for (const [id, entry] of bodies) {
      const on = visible.has(id);
      entry.body.hidden = !on;
      entry.tab.setAttribute("aria-pressed", String(on));
      if (!on) clear(entry.body); /* a hidden drawer keeps no stale DOM */
    }
    placeholder.hidden = visible.size > 0;
  }

  function toggle(id) {
    if (visible.has(id)) visible.delete(id);
    else visible.add(id);
    remember();
    sync();
    if (visible.has(id)) render(id);
  }

  /* Leaves in a mask: how many values actually moved. The mask is
     shaped like the value it describes, so this is the same walk a
     renderer does — and the only arithmetic the client needs over it. */
  function movedCount(mask) {
    if (mask === true) return 1;
    if (!mask || typeof mask !== "object") return 0;
    let total = 0;
    for (const key of Object.keys(mask)) total += movedCount(mask[key]);
    return total;
  }

  function markMoved() {
    for (const [id, nodes] of bodies) {
      let count = 0;
      for (const topic of drawers.get(id).watch) count += movedCount(at(topic).mask);
      const badge = nodes.tab.querySelector(".tmoved");
      if (badge) badge.textContent = count ? String(count) : "";
      nodes.tab.classList.toggle("moved", count > 0);
    }
  }

  /* How long ago a shadow of hardware registers was last made true, whether or not that changed it. The manifest
     names which topic dates it; zero means the slot never held a guest. A topic read less often than its stamp
     can be up to one of its own periods older than this says. */
  function shadowAge(topic, slot) {
    const dater = world.observationOf(topic)?.as_of;
    if (!dater) return null;
    const stamps = at(dater).shown;
    const taken = Array.isArray(stamps) ? Number(stamps[slot]?.synced_at ?? 0) : 0;
    if (!taken) return "관측된 적 없음";
    const us = readings.since(taken);
    return us === null ? null : placed(-us);
  }

  /* How far a drawer's newest reading sits from the reference. Null when
     there is nothing to place it against — no counter rate yet, or a
     provider that stamps nothing — and the header falls back to
     arrival. */
  function placement(topics) {
    let mine = null;
    for (const topic of topics) {
      const taken = readings.sample(topic)?.at;
      if (taken !== undefined && (mine === null || taken > mine)) mine = taken;
    }
    const against = reference ?? readings.now();
    if (mine === null || against === null) return null;
    const us = readings.micros(mine - against);
    if (us === null) return null;
    return reference === null ? placed(us) : `선택 ${signed(us)}`;
  }

  function render(id) {
    const nodes = bodies.get(id);
    if (!nodes || nodes.body.hidden) return;
    const drawer = drawers.get(id);
    clear(nodes.body);
    const newest = drawer.watch
      .map((topic) => readings.sample(topic))
      .filter(Boolean)
      .reduce((a, b) => (a && a.ts > b.ts ? a : b), null);
    /* Stacked drawers need to name themselves; the freshness stamp rides
       the same line so a drawer costs one header row, not two. */
    const head = el("div", "phead");
    head.append(el("span", "pt", drawer.title));
    if (newest) {
      /* The instant the machine took it, where there is one: only that
         places the reading against the events on the strip. */
      const placed = placement(drawer.watch);
      head.append(
        el("span", "pfresh", `src ${newest.src} · ${placed ?? stamp(newest.ts, 1)}`),
      );
    }
    nodes.body.append(head);
    if (!newest) {
      nodes.body.append(el("div", "pnote", "실측 대기 중 — 세션이 실행되면 채워집니다"));
    } else {
      try {
        drawer.override?.render(nodes.body);
        /* Whatever the override left, as the shape the bridge sent it:
           a topic added to the manifest is drawn here, structured and
           under its subsystem's name, with nothing written for it. */
        for (const topic of drawer.rest) {
          const held = at(topic);
          if (held.shown === undefined) continue;
          const entries = entriesOf(topic, held);
          const dated = world.observationOf(topic)?.as_of ? (index) => shadowAge(topic, index) : null;
          nodes.body.append(section(counted(topic, entries.length, held.rows().length)));
          nodes.body.append(generic(held, entries, dated));
        }
      } catch (error) {
        /* Nothing escapes: a throw would leave the dirty set uncleared and
           freeze this drawer for the session, so the failure is printed. */
        console.error("panel render failed", id, error);
        const said = error instanceof BareCell
          ? "이 표는 값의 출처를 잃었다 — 패널 코드의 결함이다"
          : `그리지 못했다 — ${error}`;
        nodes.body.append(el("div", "pnote", said));
      }
    }
  }

  function renderAll() {
    for (const id of visible) render(id);
    dirty.clear();
  }

  /* Coalesced to one render per flush window, and only for the drawers these
     topics feed: their own bundle and every override that reads them. */
  function touch(topics) {
    for (const topic of topics) {
      for (const id of interest.get(topic) ?? []) if (visible.has(id)) dirty.add(id);
    }
  }

  project();
  sync();
  renderAll();

  return {
    arrived: (topic) => touch([topic]),
    redraw: touch,
    settle() {
      markMoved();
      if (!dirty.size) return;
      for (const id of dirty) render(id);
      dirty.clear();
    },
    /* The instant to place readings against. Null puts them back
       against the newest reading held. */
    setReference(at) {
      const next = typeof at === "number" ? at : null;
      if (next === reference) return;
      reference = next;
      renderAll();
    },
    /* The manifest's topic names say which drawers there are; the rest name what is in them. */
    reshape(parts) {
      if (parts.has("observations")) {
        /* `sysreg` is what a stop measured, which no manifest entry observes. */
        const topics = OVERRIDES.flatMap(({ draws, reads = [] }) => [...draws, ...reads]);
        world.expectTopics(topics.filter((topic) => topic !== "sysreg"));
        project();
        sync(); /* a rebuilt strip starts with every body hidden */
      } else if (!["guests", "board", "timers", "taxonomy"].some((part) => parts.has(part))) {
        return;
      }
      renderAll();
    },
    newRun() {
      reference = null; /* it named a mark in a run that is over */
      renderAll();
    },
  };
}
