/* The recording of a run, opened the way its reader would: its last record and its first, and a walk. */

import { ECHOED, openPage } from "./page.mjs";

const [, , address] = process.argv;
const { says, until, shows, lanes, key, openView, settled } = await openPage(address);

await shows("the recorded guest", "cards", /vm0.*vCPU/u);
await lanes();
await shows("what was typed at the guest", "logs", new RegExp(ECHOED, "u"));
key("tl-canvas", "End");
await shows("the record under the cursor", "tl-sel", /\w=\S/u);
await shows("the readings of its moment", "panels", /선택 /u);
key("tl-canvas", "Home");
await until("the console cut at the first one", "logs", () => !says("logs").includes(ECHOED));
openView("memory");
await shows("a walk", "mmap-body", /뿌리/u);

settled();
process.exit(0);
