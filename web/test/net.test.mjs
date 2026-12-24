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

const frame = (seq, topic, replyTo, data = {}) => ({
  v: PROTOCOL_VERSION,
  seq,
  topic,
  kind: "snapshot",
  ts: seq,
  src: "bridge",
  data,
  reply_to: replyTo,
});

describe("workbench request ownership", () => {
  it("accounts for foreign replies without delivering them or inventing a loss", () => {
    const delivered = [];
    const losses = [];
    const receiver = createReceiver(
      { onFrame: (value) => delivered.push(value), onLoss: (count) => losses.push(count) },
      { ownsReply: (requestId) => requestId.startsWith("mine:") },
    );
    receiver.opened();

    receiver.ingest(JSON.stringify([
      frame(1, "trace", "other:1"),
      frame(2, "trace", "mine:1"),
    ]));

    assert.deepEqual(delivered.map((value) => value.reply_to), ["mine:1"]);
    assert.deepEqual(losses, []);
  });

  it("sends one active query followed by only the latest replacement", (t) => {
    t.mock.timers.enable({ apis: ["setTimeout"] });
    FakeSocket.instances = [];
    globalThis.WebSocket = FakeSocket;
    const delivered = [];
    const wire = connect(
      { onFrame: (value) => delivered.push(value) },
      { requestPrefix: "mine" },
    );
    const socket = FakeSocket.instances[0];
    socket.fire("open");

    wire.ask("trace", { from: 1 });
    wire.ask("trace", { from: 2 });
    wire.ask("trace", { from: 3 });
    assert.equal(socket.sent.length, 1);
    const first = socket.sent[0].request_id;

    socket.fire("message", {
      data: JSON.stringify([frame(1, "trace", first, { window: { from: 1 } })]),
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
    const wire = connect({ onFrame: (_, asked) => ends.push(asked) }, { requestPrefix: "mine" });
    const socket = FakeSocket.instances[0];
    socket.fire("open");
    const says = (seq, topic, data) => socket.fire("message", {
      data: JSON.stringify([frame(seq, topic, socket.sent.at(-1).request_id, data)]),
    });

    const alike = [{ from: 1 }, { from: 1 }];
    for (const question of alike) wire.ask("trace", question);
    says(1, "trace");
    says(2, "life", { event: "uplink-rejected" });
    says(3, "life", { event: "booted" });

    assert.equal(ends[0], alike[0]);
    assert.equal(ends[1], alike[1]);
    assert.equal(ends[2], null);
  });

  it("reconnects with only the newest unanswered query", (t) => {
    t.mock.timers.enable({ apis: ["setTimeout"] });
    FakeSocket.instances = [];
    globalThis.WebSocket = FakeSocket;
    const wire = connect({}, { requestPrefix: "again" });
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
    receiver.ingest(JSON.stringify([frame(1, "trace", undefined)]));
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
      { ...frame(1, "trace", undefined), v: PROTOCOL_VERSION - 1 },
      frame(2, "trace", undefined),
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
      frame(1, "broken", undefined),
      frame(2, "healthy", undefined),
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
    receive(opening(40), frame(12, "life", undefined), frame(39, "life", undefined));
    receive(frame(41, "trace", undefined), frame(43, "trace", undefined));
    assert.deepEqual(said, ["as of 40", 12, 39, 41, "loss 1", 43]);
  });

  it("keeps the newest reading when an older broadcast was still queued behind the opening", () => {
    const { said, receive } = watched();
    receive(opening(40), frame(12, "life", undefined), frame(40, "sched.cpu", undefined));
    receive(frame(38, "sched.cpu", undefined), frame(41, "sched.cpu", undefined));
    assert.deepEqual(said, ["as of 40", 12, 40, 41]);
  });

  it("gives a page that was away what was kept from between", () => {
    const { said, receive } = watched();
    receive(opening(40), frame(40, "sched.cpu", undefined));
    receive(opening(60), frame(40, "sched.cpu", undefined), frame(55, "ivc.page", undefined));
    receive(frame(58, "ivc.page", undefined), frame(61, "ivc.page", undefined));
    assert.deepEqual(said, ["as of 40", 40, "gap", "as of 60", 55, 61]);
  });

  it("delivers an opening batch whole, however long", () => {
    const { said, receive } = watched();
    const kept = Array.from({ length: 12_000 }, (_, index) => frame(index + 1, "life", undefined));
    receive(opening(12_000), ...kept);
    receive(frame(12_001, "life", undefined));
    assert.equal(said.length, 12_002);
  });

  it("knows a reconnect from a new bridge by its token, whatever the numbers", () => {
    const { said, receive } = watched();
    receive(opening(0), frame(1, "life", undefined), frame(2, "life", undefined));
    receive(opening(2), frame(1, "life", undefined), frame(2, "life", undefined), frame(3, "life", undefined));
    receive(opening(9), frame(3, "life", undefined), frame(10, "life", undefined));
    receive(opening(30, "two"), frame(3, "life", undefined));
    assert.deepEqual(said, ["as of 0", 1, 2, "as of 2", 3, "gap", "as of 9", 10, "reset", "as of 30", 3]);
  });

  it("calls a reconnect a gap only when something was said meanwhile", () => {
    const quiet = watched();
    /* 40 was a reply, which is never kept, so what was kept ends at 39. */
    quiet.receive(opening(40), frame(39, "life", undefined));
    quiet.receive(opening(40), frame(39, "life", undefined));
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
    connect({ onFault: (value) => faults.push(value) }, { requestPrefix: "fault" });
    const socket = FakeSocket.instances[0];
    socket.fire("open");

    socket.fire("error", { message: "link failed" });

    assert.equal(faults.length, 1);
    assert.equal(faults[0].kind, "socket");
    assert.equal(faults[0].detail, "link failed");
  });
});
