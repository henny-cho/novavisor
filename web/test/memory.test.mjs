/* The address view: what an answer draws (the hop through the translation
   beneath, a chain that moved, the age of the walk's root) from answers shaped
   as the bridge shapes them, and what the probe box asks for. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { createMemory } from "../workbench/js/memory.mjs";
import { element, find, findAll, fire, gesture, installDom } from "./dom.mjs";
import { fed } from "./fed.mjs";

/* A machine's counter, the same rate the board declares. */
const HZ = 62_500_000;

function harness() {
  installDom();
  const parts = {
    pick: element("div"),
    form: element("form"),
    input: element("input"),
    note: element("div"),
    body: element("div"),
  };
  const asked = [];
  const { view: memory, ...bridge } = fed((held) =>
    createMemory({ ...parts, ...held, request: (data) => asked.push(data) }));
  const world = (regimes) => bridge.shapes({ memory: { regimes } });
  const answers = (data) => memory.answer(data, asked.at(-1));
  return { memory, world, asked, answers, ...parts, ...bridge };
}

/* The view reads an S-layer topic by name. A manifest that stopped
   declaring it would leave the view waiting for a reading forever, so the
   name is asked of the manifest when a topology arrives. */
describe("memory vocabulary", () => {
  function complaints(observations) {
    const { shapes } = harness();
    const said = [];
    const spoke = console.error;
    console.error = (...parts) => said.push(parts.join(" "));
    try {
      shapes({ observations, memory: { regimes: [] } });
    } finally {
      console.error = spoke;
    }
    return said;
  }

  it("names a topic it reads that the manifest does not declare", () => {
    const said = complaints({});
    assert.deepEqual(said, [
      "the screen asks about smmu.stream, which the manifest does not declare",
    ]);
  });

  it("says nothing when the manifest declares it", () => {
    assert.deepEqual(complaints({ "smmu.stream": { rate: 20 } }), []);
  });
});

const GUEST = {
  id: "vm0.v0.el1.low",
  label: "VM 0 · vCPU 0 · EL1 low",
  role: "el1.low",
  ground: "live",
};
const CPU = { id: "vm0.cpu", label: "VM 0 · CPU", role: "cpu", ground: "captured" };

/* An answer as the bridge spells it, a part it has nothing for being null. */
const answered = (said) => ({
  root: "0x40000000", root_age: null, tree: null, isolation: null, probe: null, moving: null, through: null, beside: [],
  ...said,
});
const mapped = (nodes) => answered({ regime: CPU.id, ground: "captured", tree: { nodes } });

/* One address walked in a guest's own tables, and where the translation
   beneath puts the IPA that came out. */
const CLOSED = answered({
  regime: GUEST.id,
  ground: "live",
  root: "0x100000",
  probe: {
    address: "0xffff8000807c12a4",
    level: 3,
    fault: "",
    output: "0x507c12a4",
    steps: [{ level: 0, index: 511, table: "0x100000", kind: "table" }],
    w: false,
    x: true,
    memory: "normal",
    el0: { r: false, w: false, x: false },
  },
  through: {
    regime: "vm0.cpu",
    label: "VM 0 · CPU",
    probe: {
      address: "0x507c12a4",
      level: 2,
      fault: "",
      output: "0x50fc12a4",
      steps: [],
      w: true,
      x: false,
      memory: "normal",
      el0: null,
    },
  },
  moving: false,
});

describe("address view: the chain", () => {
  it("shows the hop through the translation beneath", () => {
    /* Half an answer is where the guest's own tables ended. The IPA is
       an input to the translation under it, and a reader holding the two
       apart is a reader doing the second walk. */
    const { answers, world, body } = harness();
    world([GUEST]);
    answers(CLOSED);

    const hop = find(body, "mbeside");
    assert.ok(hop, "the hop beneath was not drawn");
    assert.match(hop.textContent, /VM 0 · CPU/);
    assert.match(hop.textContent, /0x507c12a4 → 0x50fc12a4/);
  });

  it("names the level where a guest's tables allow two, and not beneath them", () => {
    const { answers, world, body, note } = harness();
    world([GUEST]);
    answers(CLOSED);

    assert.match(note.textContent, /L3 EL1 r-x EL0 --- normal$/);
    assert.match(find(body, "mbeside").textContent, /0x50fc12a4 w- normal$/);
  });

  it("marks the hop as bad when the translation beneath faults", () => {
    const { answers, world, body } = harness();
    world([GUEST]);
    answers({
      ...CLOSED,
      through: {
        ...CLOSED.through,
        probe: { ...CLOSED.through.probe, fault: "unmapped", output: null, level: 1 },
      },
    });

    const hop = find(body, "mbeside");
    assert.ok(hop.className.includes("bad"));
    assert.match(hop.textContent, /unmapped/);
  });
});

describe("address view: the recheck", () => {
  it("says a chain held still", () => {
    const { answers, world, body } = harness();
    world([GUEST]);
    answers(CLOSED);
    assert.ok(findAll(body, "mnote").some((node) => node.textContent.includes("두 번 걸어")));
  });

  it("warns when the tables moved under the walk", () => {
    /* Not a retry: how many tries would settle it is not a number
       anyone knows, so the reading is that it moved. */
    const { answers, world, body } = harness();
    world([GUEST]);
    answers({ ...CLOSED, moving: true });

    const warned = findAll(body, "mwarn");
    assert.ok(warned.some((node) => node.textContent.includes("두 순간이 섞였다")));
  });

  it("says nothing about movement for a regime that does not move", () => {
    /* A regime walked once has no second answer to compare, so the
       reading is absent rather than false: reporting "walked twice, same
       answer" about one walk would be evidence nobody produced. */
    const { answers, world, body } = harness();
    world([CPU]);
    answers(mapped([]));
    const said = [...findAll(body, "mnote"), ...findAll(body, "mwarn")];
    assert.deepEqual(
      said.map((node) => node.textContent).filter((text) => /걸어|섞였다/.test(text)),
      [],
    );
  });
});

describe("address view: the root a walk started from", () => {
  it("names the table the answer was walked from", () => {
    /* A live regime is rooted per answer, so this is a fact about this
       walk — and the only place the TTBR it used is stated. */
    const { answers, world, body } = harness();
    world([GUEST]);
    answers(CLOSED);
    assert.ok(
      findAll(body, "mnote").some((node) => node.textContent === "뿌리 0x100000"),
      findAll(body, "mnote").map((node) => node.textContent),
    );
  });
});

describe("address view: the age of the root", () => {
  const ROOTED = { ...CLOSED, root_age: 62_500 };
  const aged = (body) => findAll(body, "mnote").map((node) => node.textContent).filter((text) => text.includes("사본"));

  it("says how old the root was when it was read, and goes on saying it", () => {
    const { memory, answers, world, body, says, clock } = harness();
    clock(HZ);
    world([GUEST]);
    answers(ROOTED);
    assert.deepEqual(aged(body), ["뿌리는 1.0ms 전 사본"]);
    says({ topic: "smmu.stream", kind: "snapshot", data: { values: [] } });
    memory.settle();
    assert.deepEqual(aged(body), ["뿌리는 1.0ms 전 사본"]);
  });

  it("counts in ticks before the counter's rate is known, and is silent where nothing dates the root", () => {
    const { answers, world, body } = harness();
    world([GUEST]);
    answers(ROOTED);
    assert.deepEqual(aged(body), ["뿌리는 62500틱 전 사본"]);
    answers(CLOSED);
    assert.deepEqual(aged(body), []);
  });
});

describe("address view: what a live frame moves", () => {
  const HOSTROOT = { ...CPU, root: "0x100000" };
  const CAPTURED = mapped([]);
  const streamFrame = (values) => ({ topic: "smmu.stream", kind: "snapshot", data: { values } });

  it("waits for the batch to redraw the stream strip", () => {
    const { memory, answers, world, body, says } = harness();
    world([HOSTROOT]);
    says(streamFrame([{ stream: 0, state: "translate", vmid: 1, root: "0x100000" }]));
    answers(CAPTURED);
    assert.ok(findAll(body, "mstream").some((node) => node.classes.has("on")));

    says(streamFrame([{ stream: 0, state: "abort", vmid: 1 }]));
    /* The strip is the batch's, not the frame's: the answer stands
       until the window that carried the frame settles. */
    assert.ok(findAll(body, "mstream").some((node) => node.classes.has("on")));
    assert.ok(!findAll(body, "mstream").some((node) => node.classes.has("off")));

    memory.settle();
    assert.ok(findAll(body, "mstream").some((node) => node.classes.has("off")));
    assert.ok(!findAll(body, "mstream").some((node) => node.classes.has("on")));
  });

  it("shows a shut stream as shut alone in a regime that names no root", () => {
    const { answers, world, body, says } = harness();
    world([GUEST]);
    says(streamFrame([{ stream: 16, state: "abort", vmid: null }]));
    answers(CLOSED);
    assert.deepEqual(findAll(body, "mstream").map((node) => node.classes.has("off")), [true]);
  });
});

describe("address view: an empty tree", () => {
  it("says a live regime has no map rather than no mappings", () => {
    /* Two different statements. "No mappings" is about the tables; a
       regime walked as it is asked has no map to make it with, and
       saying the first about the second is the claim this whole path
       exists to prevent. */
    const { answers, world, body } = harness();
    world([GUEST]);
    answers(CLOSED);
    assert.match(find(body, "mempty").textContent, /지도는 없다/);
  });

  it("says a captured regime with no rows has none", () => {
    const { answers, world, body } = harness();
    world([CPU]);
    answers(mapped([]));
    assert.match(find(body, "mempty").textContent, /매핑된 구간이 없다/);
  });

  it("says a run that published no tables published none", () => {
    const { world, note, asked } = harness();
    world([]);
    assert.match(note.textContent, /페이지 테이블/);
    assert.equal(asked.length, 0, "nothing to ask about");
  });
});

describe("address view: what it asks for", () => {
  it("asks about the first regime as soon as a run publishes one", () => {
    const { world, asked } = harness();
    world([GUEST, CPU]);
    assert.deepEqual(asked, [{ regime: GUEST.id, address: "" }]);
  });

  it("ignores the answer and the refusal of a question the reader has moved on from", () => {
    const { memory, world, body, note, input, asked } = harness();
    world([GUEST, CPU]);
    input.value = "0x40000000";
    memory.opened();
    memory.answer(CLOSED, asked[0]);
    memory.refused(asked[0], "the run changed while the answer was built");
    assert.equal(find(body, "mbeside"), null);
    assert.equal(note.textContent, "");
  });
});

describe("address view: the probe box", () => {
  it("asks about the address the reader typed, trimmed", () => {
    const { world, form, input, asked } = harness();
    world([GUEST]);
    input.value = "  0xffff8000807c12a4  ";

    const event = gesture();
    fire(form, "submit", event);

    assert.deepEqual(asked.at(-1), { regime: GUEST.id, address: "0xffff8000807c12a4" });
    assert.ok(event.prevented, "a submit that reloaded the page would drop the session");
  });

  it("puts the reason in place of the last address's answer, and keeps the map", () => {
    const { memory, answers, world, note, body, asked } = harness();
    world([CPU]);
    const row = { base: "0x0", size: 4096, output: "0x0", index: 0, count: 1, level: 3, kind: "page", children: [] };
    const steps = [{ level: 3, index: 0 }];
    answers({
      ...mapped([row]),
      probe: { address: "0x0", level: 3, output: "0x0", steps },
      beside: [{ label: "other", probe: { output: "0x0" } }],
    });
    assert.ok(find(body, "mbeside") && find(body, "mrow").classes.has("on"));

    memory.refused(asked.at(-1), "'zz' is not an address");
    assert.equal(note.textContent, "'zz' is not an address");
    assert.ok(note.classes.has("bad"));
    assert.equal(find(body, "mbeside"), null);
    assert.equal(find(body, "mrow").classes.has("on"), false, "the map went on marking the last address");
  });

  it("says why a regime could not be walked at all", () => {
    const { memory, world, note, asked } = harness();
    world([GUEST]);
    memory.refused(asked[0], "nothing publishes it here");
    assert.equal(note.textContent, "nothing publishes it here");
  });

  it("asks nothing before a run has published a regime", () => {
    /* An address with no regime is a question about nothing — the bridge
       would reject it on the run's topology. */
    const { world, form, input, asked } = harness();
    world([]);
    input.value = "0x40000000";

    fire(form, "submit", gesture());

    assert.deepEqual(asked, []);
  });

  it("asks again when the view is reopened, and an empty box asks for the map", () => {
    const { memory, world, input, asked } = harness();
    world([GUEST]);

    input.value = "0x40000000";
    memory.opened();
    assert.deepEqual(asked.at(-1), { regime: GUEST.id, address: "0x40000000" });

    input.value = "";
    memory.opened();
    /* The walk reads an absent address as the map alone. */
    assert.deepEqual(asked.at(-1), { regime: GUEST.id, address: "" });
  });

  it("asks about the regime the reader picked and drops the answer on screen", () => {
    const { answers, world, pick, body, asked } = harness();
    world([GUEST, CPU]);
    answers(CLOSED);
    assert.ok(find(body, "mbeside"), "the first regime's answer is drawn");

    fire(findAll(pick, "chip")[1], "click");

    assert.deepEqual(asked.at(-1), { regime: CPU.id, address: "" });
    assert.equal(find(body, "mbeside"), null, "one regime's map must not sit under another's name");
  });

  it("suggests the first address the machine mapped, not one typed into the page", () => {
    const { answers, world, input } = harness();
    world([CPU]);
    const row = { count: 1, children: [] };
    const block = {
      ...row, kind: "block", level: 1, index: 1, base: "0x40000000", size: "1G", output: "0x40000000",
      w: true, x: false, memory: "normal",
    };
    answers(mapped([
      { ...row, kind: "table", level: 0, index: 0, base: "0x0", size: "512G", output: "0x100000", children: [block] },
    ]));

    assert.equal(input.placeholder, "0x40000000");
  });
});
