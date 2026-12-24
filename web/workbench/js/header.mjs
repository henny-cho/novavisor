/* The top bar: what the session is, whether the page still hears it, how
   much it missed, and the machine's clock. */

import { clockLabel } from "./format.mjs";

/* Session phases the bridge publishes, in this UI's words. */
const PHASES = {
  idle: { text: "대기", tone: "idle" },
  building: { text: "빌드 중", tone: "busy" },
  running: { text: "실행 중", tone: "live" },
  verifying: { text: "검증 중", tone: "busy" },
  exited: { text: "종료", tone: "idle" },
  failed: { text: "실패", tone: "crit" },
  /* A run read back from a file. Named rather than shown as idle: what
     is on screen is real and was real, and a reader has to know which
     of those two it is looking at. */
  replay: { text: "리플레이", tone: "idle" },
};
/* The machine that booted is not the one these are about. */
const BETWEEN = new Set(["building", "failed"]);

/* What the badge says, and in what tone: the phase, or more than it where the state knows more. A phase this
   build has no word for shows the bridge's own. */
function badgeOf({ phase, code, rest, halted }) {
  const said = PHASES[phase] ?? { text: phase, tone: "idle" };
  if (phase === "exited") return { ...said, text: `종료 (code=${code ?? "?"})` };
  if (phase !== "running") return said;
  if (rest !== null) return { text: rest ? `정지 · ${rest}` : "일시정지 (H)", tone: "held" };
  return halted ? { text: "게스트 종료 — 머신 유지", tone: "idle" } : said;
}

export function createHeader({
  phase, phaseText, boot, conn, connText, loss, lossNumber, clock,
}) {
  let lost = 0;

  loss.addEventListener("click", () => setLost(0));

  function setLost(count) {
    lost = count;
    lossNumber.textContent = String(lost);
    loss.hidden = !lost;
  }

  return {
    setState(state) {
      const { text, tone } = badgeOf(state);
      phase.dataset.tone = tone;
      phaseText.textContent = text;
      boot.hidden = !state.booted || BETWEEN.has(state.phase);
    },
    setLink(tone, text) {
      conn.dataset.tone = tone;
      connText.textContent = text;
    },
    noteLoss(count) {
      if (count > 0) setLost(lost + count);
    },
    setClock(ts) {
      const next = ts ? clockLabel(ts) : "";
      if (next !== clock.textContent) clock.textContent = next;
    },
    newSession() {
      setLost(0);
    },
  };
}
