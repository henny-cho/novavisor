/* Drive: asking the machine for an event instead of waiting for one. Controls
   follow the op rows the machine published, so no opcode list lives here. EL2's
   trace record answers a command; the bridge speaks only for one not taken. */

import { clear, el } from "./format.mjs";

const usText = (us) => (us >= 1000 ? `${Math.round(us / 1000)} ms` : `${us} us`);

export function createDrive({ root, seatOf, note, world, send }) {
  let counter = 0; /* which mark this is, so two are distinguishable */
  let live = false; /* whether the bridge would take a command now */
  const buttons = []; /* the issuing controls on screen */

  let sent = null; /* the last command of this page, which a refusal may name */

  /* Trailing zero arguments are dropped and interior ones kept: `spi 0 33` names VM 0. */
  function spelled(op, ...args) {
    while (args.length && !args[args.length - 1]) args.pop();
    return [op, ...args].join(" ");
  }

  function issue(op, a = 0, b = 0) {
    sent = { id: send({ op, a, b }), text: spelled(op, a, b) };
  }

  /* `outcome` is what became of the last command. A line cut short by its pane is whole in the title. */
  function say(outcome = "", bad = false) {
    note.classList.toggle("bad", bad);
    note.textContent = outcome ? `${contract()} · ${outcome}` : contract();
    note.title = note.textContent;
  }

  function button(label, title, onClick) {
    const control = el("button", "btn sm", label);
    control.type = "button";
    control.title = title;
    control.disabled = !live;
    control.addEventListener("click", onClick);
    buttons.push(control);
    return control;
  }

  /* A bounded number wears its band; a free one is a tag, which is what
     a bracket around a stretch of timeline needs — so it counts up on
     its own rather than making a reader invent distinct values. */
  function numberInput(arg) {
    const input = el("input", "dnum");
    input.type = "number";
    if (!arg.free) {
      input.min = String(arg.lo);
      input.max = String(arg.hi);
    }
    input.value = String(arg.free ? (counter += 1) : arg.default || arg.lo);
    input.setAttribute("aria-label", arg.kind === "micros" ? "마이크로초" : "값");
    return input;
  }

  /* An op and the inputs it still needs once its first arguments are `known`, each dressed by what the argument
     means. Nothing here knows an opcode: one this build added arrives as a row and gets a control for free. */
  function control(op, known = []) {
    const args = op.args.slice(known.length);
    const fields = args.map(numberInput);
    const bounds = args
      .filter((arg) => !arg.free)
      .map((arg) => (arg.kind === "micros" ? `${usText(arg.lo)}–${usText(arg.hi)}` : `${arg.lo}–${arg.hi}`))
      .join(" ");
    const label = op.label || op.name;
    const action = op.action || op.name;
    const row = el("div", "drow");
    if (fields.length || label !== action) row.append(el("span", "dlabel", label), ...fields);
    /* The description if the row carried one, and the bands it declared
       otherwise — a tooltip that repeats the button says nothing. */
    const title = op.desc || (bounds ? `${op.name} · ${bounds}` : op.name);
    row.append(
      button(action, title, () => {
        issue(op.name, ...known, ...fields.map((field) => Number(field.value)));
        /* A free tag is spent once it is sent. */
        fields.forEach((field, index) => {
          if (args[index].free) field.value = String((counter += 1));
        });
      }),
    );
    return row;
  }

  /* An op on a VM is on the card of every guest it can name, so there is no VM to pick wrong. */
  function place(op) {
    const [vm] = op.args;
    if (vm?.kind !== "vm") {
      root.append(control(op));
      return;
    }
    for (const { slot } of world.guests()) {
      if (slot >= vm.lo && slot <= vm.hi) seatOf(slot).append(control(op, [slot]));
    }
  }

  /* The wait the run promised and the depth of its ring, which a refusal is read against. */
  function contract() {
    const command = world.command();
    return command ? `≤${usText(command.period_us)} · ${command.slots}칸` : "이 실행은 명령을 받지 않는다";
  }

  return {
    /* The shared control state: the rows stay readable in a replay, the
       buttons that would ask the machine for something do not. */
    setState(state) {
      live = state.can.includes("input");
      for (const control of buttons) control.disabled = !live;
    },

    /* What this run accepts; no command ring is an answer too. Nothing else on the topology rebuilds the rows,
       since that would clear a typed INTID. */
    reshape(parts) {
      if (!parts.has("command") && !parts.has("guests")) return;
      root.hidden = !world.command();
      say();
      for (const place of [root, ...world.guests().map(({ slot }) => seatOf(slot))]) clear(place);
      buttons.length = 0;
      for (const op of world.command()?.ops ?? []) place(op);
    },

    /* The verdict beside the contract was the last run's, and so is a refusal still on its way. */
    newRun() {
      sent = null;
      say();
    },

    /* EL2's own verdict, shown beside the wait. */
    answered(record) {
      if (!record || !world.command()) return;
      say(`${spelled(record.op, record.a, record.b)} → ${record.result}`, record.result !== "ok");
    },

    /* The bridge's word for a command not taken. */
    refused(which, reason) {
      if (sent && which === sent.id) say(`${sent.text} 거절 — ${reason}`, true);
    },
  };
}
