import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { connect, createReceiver, PROTOCOL_VERSION } from "../workbench/js/net.mjs";

class FakeSocket {
  static OPEN = 1;
  static instances = [];

  constructor() {
    this.readyState = FakeSocket.OPEN;
    this.listeners = new Map();
    this.sent = [];
    FakeSocket.instances.push(this);
  }

  addEventListener(name, callback) {
    this.listeners.set(name, callback);
  }

  send(payload) {
    this.sent.push(JSON.parse(payload));
  }

  fire(name, value = {}) {
    this.listeners.get(name)?.(value);
  }
}

const envelope = (order, topic, data = {}) => ({
  v: PROTOCOL_VERSION,
  ...order,
  topic,
  kind: "snapshot",
  ts: 0,
  src: "bridge",
  data,
});
const frame = (seq, topic, data) => envelope({ seq }, topic, data);
const answer = (replyTo, topic, data) => envelope({ reply_to: replyTo }, topic, data);

describe("workbench request ownership", () => {
  it("takes an answer for neither a broadcast nor an opening", () => {
    const delivered = [];
    const said = [];
    const receiver = createReceiver({
      onFrame: (value) => delivered.push(value.reply_to ?? value.seq ?? "opening"),
      ...Object.fromEntries(["onLoss", "onReset", "onGap", "onFault"].map((name) => [name, () => said.push(name)])),
    });
    receiver.opened();

    receiver.ingest(JSON.stringify([envelope({ as_of: 4 }, "topo", { bridge: "a" })]));
    receiver.ingest(JSON.stringify([frame(5, "ev"), answer("1", "trace"), answer("2", "trace"), frame(6, "ev")]));
    assert.deepEqual(delivered, ["opening", 5, "1", "2", 6]);
    assert.deepEqual(said, []);

    receiver.ingest(JSON.stringify([envelope({}, "topo")]));
    assert.deepEqual(said, ["onFault"], "a frame that is none of the three");
  });

  it("sends one active query followed by only the latest replacement", (t) => {
    t.mock.timers.enable({ apis: ["setTimeout"] });
    FakeSocket.instances = [];
    globalThis.WebSocket = FakeSocket;
    const delivered = [];
    const wire = connect({ onFrame: (value) => delivered.push(value) });
    const socket = FakeSocket.instances[0];
    socket.fire("open");

    wire.ask("trace", { from: 1 });
    wire.ask("trace", { from: 2 });
    wire.ask("trace", { from: 3 });
    assert.equal(socket.sent.length, 1);
    const first = socket.sent[0].request_id;

    socket.fire("message", {
      data: JSON.stringify([answer(first, "trace", { window: { from: 1 } })]),
    });

    assert.equal(socket.sent.length, 2);
    assert.deepEqual(socket.sent[1].data, { from: 3 });
    assert.equal(delivered.length, 1);

    /* What a mark says and what the strip draws are asked side by side. */
    wire.ask("records", { from: 9 });
    assert.deepEqual(socket.sent[2].data, { from: 9 });
    assert.equal(socket.sent.length, 3, "the strip's question still waits for its own answer");
  });

  it("hands over an answer or a refusal with the very question it ends", (t) => {
    t.mock.timers.enable({ apis: ["setTimeout"] });
    FakeSocket.instances = [];
    globalThis.WebSocket = FakeSocket;
    const ends = [];
    const wire = connect({ onFrame: (_, asked) => ends.push(asked) });
    const socket = FakeSocket.instances[0];
    socket.fire("open");
    const says = (topic, data) => socket.fire("message", {
      data: JSON.stringify([answer(socket.sent.at(-1).request_id, topic, data)]),
    });

    const alike = [{ from: 1 }, { from: 1 }];
    for (const question of alike) wire.ask("trace", question);
    says("trace");
    says("life", { event: "uplink-rejected" });
    says("life", { event: "booted" });

    assert.equal(ends[0], alike[0]);
    assert.equal(ends[1], alike[1]);
    assert.equal(ends[2], null);
  });

  it("reconnects with only the newest unanswered query", (t) => {
    t.mock.timers.enable({ apis: ["setTimeout"] });
    FakeSocket.instances = [];
    globalThis.WebSocket = FakeSocket;
    const wire = connect({});
    const first = FakeSocket.instances[0];
    first.fire("open");
    wire.ask("trace", { from: 1 });
    wire.ask("trace", { from: 9 });

    first.fire("close");
    t.mock.timers.tick(500);
    const second = FakeSocket.instances[1];
    second.fire("open");

    assert.equal(second.sent.length, 1);
    assert.deepEqual(second.sent[0].data, { from: 9 });
  });
});

describe("workbench receiver faults", () => {
  it("reports malformed and non-batch messages with bounded consecutive counts", () => {
    const faults = [];
    const healthy = [];
    const receiver = createReceiver({
      onFault: (value) => faults.push(value),
      onHealthy: () => healthy.push(true),
    });
    receiver.opened();

    receiver.ingest("{");
    receiver.ingest("{");
    receiver.ingest("{}");
    receiver.ingest(JSON.stringify([frame(1, "trace")]));
    receiver.ingest("{");

    assert.deepEqual(faults.map(({ kind, count }) => [kind, count]), [
      ["payload", 1],
      ["payload", 2],
      ["batch", 1],
      ["payload", 1],
    ]);
    assert.equal(healthy.length, 1);
  });

  it("reports invalid envelopes and version mismatches without inventing loss", () => {
    const faults = [];
    const losses = [];
    const delivered = [];
    const receiver = createReceiver({
      onFault: (value) => faults.push(value),
      onLoss: (count) => losses.push(count),
      onFrame: (value) => delivered.push(value),
    });
    receiver.opened();

    receiver.ingest(JSON.stringify([
      { v: PROTOCOL_VERSION, topic: "trace", data: {} },
      { ...frame(1, "trace"), v: PROTOCOL_VERSION - 1 },
      frame(2, "trace"),
    ]));

    assert.deepEqual(faults.map(({ kind, count }) => [kind, count]), [
      ["envelope", 1],
      ["protocol", 1],
    ]);
    assert.deepEqual(losses, []);
    assert.deepEqual(delivered.map((value) => value.seq), [2]);
  });

  it("continues with later frames after one frame handler fails", () => {
    const attempted = [];
    const faults = [];
    const receiver = createReceiver({
      onFault: (value) => faults.push(value),
      onFrame: (value) => {
        attempted.push(value.topic);
        if (value.topic === "broken") throw new Error("renderer exploded");
      },
    });
    receiver.opened();

    receiver.ingest(JSON.stringify([
      frame(1, "broken"),
      frame(2, "healthy"),
    ]));

    assert.deepEqual(attempted, ["broken", "healthy"]);
    assert.equal(faults.length, 1);
    assert.equal(faults[0].kind, "handler");
    assert.match(faults[0].detail, /renderer exploded/);
  });

  const watched = () => {
    const said = [];
    const receiver = createReceiver({
      onGap: () => said.push("gap"),
      onLoss: (count) => said.push(`loss ${count}`),
      onReset: () => said.push("reset"),
      onFrame: (value) => said.push(value.seq ?? `as of ${value.as_of}`),
    });
    return { said, receive: (...frames) => receiver.ingest(JSON.stringify(frames)) };
  };
  const opening = (asOf, bridge = "one") => ({
    v: PROTOCOL_VERSION, as_of: asOf, topic: "topo", kind: "snapshot", ts: 0, src: "bridge", data: { bridge },
  });

  it("counts a hole in the broadcast, from where the opening frame says it stands", () => {
    const { said, receive } = watched();
    receive(opening(40), frame(12, "life"), frame(39, "life"));
    receive(frame(41, "trace"), frame(43, "trace"));
    assert.deepEqual(said, ["as of 40", 12, 39, 41, "loss 1", 43]);
  });

  it("keeps the newest reading when an older broadcast was still queued behind the opening", () => {
    const { said, receive } = watched();
    receive(opening(40), frame(12, "life"), frame(40, "sched.cpu"));
    receive(frame(38, "sched.cpu"), frame(41, "sched.cpu"));
    assert.deepEqual(said, ["as of 40", 12, 40, 41]);
  });

  it("gives a page that was away what was kept from between", () => {
    const { said, receive } = watched();
    receive(opening(40), frame(40, "sched.cpu"));
    receive(opening(60), frame(40, "sched.cpu"), frame(55, "ivc.page"));
    receive(frame(58, "ivc.page"), frame(61, "ivc.page"));
    assert.deepEqual(said, ["as of 40", 40, "gap", "as of 60", 55, 61]);
  });

  it("delivers an opening batch whole, however long", () => {
    const { said, receive } = watched();
    const kept = Array.from({ length: 12_000 }, (_, index) => frame(index + 1, "life"));
    receive(opening(12_000), ...kept);
    receive(frame(12_001, "life"));
    assert.equal(said.length, 12_002);
  });

  it("knows a reconnect from a new bridge by its token, whatever the numbers", () => {
    const { said, receive } = watched();
    receive(opening(0), frame(1, "life"), frame(2, "life"));
    receive(opening(2), frame(1, "life"), frame(2, "life"), frame(3, "life"));
    receive(opening(9), frame(3, "life"), frame(10, "life"));
    receive(opening(30, "two"), frame(3, "life"));
    assert.deepEqual(said, ["as of 0", 1, 2, "as of 2", 3, "gap", "as of 9", 10, "reset", "as of 30", 3]);
  });

  it("calls a reconnect a gap only when something was said meanwhile", () => {
    const quiet = watched();
    /* 40 said what the session is, which the opening says whole, so what was kept ends at 39. */
    quiet.receive(opening(40), frame(39, "life"));
    quiet.receive(opening(40), frame(39, "life"));
    assert.deepEqual(quiet.said, ["as of 40", 39, "as of 40"]);

    const busy = watched();
    busy.receive(opening(0));
    busy.receive(opening(9));
    assert.deepEqual(busy.said, ["as of 0", "gap", "as of 9"]);
  });

  it("surfaces WebSocket transport errors", (t) => {
    t.mock.timers.enable({ apis: ["setTimeout"] });
    FakeSocket.instances = [];
    globalThis.WebSocket = FakeSocket;
    const faults = [];
    connect({ onFault: (value) => faults.push(value) });
    const socket = FakeSocket.instances[0];
    socket.fire("open");

    socket.fire("error", { message: "link failed" });

    assert.equal(faults.length, 1);
    assert.equal(faults[0].kind, "socket");
    assert.equal(faults[0].detail, "link failed");
  });
});
