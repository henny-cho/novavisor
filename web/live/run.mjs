/* A demo verified, then run and driven from the page the way a reader drives it, each step waiting for what it
   should show. */

import assert from "node:assert/strict";

import { fire, walk } from "../test/dom.mjs";
import { ECHOED, openPage, pause } from "./page.mjs";

const [, , address, demo] = process.argv;
const page = await openPage(address);
const { ref, says, until, shows, press, choose, submit } = page;

/* A machine that has to be built first is waited for as long as a build takes. */
const BUILD_MS = 120_000;
const VERIFY_MS = 30_000;
const resumed = async () => {
  await until("a resume on offer", "pause", () => /재개/u.test(says("pause")));
  await press("pause");
  await shows("the machine running again", "phase", /실행 중/u);
};

await until("the catalogue", "target", () => ref("target").children.some(({ value }) => value === demo));
choose("target", demo);
ref("verify").checked = true;
await press("run");
await shows("the demo being verified", "phase", /검증/u, BUILD_MS);
await shows("a machine that ended itself", "phase", /종료 \(code=0\)/u, VERIFY_MS);
await shows("the verdict", "elog", /검증 통과/u);

ref("verify").checked = false;
await press("run");
await shows("a running machine", "phase", /실행 중/u, BUILD_MS);
await until("the boot", "boot", () => !ref("boot").hidden);
await shows("two guests", "cards", /vm0.*vCPU \d.*켜짐.*vm\d.*vCPU \d.*켜짐/su);
await page.lanes();
await shows("the timer each core fires next, by name", "panels", /Timer.*nova::/su);

/* Every drawer is open, and readings go on arriving. */
const drawn = says("panels");
const measured = await page.measures(() => pause(700));
assert.notEqual(says("panels"), drawn, "no reading arrived to be drawn");
assert.deepEqual([...new Set(measured)], [], "the page measured its layout to draw a reading");

await press("pause");
await shows("the pause", "phase", /일시정지/u);
choose("step-count", "2");
await press("step");
await shows("two steps", "elog", /2 명령 진행 →/u);
await resumed();
choose("stop-at", "gic.ack");
await press("advance");
await shows("the stop at an event", "phase", /정지 · gic\.ack/u);
await resumed();

await press("tl-next");
await shows("the record under the cursor", "tl-sel", /\w=\S/u);

page.openView("memory");
await shows("a walk", "mmap-body", /뿌리/u);
submit("mmap-at", "mmap-probe", ref("mmap-at").placeholder);
await shows("where an address leads", "mmap-note", /→ 0x/u);
submit("mmap-at", "mmap-probe", "nowhere");
await shows("why that is no address", "mmap-note", /'nowhere' is not an address/u);
await shows("the map still there", "mmap-body", /뿌리/u);

submit("cin-text", "cin", ECHOED); /* which the verified run's own script never says */
await shows("the guest's echo", "logs", new RegExp(`echo: ${ECHOED}`, "u"));
fire(walk(ref("cards")).findLast((node) => node.tagName === "BUTTON" && /정지/u.test(node.textContent)), "click");
await shows("what became of the command", "drive-note", /→ ok/u);

await press("run"); /* which reads 정지 while a machine runs */
await shows("the end of the run", "phase", /대기|종료/u);
await shows("the sealed run", "elog", /봉인/u);

page.settled();
process.exit(0);
