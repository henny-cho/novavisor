/* Drive: asking the machine for an event instead of waiting for one. Controls
   follow the op rows the machine published, so no opcode list lives here. EL2's
   trace record answers a command; the bridge speaks only for one not taken. */

import { clear, el } from "./format.mjs";

const usText = (us) => (us >= 1000 ? `${Math.round(us / 1000)} ms` : `${us} us`);

export function createDrive({ root, note, world, send }) {
  let counter = 0; /* which mark this is, so two are distinguishable */
  let live = false; /* whether the bridge would take a command now */
  const buttons = []; /* the issuing controls on screen */

  const issue = (op, a = 0, b = 0) => send({ op, a, b });

  function button(label, title, onClick) {
    const control = el("button", "btn sm", label);
    control.type = "button";
    control.title = title;
    control.disabled = !live;
    control.addEventListener("click", onClick);
    buttons.push(control);
    return control;
  }

  /* A select rather than a number: EL2 refuses a VM that is not
     running, and being refused for typing 9 is a poor way to learn the
     machine has two. */
  function vmPicker(arg) {
    const pick = el("select", "pick sm");
    pick.setAttribute("aria-label", "대상 VM");
    for (const { slot, name } of world.guests()) {
      if (slot < arg.lo || slot > arg.hi) continue;
      const option = el("option", "", [`vm${slot}`, name].filter(Boolean).join(" · "));
      option.value = String(slot);
      pick.append(option);
    }
    return pick;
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

  /* One control per row: as many inputs as the op reads, each dressed
     by what its argument means. Nothing here knows an opcode — an op
     this build added arrives as a row and gets a control for free. */
  function renderOp(into, op) {
    /* The row names itself; an op the bridge sent without prose is
       drawn under the word the machine uses for it. */
    const labelText = op.label || op.name;
    const actionText = op.action || op.name;
    const row = el("div", "drow");
    row.append(el("span", "dlabel", labelText));
    const fields = op.args.map((arg) =>
      arg.kind === "vm" ? vmPicker(arg) : numberInput(arg),
    );
    row.append(...fields);
    const bounds = op.args
      .filter((arg) => !arg.free && arg.kind !== "vm")
      .map((arg) => (arg.kind === "micros" ? `${usText(arg.lo)}–${usText(arg.hi)}` : `${arg.lo}–${arg.hi}`))
      .join(" ");
    /* The description if the row carried one, and the bands it declared
       otherwise — a tooltip that repeats the button says nothing. */
    const btnTitle = op.desc || (bounds ? `${op.name} · ${bounds}` : op.name);
    row.append(
      button(actionText, btnTitle, () => {
        const [a = 0, b = 0] = fields.map((field) => Number(field.value));
        issue(op.name, a, b);
        /* A free tag is spent once it is sent. */
        fields.forEach((field, index) => {
          if (op.args[index].free) field.value = String((counter += 1));
        });
      }),
    );
    into.append(row);
  }

  /* The wait the run promised and the depth of its ring, which a refusal is read against. */
  function contract() {
    const command = world.command();
    return command ? `≤${usText(command.period_us)} · ${command.slots}칸` : "이 실행은 명령을 받지 않는다";
  }

  function sayContract() {
    note.classList.remove("bad");
    note.textContent = contract();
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
      sayContract();
      clear(root);
      buttons.length = 0;
      for (const op of world.command()?.ops ?? []) renderOp(root, op);
    },

    /* The verdict beside the contract was the last run's. */
    newRun: sayContract,

    /* EL2's own verdict, shown beside the wait. Trailing zero arguments are
       dropped and interior ones kept: `spi 0 33` names VM 0. */
    answered(record) {
      if (!record || !world.command()) return;
      const args = [record.a, record.b];
      while (args.length && !args[args.length - 1]) args.pop();
      note.classList.toggle("bad", record.result !== "ok");
      note.textContent =
        `${contract()} · ${record.op}${args.length ? ` ${args.join(" ")}` : ""} → ${record.result}`;
    },
  };
}
