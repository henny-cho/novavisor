/* What the wire means to this page: one run on screen at a time, and the
   facts every control follows. The views draw; which of them hears what,
   and when they start over, is decided here and nowhere else. */

import { describeStep, sealedFields } from "./format.mjs";
import { setGuestSlots, setObservations } from "./world.mjs";

const WIRE_FAULTS = {
  envelope: "잘못된 프레임",
  protocol: "프로토콜 불일치",
  handler: "화면 처리 실패",
  payload: "메시지 해석 실패",
  batch: "잘못된 메시지 묶음",
  socket: "연결 전송 실패",
};
const CRITICAL_WIRE_FAULTS = new Set(["protocol", "handler"]);

const exitSeverity = (code) => (Number(code) === 0 ? "INFO" : "WARN");
const objectOr = (value, fallback) => (value && typeof value === "object" ? value : fallback);

/* The `early` count is a different fact from a drain loss: those events
   predate the rings, so no drainer however prompt could have had them. */
function traceStateText(data) {
  switch (String(data.state || "")) {
    case "active": {
      const shape = data.capacity ? ` — 링 ${data.rings}×${data.capacity}` : "";
      return data.early
        ? `트레이스 연결${shape} · 배치 전 유실 ${data.early}건`
        : `트레이스 연결${shape}`;
    }
    case "waiting":
      return "트레이스 영역 대기 중";
    case "none":
      return "트레이스 계층 없음 (이미지에 링 기록자 심볼이 없음)";
    case "mismatch":
      return `트레이스 레이아웃 불일치: ${data.reason || "?"}`;
    case "failed":
      return `트레이스 중단: ${data.reason || "?"} — 지금까지의 기록은 남아 있습니다`;
    default:
      return `트레이스 상태: ${data.state || "?"}`;
  }
}

function lifeDetail(data) {
  if (data.error) return String(data.error);
  if (data.reason) return String(data.reason);
  return "";
}

/* `ask(topic, data)` puts a question to the bridge, through whatever
   connection the page has by then. */
export function createSession({ views, ask }) {
  const {
    header, readout, terminal, events, cards, board, panels, memory, timeline, topology, stepper, drive,
  } = views;
  const controls = [topology, stepper, terminal, drive, timeline];
  /* Everything whose content is one run's: each starts over with the next. */
  const runViews = [terminal, cards, board, panels, memory, timeline, readout, stepper, drive];
  const batched = [terminal, events, panels, board, cards, memory];
  const readers = [panels, board, memory];

  /* `pending` is the request this page sent and has not heard back on;
     `halt` is the command the bridge holds the machine for, which can
     outlast a click by minutes and answer many times before it ends — so
     it is the bridge's to report, not ours. */
  const state = { phase: "idle", paused: false, pending: null, halt: null };
  /* The world the bridge published this run: the catalogue a path is
     turned into recorded moments with, and the vocabularies a run's
     summary is named with. */
  let world = {};
  let currentRun = null;
  /* Runs whose seal has been logged. The summary arrives as a life event
     and again on every opening topology, and it is one fact. */
  const sealedRuns = new Set();
  let latestTs = 0;
  let wireFault = null;

  const stopsOf = () => (Array.isArray(world.stops) ? world.stops : []);
  const notify = (message) => events.addNotice(latestTs, message, { dim: true });

  /* ---------------- the control state ---------------- */

  function tellControls() {
    for (const control of controls) control.setState(state);
  }

  /* Anything said about the machine answers whatever request was in flight. */
  function adopt(patch, badge) {
    Object.assign(state, patch, { pending: null });
    if (patch.phase !== undefined) header.setPhase(state.phase);
    if (badge) header.detail(badge);
    tellControls();
  }

  /* A recording replays its own lifecycle — started, ran, exited — and
     those are history to look at, not transitions to obey: there is no
     machine behind this page for them to be about. */
  function report(patch, badge) {
    if (state.phase !== "replay") adopt(patch, badge);
  }

  /* A control sent a request; it stands down until the wire answers. */
  function pending(what) {
    state.pending = what;
    tellControls();
  }

  /* ---------------- the run on screen ---------------- */

  /* A new machine restarts its counters and its clock, so nothing measured
     on the last one may stay beside this one's. A view that starts over has
     let go of the world too, so telling it that is the other half. */
  function enterRun(run) {
    currentRun = run;
    header.setBooted(false);
    for (const view of runViews) view.newRun();
  }

  function tellWorld(topo) {
    /* Before anything can mint a tab or a card: how many VM slots the
       machine has is the board's, not a number typed into the client. */
    setGuestSlots(topo.board);
    setObservations(topo.observations);
    topology.render(topo);
    const guests = Array.isArray(topo.guests) ? topo.guests : [];
    terminal.setGuests(guests);
    cards.setGuests(guests);
    events.setBadges(objectOr(topo.taxonomy, {}).badges);
    panels.setTopology(topo);
    board.setTopology(topo);
    memory.setWorld(topo.memory);
    drive.setWorld(topo);
    stepper.setStops(topo.stops);
    stepper.setLimits(topo.limits);
    timeline.setCatalogue(topo.stops);
    timeline.setLimits(topo.limits);
    timeline.setBoard(topo.board);
  }

  /* What a run added up to, once per run: how many of each event, whether
     that is all of them, and the quantile its span samples support. */
  function noteSealed(ts, sealed) {
    const run = sealed.run_id;
    if (sealedRuns.has(run)) return;
    sealedRuns.add(run);
    events.addNotice(ts, `런 ${run} 봉인`, {
      severity: sealed.complete ? "INFO" : "WARN",
      fields: sealedFields(sealed, stopsOf(), world.taxonomy, world.timers),
    });
  }

  function onTopo(ts, topo) {
    /* Before the views hear of its world: a run that began while this page
       was away is entered here, or not at all. */
    if (topo.run_id !== undefined && topo.run_id !== currentRun) enterRun(topo.run_id);
    world = topo;
    tellWorld(world);
    /* Only the topology a connection opens with carries the session: the
       life events that built this picture may be gone from the log. */
    if (topo.phase !== undefined) {
      const paused = topo.phase === "running" && Boolean(topo.paused);
      adopt({ phase: topo.phase, paused, halt: topo.halt || null }, paused ? "일시정지 (H)" : "");
    }
    if (topo.sealed) noteSealed(ts, topo.sealed);
  }

  /* The session's own phase: one holds at a time, and the badge says which. */
  function onPhase(ts, data) {
    const demo = data.demo ? ` — ${data.demo}` : "";
    report({ phase: data.phase, paused: false });
    switch (data.phase) {
      case "idle":
        events.addNotice(ts, "세션 대기");
        break;
      case "building":
        header.setBooted(false);
        events.addNotice(ts, `빌드 중${demo}`);
        break;
      case "running":
        enterRun(data.run_id);
        /* The world as published names no run: the picker learns here of a launch made elsewhere. */
        tellWorld({ ...world, phase: state.phase, run_id: data.run_id });
        terminal.mark(`── ${data.demo || "?"} ──`);
        events.addNotice(ts, `실행 중${demo}`);
        break;
      case "verifying":
        enterRun(data.run_id);
        tellWorld({ ...world, phase: state.phase, run_id: data.run_id });
        terminal.mark("── verify ──");
        events.addNotice(ts, "검증 중");
        break;
      case "exited":
        report({}, `종료 (code=${data.code ?? "?"})`);
        events.addNotice(ts, `세션 종료 code=${data.code ?? "?"}`, {
          severity: exitSeverity(data.code),
        });
        break;
      case "failed":
        events.addNotice(ts, `실패: ${data.error || "원인 미상"}`, { severity: "CRIT" });
        break;
      default:
        events.addNotice(ts, `상태: ${data.phase}`, { severity: "WARN" });
    }
  }

  /* Something that happened within a phase. */
  function onEvent(ts, data) {
    switch (data.event) {
      /* H layer: the machine (and its virtual clock) is stopped. */
      case "paused":
        report({ paused: true }, "일시정지 (H)");
        events.addNotice(ts, "머신 정지 — sysreg 실측 갱신");
        break;
      case "resumed":
        report({ phase: "running", paused: false });
        stepper.released();
        /* A delta is only true of the pair of stops it was measured
           across; a running machine has moved past both. */
        panels.clearMoved();
        events.addNotice(ts, "머신 재개");
        break;
      /* Stopped *at* something, rather than wherever the reader clicked.
         The board lights the path this is evidence for; the log keeps the
         values, because a pulse fades and a reader may look away. */
      case "stopped": {
        const stop = data.stop || {};
        const where = stop.event ? `정지 · ${stop.event}` : "정지";
        report({ paused: true }, where);
        board.stopped(ts, stop);
        const args = stop.args && typeof stop.args === "object" ? stop.args : {};
        const named = Object.keys(args).map((key) => `${key}=${args[key]}`).join(" ");
        /* Which core it stopped on: on an SMP machine the other cores were
           somewhere else, and the stop is evidence about this one. */
        const thread = stop.thread ? ` · thread ${stop.thread}` : "";
        events.addNotice(
          ts,
          `정지 ${stop.event || stop.pc || ""}${thread}${named ? ` — ${named}` : ""}`,
        );
        stepper.say(where);
        break;
      }
      /* The machine is running toward the stops, at launch and again at
         every repeat of an 자동 run: the pause a stop reported is over. A
         repeat restates the hold's last arming, so the log says it dimly. */
      case "armed": {
        const stops = Array.isArray(data.stops) ? data.stops : [];
        const again = stepper.armed(stops);
        report({ phase: "running", paused: false });
        stepper.say(`무장 · ${stops.join(", ")}`);
        events.addNotice(ts, `정지 지점 무장 — ${stops.join(", ")}`, { dim: again });
        break;
      }
      /* The bridge holds the machine for one command, from the click until
         it lets go — after the sweep, and after every repeat. What the
         drive controls may do follows this, not the request they sent. */
      case "halt-begin":
        report({ halt: { cmd: String(data.cmd || "") } });
        break;
      case "halt-end":
        report({ halt: null });
        break;
      /* The chosen event may be rare, or may not happen on this demo at
         all. Saying so is the difference between waiting and looking
         broken. */
      case "waiting":
        stepper.say(`대기 · ${(data.stops || []).join(", ")}`);
        break;
      case "stepped":
        report({ paused: true }, "일시정지 (H)");
        /* A step at `wfi` does not retire until an interrupt arrives, and
           the hypervisor idles there between events — so this is the
           ordinary answer, not a fault. */
        stepper.say(
          data.stalled ? "대기 중 — 명령이 끝나지 않음 (wfi)" : `${data.steps} 명령 진행`,
        );
        events.addNotice(
          ts,
          data.stalled
            ? "스텝 정지 — wfi에서 대기 중 (인터럽트 전까지 명령이 끝나지 않음)"
            : `${data.steps} 명령 진행 → ${(data.stop && data.stop.pc) || ""}`,
        );
        break;
      case "booted":
        header.setBooted(true);
        events.addNotice(ts, "부팅 완료");
        break;
      /* Not terminal: a demo may report its exit code more than once. */
      case "demo-exit":
        events.addNotice(ts, `데모 종료 code=${data.code ?? "?"}`, {
          severity: exitSeverity(data.code),
        });
        break;
      case "panic": {
        const message = data.message ? String(data.message) : "EL2 패닉";
        terminal.setBanner(message);
        events.addNotice(ts, message, { severity: "CRIT" });
        break;
      }
      /* Terminal in practice — QEMU never exits this wfi loop — but the
         session is still RUNNING to the bridge, so the badge has to say
         so itself rather than let "실행 중" stand for a parked machine. */
      case "halted":
        report({}, "게스트 종료 — 머신 유지");
        events.addNotice(ts, "모든 vCPU 정지", { severity: "WARN" });
        break;
      case "verify-pass":
        events.addNotice(ts, `검증 통과 ${data.carried ?? "?"}/${data.total ?? "?"}`);
        break;
      /* How far it got before it failed, the pair the pass badge already
         carries: a failure at step 2 and one at step 20 read differently. */
      case "verify-fail":
        events.addNotice(
          ts,
          `검증 실패 ${data.carried ?? "?"}/${data.total ?? "?"} (${data.failure || "?"}${
            data.step ? ` — ${data.step}` : ""
          })`,
          { severity: "CRIT" },
        );
        break;
      /* Where the T layer stands, said once per transition rather than
         inferred from the absence of trace frames. */
      case "trace": {
        const broken = data.state === "mismatch" || data.state === "failed";
        events.addNotice(ts, traceStateText(data), {
          dim: !broken,
          severity: broken ? "WARN" : undefined,
        });
        break;
      }
      case "task-failed":
        events.addNotice(ts, `백그라운드 작업 실패: ${data.error || "원인 미상"}`, {
          severity: "CRIT",
        });
        break;
      case "recording-failed":
        events.addNotice(ts, `녹화 중단: ${data.error || "원인 미상"}`, { severity: "CRIT" });
        break;
      case "snapshot-unavailable":
        events.addNotice(ts, `정지 스냅샷 실패: ${data.error || "원인 미상"}`, {
          severity: "CRIT",
        });
        break;
      case "stop-failed":
        events.addNotice(ts, `프로세스 종료 실패: ${data.target || "현재 머신"}`, {
          severity: "WARN",
        });
        break;
      case "uplink-rejected":
        report({}); /* a rejected request ends its attempt */
        events.addNotice(ts, `업링크 거부: ${data.reason || "?"}`, { severity: "WARN" });
        break;
      case "query-cancelled":
        events.addNotice(ts, `질문 취소: ${data.reason || "?"}`, { severity: "WARN" });
        break;
      case "run-sealed":
        noteSealed(ts, data);
        break;
      case "frames-dropped":
        /* The seq holes the eviction left already count these frames;
           adding the bridge's number would double them. */
        events.addNotice(ts, `브리지 프레임 유실 ${data.count ?? "?"}건`, { dim: true });
        break;
      default:
        {
          const detail = lifeDetail(data);
          events.addNotice(ts, `상태: ${data.event || "?"}${detail ? ` — ${detail}` : ""}`, {
            severity: detail ? "CRIT" : "WARN",
          });
        }
    }
  }

  /* The T layer's summary of one drain: it lights the board, tells the strip
     what may be asked for, and carries the rate the drawers need before a
     difference between two counter values is a duration. */
  function onTraced(ts, data) {
    board.traced(ts, data);
    timeline.note(data);
    /* The one record that answers rather than reports: it goes back to the
       control that asked for it. */
    drive.answered(data.command);
    if (data.span) readout.summary(data);
    if (data.span?.freq_hz) {
      panels.setClock(data.span.freq_hz);
      memory.setClock(data.span.freq_hz);
    }
    header.noteLoss(data.dropped);
  }

  function onFrame(frame) {
    /* The opening topology is newer than the frames behind it, so the
       clock follows the highest stamp rather than the last. */
    if (Number(frame.ts) > latestTs) {
      latestTs = Number(frame.ts);
      header.setClock(latestTs);
    }
    const data = objectOr(frame.data, {});
    switch (frame.topic) {
      case "topo":
        onTopo(frame.ts, data);
        break;
      case "console":
        terminal.append(data, frame.ts);
        cards.touch(data.vm, data.text);
        break;
      case "ev":
        /* One event, three readers: a log row, evidence a path was used,
           and — for a focus switch — the tab host input reached. */
        events.addEvent(frame.ts, data);
        board.note(frame.ts, data);
        terminal.note(data);
        break;
      case "trace":
        /* A snapshot answers a window this page asked for. */
        if (frame.kind === "snapshot") timeline.apply(data);
        else onTraced(frame.ts, data);
        break;
      case "probe":
        memory.answer(data);
        break;
      case "life":
        if (data.phase !== undefined) onPhase(frame.ts, data);
        else onEvent(frame.ts, data);
        break;
      /* Where in the run the reader is looking: the one moment every view
         agrees on. The readings of that moment arrive just before it. */
      case "cursor":
        terminal.cutAt(data.wire ?? null);
        events.cutAt(data.wire ?? null);
        for (const view of readers) view.setUnread(data.unread || []);
        break;
      /* One carried step of a --verify run; index is 1-based. The kind
         travels with it, so a step this build does not know still reads as
         itself rather than as a blank label. */
      case "verify":
        events.addNotice(
          frame.ts,
          `검증 ${data.index ?? "?"}/${data.total ?? "?"} — ${describeStep(data)}`,
        );
        break;
      default:
        /* S-layer topics are the manifest's own strings; each view says
           which it reads. */
        for (const view of readers) if (view.accepts(frame.topic)) view.apply(frame);
    }
  }

  /* ---------------- what the reader points at ---------------- */

  /* A mark is a moment on a path, so picking one says both: the fields the
     firmware recorded, and the path lit on the board. */
  function picked(choice) {
    if (choice.kind === "none") {
      /* Readings go back to being placed against the newest of themselves. */
      panels.setReference(null);
      readout.clear();
      return;
    }
    if (choice.kind === "delta") {
      const gap = choice.micros === null ? "—" : `${choice.micros}us`;
      readout.say(`${choice.from.id} → ${choice.to.id} · Δt ${gap}`);
      events.addNotice(latestTs, `Δt ${choice.from.id} → ${choice.to.id} = ${gap}`);
      return;
    }
    const { record } = choice;
    readout.record(choice, world.timers);
    if (record.edge) board.focusPath(record.edge);
    /* The drawer's readings against the moment just picked: both are
       counter values, so the comparison is the machine's own. */
    panels.setReference(record.ts);
    /* In a replay the selection is the whole view's cursor: the panels and
       the console are returned to that moment. Live there is only now. */
    if (state.phase === "replay") ask("cursor", { ts: record.ts });
  }

  /* Walk what actually went down a path: the board names it, the catalogue
     says which recorded moments light it, the strip walks the answer. */
  function tour(edge) {
    const ids = stopsOf().filter((stop) => stop.edge === edge).map((stop) => stop.id);
    if (!ids.length) {
      readout.say(`${edge} — 이 경로를 기록하는 훅이 없습니다`);
    } else if (!timeline.tour(ids)) {
      readout.say(`${edge} — 아직 기록된 통과가 없습니다`);
    } else {
      readout.say(`투어 · ${edge} — 녹화된 순서 재생 중`);
      events.addNotice(latestTs, `경로 투어 — ${edge}`);
    }
  }

  /* A mark and a stop point are one fact, so this goes the way the picker
     does: the catalogue that named the record is the one the halt layer
     breaks on. */
  function stopAt(event) {
    if (stepper.stopAt(event)) events.addNotice(latestTs, `타임라인 마크에서 정지 요청 — ${event}`);
  }

  /* ---------------- the link itself ---------------- */

  const wire = {
    onFrame,
    onStatus(status) {
      const live = status === "connected";
      if (live) wireFault = null;
      if (!live && wireFault) return;
      header.setLink(live ? "live" : "busy", live ? "연결됨" : "재연결 중");
    },
    onFault(fault) {
      wireFault = fault;
      const critical = CRITICAL_WIRE_FAULTS.has(fault.kind);
      header.setLink(critical ? "crit" : "busy", fault.count > 1 ? `수신 오류 ×${fault.count}` : "수신 오류");
      if (fault.count !== 1) return;
      events.addNotice(latestTs, `수신 오류 — ${WIRE_FAULTS[fault.kind] || fault.kind}: ${fault.detail}`, {
        severity: critical ? "CRIT" : "WARN",
      });
    },
    onHealthy() {
      if (wireFault) wire.onStatus("connected");
    },
    /* The bridge restarted: nothing on screen describes the new session. */
    onReset() {
      enterRun(null);
      for (const view of [terminal, cards, events, header]) view.newSession();
      sealedRuns.clear();
      latestTs = 0;
      header.setClock(0);
      adopt({ phase: "idle", paused: false, halt: null });
      events.addNotice(0, "브리지 세션이 새로 시작되어 화면을 초기화했습니다", { dim: true });
    },
    onLoss: (count) => header.noteLoss(count),
    /* Reconnected over a hole: what was kept covers the state, not every line. */
    onGap() {
      notify("재연결됨 — 끊긴 동안의 스트림 일부는 복원되지 않았을 수 있습니다");
    },
    /* End of one 50ms flush window: settle the work the views deferred —
       one layout and one card write per batch instead of one per line. */
    onBatch() {
      for (const view of batched) view.settle();
    },
  };

  return { wire, notify, pending, picked, tour, stopAt };
}
