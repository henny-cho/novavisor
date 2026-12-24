/* What the wire means to this page: one run on screen at a time, and the
   session's state as the bridge says it, which every control follows. The
   views draw; which of them hears what, and when they start over, is
   decided here and nowhere else. */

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
export function createSession({ views, readings, ask }) {
  const {
    header, readout, terminal, events, cards, board, panels, memory, timeline, topology, stepper, drive,
  } = views;
  const controls = [topology, stepper, terminal, drive, timeline, readout];
  /* Everything whose content is one run's: each starts over with the next. */
  const runViews = [terminal, cards, board, panels, memory, timeline, readout, stepper, drive];
  const batched = [terminal, events, panels, board, cards, memory];
  const readers = [panels, board, memory, cards];

  /* The session as the bridge last stated it, taken whole: nothing here is worked out from events. `pending`
     alone is this page's own: the request it sent and has not heard back on. */
  const state = { phase: "idle", run_id: null, rest: null, hold: null, can: [], pending: null };
  /* The world the bridge published this run: the catalogue a path is
     turned into recorded moments with, and the vocabularies a run's
     summary is named with. */
  let world = {};
  let latestTs = 0;
  let wireFault = null;

  const stopsOf = () => (Array.isArray(world.stops) ? world.stops : []);
  const notify = (message) => events.addNotice(latestTs, message, { dim: true });

  /* ---------------- the control state ---------------- */

  function tellControls() {
    for (const control of controls) control.setState(state);
  }

  /* Anything said about the machine answers whatever request was in flight. */
  function adopt(next) {
    Object.assign(state, next, { pending: null });
    header.setState(state);
    terminal.setBanner(state.panic);
    tellControls();
  }

  /* A control sent a request; it stands down until the wire answers. */
  function pending(what) {
    state.pending = what;
    tellControls();
  }

  /* What was read is unchanged, or gone: draw it again, as no new evidence. */
  function redraw(topics) {
    if (topics.length) for (const view of readers) view.redraw(topics);
  }

  /* ---------------- the run on screen ---------------- */

  /* A new machine restarts its counters and its clock, so nothing measured
     on the last one may stay beside this one's. A view that starts over has
     let go of the world too, so telling it that is the other half. Returns
     whether the run was another one. */
  function enterRun(run) {
    if (run === state.run_id) return false;
    state.run_id = run;
    readings.newRun(); /* before the views, which draw as they start over */
    for (const view of runViews) view.newRun();
    return true;
  }

  function tellWorld(topo) {
    /* Before anything can mint a tab or a card: how many VM slots the
       machine has is the board's, not a number typed into the client. */
    setGuestSlots(topo.board);
    setObservations(topo.observations);
    topology.render(topo);
    const guests = Array.isArray(topo.guests) ? topo.guests : [];
    terminal.setGuests(guests);
    cards.setTopology(topo);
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

  /* What a run added up to: how many of each event, whether that is all of
     them, and the quantile its span samples support. */
  function noteSealed(ts, sealed) {
    events.addNotice(ts, `런 ${sealed.run_id} 봉인`, {
      severity: sealed.complete ? "INFO" : "WARN",
      fields: sealedFields(sealed, stopsOf(), world.taxonomy, world.timers),
    });
  }

  /* Only the topology a connection opens with carries the session. A run that began while this page was away is
     entered before the views hear of its world. */
  function onTopo({ session, ...topo }) {
    world = topo;
    if (session) enterRun(session.run_id);
    tellWorld(world);
    if (session) adopt(session);
  }

  function onSession(next) {
    if (enterRun(next.run_id)) tellWorld(world);
    adopt(next);
  }

  /* A life frame is the log of what happened: a line, a divider, a pulse, a note. What is true now is the state's
     to say, so a recording's own lifecycle reads the same way and moves no control. */
  function onPhase(ts, data) {
    const demo = data.demo ? ` — ${data.demo}` : "";
    switch (data.phase) {
      case "idle":
        events.addNotice(ts, "세션 대기");
        break;
      case "building":
        events.addNotice(ts, `빌드 중${demo}`);
        break;
      case "running":
        terminal.mark(`── ${data.demo || "?"} ──`);
        events.addNotice(ts, `실행 중${demo}`);
        break;
      case "verifying":
        terminal.mark("── verify ──");
        events.addNotice(ts, "검증 중");
        break;
      case "exited":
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
        events.addNotice(ts, "머신 정지 — sysreg 실측 갱신");
        break;
      case "resumed":
        stepper.released();
        redraw(readings.clearMoved()); /* a delta is true only of the stops it was measured across */
        events.addNotice(ts, "머신 재개");
        break;
      /* Stopped *at* something, rather than wherever the reader clicked.
         The board lights the path this is evidence for; the log keeps the
         values, because a pulse fades and a reader may look away. */
      case "stopped": {
        const stop = data.stop || {};
        const where = stop.event ? `정지 · ${stop.event}` : "정지";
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
         every repeat of an 자동 run. A repeat restates the hold's last
         arming, so the log says it dimly. */
      case "armed": {
        const stops = Array.isArray(data.stops) ? data.stops : [];
        const again = stepper.armed(stops);
        redraw(readings.clearMoved());
        stepper.say(`무장 · ${stops.join(", ")}`);
        events.addNotice(ts, `정지 지점 무장 — ${stops.join(", ")}`, { dim: again });
        break;
      }
      /* The chosen event may be rare, or may not happen on this demo at
         all. Saying so is the difference between waiting and looking
         broken. */
      case "waiting":
        stepper.say(`대기 · ${(data.stops || []).join(", ")}`);
        break;
      case "stepped":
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
        events.addNotice(ts, message, { severity: "CRIT" });
        break;
      }
      case "halted":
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
        pending(null); /* a rejected request ends its attempt */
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
     what may be asked for, and carries the rate every view needs before a
     difference between two counter values is a duration. */
  function onTraced(ts, data) {
    redraw(readings.setClock(data.span?.freq_hz));
    board.traced(ts, data);
    timeline.note(data);
    /* The one record that answers rather than reports: it goes back to the
       control that asked for it. */
    drive.answered(data.command);
    if (data.span) readout.summary(data);
    header.noteLoss(data.dropped);
  }

  /* `asked` is the question this frame ends, where it ends one. */
  function onFrame(frame, asked) {
    /* The opening topology is newer than the frames behind it, so the
       clock follows the highest stamp rather than the last. */
    if (Number(frame.ts) > latestTs) {
      latestTs = Number(frame.ts);
      header.setClock(latestTs);
    }
    const data = objectOr(frame.data, {});
    switch (frame.topic) {
      case "topo":
        onTopo(data);
        break;
      case "session":
        onSession(data);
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
        if (frame.kind === "snapshot") timeline.apply(data, asked);
        else onTraced(frame.ts, data);
        break;
      case "records":
        readout.answer(data, asked, world.taxonomy);
        break;
      case "probe":
        memory.answer(data);
        break;
      case "life":
        if (asked) timeline.refused(asked);
        if (data.phase !== undefined) onPhase(frame.ts, data);
        else onEvent(frame.ts, data);
        break;
      /* Where in the run the reader is looking: the one moment every view
         agrees on. The readings of that moment arrive just before it. */
      case "cursor":
        terminal.cutAt(data.wire ?? null);
        events.cutAt(data.wire ?? null);
        redraw(readings.forget(data.unread || []));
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
        /* S-layer topics are the manifest's own strings; each view knows
           which it reads. */
        for (const topic of readings.apply(frame)) for (const view of readers) view.arrived(topic);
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
    readout.record(choice);
    if (record.edge) board.focusPath(record.edge);
    /* The drawer's readings against the moment just picked: both are
       counter values, so the comparison is the machine's own. */
    panels.setReference(record.ts);
    /* In a replay the selection is the whole view's cursor: the panels and
       the console are returned to that moment. Live there is only now. */
    if (state.can.includes("seek")) ask("cursor", { ts: record.ts });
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
      latestTs = 0;
      header.setClock(0);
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
      redraw(readings.aged());
      for (const view of batched) view.settle();
    },
  };

  return { wire, notify, pending, picked, tour, stopAt };
}
