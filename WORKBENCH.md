# NovaVisor Workbench

The workbench is a live observation and control UI for the hypervisor running
under QEMU. A single Python bridge process owns the QEMU child and serves a
browser UI; everything the firmware prints, plus the firmware's actual in-memory
state, streams to the browser over one WebSocket.

Observation is layered by cost and fidelity:

| Layer | Source | Fidelity | Status |
|---|---|---|---|
| **Console** | pty text → anchor parser | events as the firmware narrates them | M1 |
| **S** (snapshot) | guest RAM mmap + DWARF decode, polled | real state, may race a writer | M2 |
| **T** (trace) | in-firmware trace ring, drained | ordered causality | M3 |
| **H** (halt) | gdb stop + register read | ground truth at a frozen instant | M2 |

A path on the board is stroked by what watches it, and never by more
than that. All eleven are direct evidence on a debug image — a
breakpoint can arrive at them, or the rings record them — and the grade
is computed from what *this* run can do, so the same board drawn against
a stripped image with no rings shows none of them as direct. The two the
hardware performs without entering EL2, `dma` and `walk`, are watched
where the route is set up rather than in transit — the transfer starting
and the stream being bound to a VM's tables — because a hook that fires
only on a fault has watched nothing about the working path.

This document covers both how to *use* the workbench (Part I) and how to
*extend* it (Part II).

---

## Part I — User guide

### Quick start

```bash
./bootstrap                # once: toolchain + pinned Python env
./nova workbench serve     # serve on http://127.0.0.1:8787/
./nova workbench serve 10  # ...and launch demo 10 immediately
```

Open `http://127.0.0.1:8787/` in a browser. Options:

```text
nova workbench serve [DEMO] [--host ADDR] [--port N] [--variant NAME] [--verify]
                     [--trace-history RECORDS] [--record DIR]
```

- `DEMO` — demo ID or directory name to build and launch on startup. Without
  it the bridge starts idle; pick a target from the UI instead.
- `--variant` — a named variant from the demo's manifest.
- `--verify` — run the demo's verification scenario instead of an interactive
  session, streaming each step into the UI.
- `--record` — write the run to a directory exactly as the wire carried it;
  `nova workbench replay DIR` serves it back with no QEMU and no image. Each
  run gets its own `run-N` directory, opened where the run opens — at its
  build — so a run's topology, launch and seal are all in one file and a
  restarted machine's clock never runs backwards inside one. A build that
  failed opens a directory too, but only one a machine ran in, interactive or
  verifying, counts as a run when the root is replayed or read as a set.
- One QEMU session per bridge. Run several bridges on different ports if you
  need parallel targets.

To stop the server, press `Ctrl-C` in the terminal running `serve`, or send
`SIGINT` or `SIGTERM` to a backgrounded bridge (`kill -INT <pid>`) — both walk
the same teardown, also for a bridge started under `nohup`, `setsid` or a
supervisor, where the shell hands the child SIGINT ignored. Shutdown tears the
whole session down: the QEMU child is terminated and the observation surfaces under
`/dev/shm/nova-wb-*` are removed. Closing the browser tab only drops that
client — the bridge and QEMU keep running for the next connection.

### The screen

```text
┌──────────────────────────── header ─────────────────────────────┐
│ 타깃 · 변형 · 검증 · 실행/정지 · 일시정지 · phase/conn · clock   │
├─────────────────────────────────────────┬───────────────────────┤
│ system map or address map               │ VM cards              │
│ time axis                               │ measurement panels    │
├─────────────────────────────────────────┤ commands              │
│ console (per-VM tabs), panic banner,    │ event log + filters   │
│ UART input line                         │                       │
└─────────────────────────────────────────┴───────────────────────┘
```

- **Header** — pick a demo, a variant if it declares any (the picker is hidden
  when it does not) and `검증` to run its verification scenario instead of an
  interactive machine, then press `실행`. That is one button with two meanings:
  it reads `정지` while a machine is building, running or verifying and stops
  it, and either way it disarms until the bridge answers, so a click storm
  is one request. So does every control that drives the machine: the session
  as it now stands is an answer, and so is a refusal of that very request, never
  one of another. The reason is in the event log, and for a command or a stop
  control also beside it. A `정지` pressed while the build is still running takes
  effect when the build ends, and no machine comes up — the notice says so rather
  than implying an immediate stop. What `실행` sends next is the launch
  this page last made or saw — demo, variant and verify — remembered for the
  next reload: a machine launched by the CLI or another page becomes that
  launch as it comes up, so `정지` then `실행` runs the same machine again,
  while a pick made during a run stands until the next launch. In a replay there is no machine
  for any of this to reach, so the whole group — picker, variant, `검증`,
  `실행` and `일시정지` — is disabled. The phase badge tracks the session lifecycle
  (`building → running → verifying → exited/failed`); the connection badge
  tracks the WebSocket; the loss counter appears once a frame or a trace record
  was missed; the clock is the bridge's session clock.
- **System map** — the machine as layers, guests on top and memory at the
  bottom. A core names the vCPU that holds it and what that vCPU does: one
  that waits keeps its core until another is ready for it. The lamp is lit while
  a vCPU runs, hollow while it waits and plain otherwise, on the core as on the
  vCPU's own row. Picking a block dims what does not touch it and narrows the event
  log to the badges of the paths that do, where it has any; `Escape` or picking
  it again lets it go. By keyboard the map is one press of `Tab`:
  the arrows, `Home` and `End` move among its blocks and paths, and `Enter` or
  `Space` picks. The view and console tabs take the same keys, and a tab
  reached is a tab shown.
- **Console** — one tab per VM plus the hypervisor. The input line sends UART
  bytes to the focused guest (`Enter` to send; the `Ctrl-T` button, or the key
  itself, sends `0x14` to rotate console focus between VMs). It stands down
  wherever the bridge would refuse the bytes — no running machine, a paused
  one, or a replay — and so do the command buttons, for the same
  reason: what a paused machine is handed, it acts on at the resume. A command
  EL2 has not taken within half a second of running time is reported beside the
  commands and in the event log, because no trace record has come to answer it: a
  machine never sent a command halts as its last guest ends, and may drain none
  after that.
  A dot marks the tab of the VM host input goes to, and the input line names
  it with its power state, or that it has no console. The firmware moves on
  from a VM that cannot take input only when the next byte arrives, and that
  byte goes to the VM it moves to; until then the line shows the one it still
  points at. An image without telemetry shows neither.
- **VM cards** — under a line saying which demo runs and what it shows, per VM:
  its name from the configuration the image is built from, or its binary's
  where that gives none, its slot and vCPU count from that configuration, its power state, how many lives and
  warm resets it has had, who asked for the last lifecycle, how long until the
  heartbeat it owes, and the last line it printed. A command that names a VM
  (`정지`, `리셋`, `기동`, an SPI) is on the card of each VM it can name.
- **Measurement panels** — live firmware state; see below. They and the event
  log share the height the cards and the commands leave, and a column too short
  for the least of each scrolls.
- **Commands** — what the running firmware accepts that names no VM, how long an
  answer can take, and EL2's answer to the last command from any of the
  buttons, or why it was not taken.
- **Event log** — console lines classified into subsystem badges
  (TRAP, IRQ, SCHED, SMP, …) with severity; badges act as filters. A badge is
  in the colour of the layer whose work it is, and of its severity on a row
  that is a warning or worse. `전체` shows every badge again: it switches the
  muted ones back on and lets go of a block picked on the board.

### What a colour means

One meaning each, in both themes, all of them set in `css/tokens.css`:

| Colour | Token | Means | Where |
|---|---|---|---|
| orange | `--act` | look here, press this next, changed at this stop | the selected tab and slot, `실행` before a run and `재개` in a pause, a held machine's phase badge, the time cursor, moved values, keyboard focus |
| green, yellow, red | `--good`, `--warn`, `--crit` | how the machine is | phase and connection badges, state dots, verdicts, log rows |
| cyan | `--el2` | the hypervisor's work | its band, chips, paths, badges and timeline lanes |
| steel | `--pe` | the physical cores' | the same |
| lime | `--ic` | the interrupt controllers' and the SMMU's | the same |
| teal | `--dev` | a device's | the same |
| blue, pink, violet, sand | `--vm0` … `--vm3` | which guest | its block, card, console lines, address windows, and the core it lives on |

How well a path is seen is its stroke, never its colour. On the timeline a lane
is in its layer's colour and a further core's marks are nearer the ink.

### Measurement panels (S layer)

Panels render firmware globals decoded straight out of guest RAM while the
machine runs. Field names come from the firmware's own debug info; values
arrive at each topic's polling rate and only when they change. An instant is
read against the newest one held, so it is drawn again as that moves on, though
its own topic says nothing.

**Which drawer a reading lands in is its own topic name.** Every topic is
spelled `subsystem.thing`, so the prefix is the drawer: a topic the bridge
starts publishing arrives in a drawer named after its subsystem, drawn as the
shape the bridge sent it in, with nothing written in the UI for it. Seven
drawers override that drawing because they join several topics into one table,
and whatever an override does not draw follows it below as a generic table. A
topic whose job is to date another one (`ctx.synced`, `vgic.synced`) is a row
nowhere — it becomes the age on the heading, or on the rows, it dates.

The buttons above the drawer are **independent toggles, not tabs** — switch
on as many as you want and they stack in the order listed below, each with
its own header and freshness stamp. Sizes differ by an order of magnitude
(Sysreg is ten rows and only moves on a pause; the context dump is forty),
so which combination fits is your call. The choice survives a reload, and
only the drawers you have open are rendered. After a stop, each button also
carries how many values in its drawer moved since the previous stop — which
is what says which drawer to open next.

The topology advertises **what this run's image can answer**, and the drawers
follow it. A full profile publishes 33 observation topics, which with the halt
layer's `sysreg` make the ten below; a profile composing no SMMU resolves
neither `smmu.stream` nor `dev.dma`, so its runs offer no **smmu** drawer at
all and **Devices** without the DMA device.

| Drawer | What it shows |
|---|---|
| **Scheduler** | per-pCPU resident vCPU (the vGIC's record) and how long it has been resident, FP ownership/trap; per-slot power (`Off/OnPending/On`), run state, affinity; slice length |
| **Timer** | per-CPU programmed deadline and the soft timer it fires next, named as the image names its holder (`nova::vcpu::g_slice[0]`, `nova::g_heartbeat[1]`, …); per-VM CNTVOFF |
| **Context** | one vCPU slot at a time (picked from the run's own): the trap frame `x0–x30, sp, elr, spsr, esr, far` from the last EL2 entry, why it was taken as one line (`EC` and its name, `IL`, `ISS`, `FAR`, `ELR`), and the saved EL1 register bank |
| **IVC** | both shared-memory rings at PA `0x6000_0000`: write/read indices and a 16-cell occupancy strip, or `링 아님` where the indices lie further apart than a ring can hold, as when the guests keep something else there |
| **PSCI·SMP** | per-VM lifecycle (claim phase, stop, on, epoch, pending core mask, restart budget, who asked for the last one) and per-core online/mailbox state |
| **Devices** | vUART FIFO head/count/IMSC, the VM host input goes to, the DMA device (owner, state, deadline), and the heartbeat deadline each VM owes |
| **Sysreg** | H-layer ground truth captured by the pause button (see below) |
| **smmu** | the stream table entries a run configured: translating through a VM's own Stage 2 root, or aborted so every transaction is refused |
| **vgic** | list registers in flight with the physical interrupt behind each, the device SPIs posted but not yet taken into one, the INTIDs the emulated distributor has set, the ones pending outside the list registers (`held_spi` per VM, `held_private` per vCPU) with the enable, priority and route the guest gave them, each vCPU's own priority mask and group enable, the resident slot per core, the LR count |
| **vm** | the guest table compiled into the running image (vmid, vCPUs, core, uart, auto-start, and in hex the IPA, load PA and size) |

Reading values:

- An array per core, per VM or per vCPU has a row for each core and for each
  guest this run loads, under its name (`cpu0`, `vm1`, `vm1.s2`, where `s2` is
  the flat vCPU slot). A heading that leaves some out says how many it shows
  (`3/8`); a VM the image configures and the demo loads no guest for is left out.
- Register-like values are hex strings (they are bit patterns; JSON numbers
  lose exactness past 2^53).
- An empty `std::optional` or a saturated 64-bit sentinel (`kNoDeadline`, …) renders as `—`.
- Booleans render as `●` / `·`.
- A counter value reads as the time it names: an instant by how long ago it was
  or how long until it comes (`4.0ms 전`, `441us 뒤`), a length as a duration.
  The present is the newest reading held. With a mark picked on the strip an
  instant is its distance from that mark instead, by sign (`+441us`). The raw
  ticks stay in the tooltip. The board always places an instant against the
  present.
- A reading that shadows registers living in hardware carries, in its heading
  or in each row of a generic table, how long ago this slot's copy became true
  on the machine's own clock.
- Each drawer's freshness line shows the source layer (`src S` / `src H`) and
  how old its newest reading is against that present (or `선택 ±Δ`, against a
  picked mark), falling back to the session timestamp of its newest
  frame while the counter's rate is still unknown.

### Pause: H-layer inspection

The `일시정지` (pause) button appears while a session runs:

1. The bridge attaches to QEMU's gdb stub, which stops the whole machine —
   **including the virtual clock**, so the guest cannot observe the pause.
   The connection *is* the stop and is held until you resume.
2. It reads, per core: `pc, HCR_EL2, VTTBR_EL2, VTCR_EL2, SCTLR_EL2,
   CNTVOFF_EL2, CNTV_CTL_EL0, CNTV_CVAL_EL0, ELR_EL2, SPSR_EL2` — published
   to the **Sysreg** panel — and then the whole observation manifest.
3. The machine **stays stopped** until you press `재개` (resume).

While paused, the console input line and the command buttons stand down (the pty
and the command ring would hold what they were given until the resume). If the register sweep fails after the attach
already landed — say the gdb socket is taken by an external debugger — the
bridge lets go of the machine before reporting, so a failed pause never
leaves a silently frozen one. Reloading the page while paused is safe:
the pause state (and the 재개 button) is restored on connect, and so is an
inspection still in flight — 중지 comes back with it.

Known limit: QEMU's gdbstub exposes no `ICH_*`/`ICC_*` registers, so GIC and
list-register state is not part of the halt sweep; the S-layer vGIC shadow is
the source for interrupt state.

### Stopping at an event

`일시정지` stops the machine wherever it happens to be, which on a live
machine is the idle wait almost every time — ten pauses in a row land on the
same instruction. The **정지 지점** controls stop it somewhere that means
something instead:

| Control | What it does |
|---|---|
| **정지 지점** | which event to stop at, from the bridge's catalogue — or `정지 없음`, which is a choice and not merely the initial state: it is what launches a machine meant to keep going |
| **다음 사건** | run until that event, then stop; refused while nothing is chosen, since a machine advancing to no event runs until the wait budget expires and stops nowhere |
| **명령 진행** | advance by instructions — for looking *inside* an event. The box beside it says how many, from 1 to the ceiling the bridge publishes in `topo.limits.steps`; a larger number is corrected in the box rather than cut silently on the far side, and the count is remembered between sessions |
| **자동** | repeat, one second apart, so events pass at a readable speed; it stays pressed until the bridge lets the machine go |
| **중지** | take the machine back from a run that is still going, or end a step batch where it stands |

Every one of them needs a machine that is running and one the bridge is not
already holding for a command — it holds one inspection at a time, so a
second click could only be rejected. The hold is the bridge's fact, part of
the session state it publishes (`hold` names the command until the machine is
let go, after the sweep) rather than remembered from the click: a 다음 사건
run can outlast its click by minutes, and an 자동 run answers fifty times
before it ends. 중지 is on screen exactly while there is a hold, whatever
asked for it — a stop armed at launch and a page reloaded mid-run included —
and 일시정지 stands down for the same hold. The log keeps every stop of an
자동 run; the re-arming between them restates the hold's first and is
written dim.

A stop publishes more than a pause does. The notice names the gdb thread the
machine stopped on, which on an SMP machine is which core. The event's own
arguments are read out of the argument registers — so stopping at the interrupt
bind shows the physical INTID and the virtual one it was bound to — and the
**whole** observation manifest is re-read and published as
`src H`. Nothing is moving, so those reads are all of one instant, with no torn
value and no writer racing the reader. This is the one place the S layer is
exact. Those readings are of raw addresses the firmware never stamped, and the
stop's own instant cannot be read (QEMU's stub exposes no counter), so every
reading of a stop carries the same `ts`: the machine's clock as of its last
trace record — or its last published slot, on an image without a ring — which
is the stop from below by at most one event. Stamp columns and the drawer's
placement read against that rather than against the last poll.

Paths on the board that can be stopped on are drawn solid and legended **M**.
A pulse there is not a sample or a log line; it is the event.

Two things worth knowing:

- **Stepping is for looking inside an event, not for reaching one.** A step
  costs about 700 µs over the debug socket, so the default forty is a fraction
  of a second and the ceiling a few seconds. A batch is taken one instruction
  at a time and the forward controls stand down until it finishes. Breakpoints
  are how you arrive.
- **A step at `wfi` does not finish.** The hypervisor idles there between
  events and the instruction retires only when an interrupt arrives, so the
  control reports `대기 중` and hands the machine back rather than hanging.

Short demos are over before a browser could ask for anything — the DMA demo
finishes its transfers inside the first second of guest time. Selecting a stop
before pressing 실행 arms it during EL2 boot, ahead of any guest code.

The gdb connection *is* the stop: it is held while the machine is stopped and
dropped to resume. The machine is given no QMP socket: one stopped over QMP
answers no `vCont` and no breakpoint packet at all, with no error.

### The trace layer (T)

EL2 writes every event it reaches into per-CPU rings in a reserved
physical region, and the bridge drains them at the poll rate. That
changes what the drain interval means: it is a bound on *latency*, not
on coverage. A sampled layer misses anything shorter than its interval
no matter how fast it runs — the interrupt bind was never once caught at
10 Hz or at 500 Hz — and a ring simply has it.

The rings are a handover buffer, not a memory: each core's ring is sized
to survive one second at the peak fill the board declares — 133k records
a second a ring, a ceiling above the ~42k/s a Linux boot actually
reaches — and a build reserving less fails rather than lapping inside a
drain interval. So the drain loop runs at 5 ms on its own clock, and what
it drains goes into a 16 MiB history on the bridge, minutes deep, sized
by `--trace-history`.

Two kinds of overwrite, named apart. A firmware ring lapped before a
drain means the bridge was late, and is reported as `dropped`. The
history wrapping onto its own oldest record means the horizon was
reached, which is normal running, and is published as `span.full`.
Reporting the second as the first would leave the one actionable number
permanently non-zero on any session past a few minutes.

What was dropped is counted in the header's `유실` badge. The note under the
strip says `지평선 도달` once the history has wrapped, and what the ring depth
buys on this host:
`링 0.3초 @ 12k/s · 최악 정체 664ms (1/5) · 자기 CPU 99%`. That
last word says whose the worst stall was — the bridge's own CPU, its
garbage collector, or `미실행`, time the process was not running at all —
with the three terms in ms in the tooltip, because a 664 ms stall that is
99% self CPU is a fact about the instrument rather than about the machine.

The wire still carries counts per path and the last event of each,
~650 bytes per window, plus the span. The rest is asked for, from the same
history: the strip asks for what it draws, and a picked mark and a terminal
ask what the records say, decoded once by the bridge:

```console
$ ./nova workbench trace --since 0.05
  ivc.doorbell=138  sched.switch=138  trap=277  vgic.inject=138  vgic.private=138
    270296us cpu0 vgic.bind     vm=0 vintid=37 pintid=37
    270407us cpu0 vgic.inject   slot=0 vintid=37 lr=0 pintid=37
    270732us cpu0 vgic.eoi      slot=0 vintid=37 pintid=37
```

Where a bridge runs the machine this reads that bridge's history, not the
rings: two consumers with two cursors over one ring answer differently
about one run, and the rings hold seconds where the history holds minutes.
`--since` says how far back to start and `--follow` keeps printing, on one
clock until the next machine starts. A machine with no bridge is read off
its rings, which is what lets it work with no browser and no image at all.
A stretch holding more records than a terminal was asked to list comes back
as a count rather than as lines — the same rule the strip follows, and the
reason a reader narrows.

An interrupt bound, injected 111 µs later, completed 325 µs after that.
Neither sampling nor a halt can produce that: one misses it, the other
shows a single instant rather than a sequence.

**What the ring records.** The catalogue is one list with two uses: 25
record kinds, 23 of which are also places the machine can be stopped.
Six cover a stretch rather than an instant — `sched.switch` is the
outgoing vCPU's residency, `vcpu.wait` how long a vCPU waited and what ended
it, `timer.late` how late a timer was serviced,
`irq.latency` a guest's IRQ entry delay, `vm.lifecycle` how long a VM was
out or took to start, and `trace.gap` the part of the axis nothing was
watching. The strip draws those as bands, one sub-lane per core, so
stretches that overlap in time read as a gantt of who held which core
rather than as a solid block. Two vCPUs of one core can wait at once, and
those two bands do lie over each other: the record a mark opens says whose
each is.

The two that are not stop points are the two with no instruction to break
on. `panic` is the first EL2 failure and the caller that raised it:
console text and the ring cannot be ordered against each other, so this
is what says which records the machine wrote before it died. `trace.gap`
the reader writes itself, where records it could not recover would have
been. Of the rest:

- `guest.fault` names the vCPU nothing could emulate for, the exception class,
  the instruction it struck and, for an abort, the address.
- `vm.lifecycle` names how a VM's lifecycle ended — `stopped`, `restarted`,
  `left_stopped`, `dma_failed`, `started` — and who asked for it — `boot`,
  `host`, `manager`, `guest`, `watchdog`, `vcpu_fault`, `dma_fault`.
- `smmu.fault` names the stream, the SMMU's event type and the address the
  device asked for, beside the VM and the generation it is charged to, which is the epoch
  that instance was claimed under, or `4294967295` for the boot check's own.
- `smmu.abort` is a stream being shut into a blocking STE by a fault or by its VM
  going down.

**A run is sealed once.** Whichever boundary arrives first — the bridge
closing, a target replaced, the machine exiting on its own, its scenario
ending — the run's
records are added up and published as one event-log row (`런 N 봉인`):
how many of each kind, broken down where the kind alone is too coarse to
act on (traps by EC, `timer.late` by timer, `vm.lifecycle` by VM,
`vcpu.wait` by vCPU slot), whether
the trace is whole, and for each counted span row the p99.9 its own
samples support. The bridge names each row the way it names a record's own
values, `trap ec=DataAbortLower`, and `nova perf firmware` prints the same
name. A quantile is claimed only for a complete run, because
a lost record is a lost sample. The row is part of the run's log, so a
browser that joined after the seal still reads it.

Things worth knowing:

- **The writer never waits for the reader.** Rings overwrite when full,
  because a closed browser tab must not be able to stall EL2. Loss is
  therefore possible, and it is always counted — `dropped` on the wire
  and in the report. A demo that front-loads thousands of traps will lap
  before the bridge attaches, and says so.
- **Traps outnumber everything else by ~400:1.** An undrained region is
  almost entirely traps within a few thousand events.
- **No debug info is involved.** The region describes its own geometry,
  so the T layer works on a stripped image and keeps working when
  symbol resolution for the S layer fails.
- Cost: +1.34% on the trap-heavy Linux demo, at ~1500 events/second.

### Verify runs

`nova workbench serve <demo> --verify`, or the `검증` checkbox, streams the
verification scenario: each carried step appears in the event log as its index,
the step count, what the step was — a console pattern, a reading, an event
waited for, a walk, a command — and how long it waited, which is what names the
slow step in a scenario that ran long. The session ends with a `verify-pass`
badge or a `verify-fail` badge, both carrying how many steps were carried of
how many, and the failing one also the failure kind and the step that failed.

A verifying machine is observed and recorded like any other: its state and its
trace fill the panels while the scenario judges it, and its totals are sealed
after the last step and before the outcome. Only the scenario drives it, so
input, commands, `일시정지` and the stop controls are refused until it ends;
`정지` still ends it.

### The CLI twin

Everything the S layer observes can be asked from the terminal, without a
bridge or a browser:

```console
$ ./nova inspect symbols
topic                address    size    hz  shape
sched.cpu         0x4007c480     128    20  CpuSched{since,fp,fp_trap}[2]
timer.queue       0x4007bb40     128    10  pointer64[2]
ivc.page          0x60000000    4096    10  ivc_page{ring0,ring1}
...
```

This resolves the same observation manifest against the built debug ELF using
the same reader the poller uses.

### Troubleshooting

| Symptom | Meaning |
|---|---|
| Panels show `실측 대기 중` | No session is running yet, or the S provider could not attach. Watch the event log for `snapshot-unavailable` (symbol resolution failed — rebuild the image) |
| `유실 N` badge | The frame window overflowed (oldest console frames are dropped first), or a trace ring lapped before the bridge drained it; click to reset the counter |
| Pause rejected (`halt: session is …`) | The pause path needs a RUNNING interactive session with observation surfaces; it is unavailable while building, verifying, or idle |
| Port already in use | Another bridge is running; pick `--port` or stop it |

---

## Part II — Developer guide

### Architecture

```mermaid
flowchart LR
    Q[QEMU child] -->|pty console| AP[anchors parser] --> ST[StateStore]
    Q -->|memory-backend-file| RAM[(guest-ram file)]
    Q -->|unix socket| GDB[gdbstub]
    RAM --> PR[ElfRamProvider<br/>mmap + DWARF] --> PL[SnapshotPoller<br/>rate + diff] --> ST
    GDB --> HI[HaltInspector] --> ST
    ST --> WS[WS flush 50ms] --> UI[browser UI]
    ELF[novavisor.elf] -.resolution.-> PR
    MF[observe.py<br/>observations.py<br/>manifest] -.single source.-> PR & CI[CI manifest step] & CLI[nova inspect symbols]
```

Two layers, each importing only what is below it. The machine's readers
(`novakit/machine/`) import only `core` and `image`, and so nothing of demos, of
the bridge or of how a machine is launched:

| Module | Responsibility |
|---|---|
| `taxonomy.py` | badge, layer and severity vocabulary — single source, shipped to the UI in the topo snapshot |
| `observations.py` | **half the observation manifest**: how each topic is sampled and spelled (see below) |
| `derive.py` | firmware bit encodings turned into what they mean, once, before the wire |
| `regions.py` | opening the guest RAM file, and what is answered where its content cannot be: not yet, laid out in a way this build does not read, or refused as asked |
| `snapshot.py` | `SnapshotProvider` seam, `ElfRamProvider`, `SnapshotPoller`, hand-declared guest-page layouts |
| `halt.py` | `GdbClient` (RSP), `HaltInspector` |
| `trace.py` | `TraceReader` (T layer), the wire summary, window shaping, a run's totals, and the `nova workbench trace` report |
| `events.py` | **the event catalogue** — where the machine can be stopped, what each record's words hold, which path a stop is evidence for, and what this run can actually witness |
| `paths.py` | the paths the board draws, and the rule that none may look more certain than what watches it |
| `hardware.py` | the board map the UI draws, read from the headers that already define it |
| `regimes.py` | the translation regimes a run has, and the tables behind them |
| `translation.py` | descriptor encodings, and the walk over them |
| `commands.py` | what the host may ask a running machine for, and how it asks |

The bridge (`novakit/services/workbench/`) launches a machine, reads it through
those, and serves what they say:

| Module | Responsibility |
|---|---|
| `anchors.py` | pty chunks → lines → classified events (pure functions) |
| `protocol.py` | envelope construction, uplink validation, session clock |
| `store.py` | frame batching window, what a late joiner is told again |
| `state.py` | **what the session is**: its phase, and the machine it launched — booted, ended, panicked, at rest, held — as one value, and what each state lets a client ask for (pure) |
| `session.py` | QEMU child lifecycle, `Surfaces`, verify streaming; the one owner of that state |
| `server.py` | the only socket owner: WS serving, static files, the loops it drives, the handler table every uplink is admitted by |
| `dispatcher.py` | uplink parsing, asking the session before a handler acts, query slotting and cancellation |
| `static.py` | pure static-file resolution for the UI |
| `poller.py` | the poll loop: publishes S-layer snapshots and keeps the observation and memory-map state |
| `inspector.py` | the H layer's asynchronous half: pause, step, advance, and what a stop publishes |
| `trace_drain.py` | the drain loop and the turnaround budget it paces itself by |
| `history.py` | the bridge's memory of a run: an overwriting ring of drained records, and the span it publishes |
| `recording.py` | writing a run down as the wire carried it, and reading it back |
| `client.py` | a running machine from a terminal: its trace, asked of the bridge where one runs the machine, and one command into its ring |

Reading the ELF is not one of them: symbol addresses and DWARF layouts are a
build input, read by `novakit/image/elfsym.py`. Nor is what verification and CI
do with these readers: `novakit/services/steps.py` carries out the steps a
console cannot, and `checks.py` beside it holds the manifest to an image and
prints the `inspect symbols` report.

UI modules (`web/workbench/js/`): `main.mjs` (wiring), `net.mjs`
(reconnect + seq dedup), `session.mjs` (what a frame means to the page, and
when the views start over), `world.mjs` (what a run is made of) and
`readings.mjs` (what its machine last said), each one copy for every view,
`header.mjs` (the top bar), `readout.mjs` (the
line under the time axis), `launch.mjs` (the launch group),
`stepper.mjs` (the stop picker and the three ways to reach one),
`console.mjs`, `cards.mjs`, `events.mjs`, `panels.mjs` (the panel
drawers), `view_slot.mjs` (which view is over the console, and how tall),
`board.mjs` (the machine drawn as layers), `memory.mjs` (what
an address means on this machine), `drive.mjs` (the command ring),
`timeline.mjs` (the time axis), `cursor.mjs` (one reading as a view takes
it), `format.mjs`, and `primitives/` — the
table and stream-log widgets the views share, the arrow keys within a set of
controls, and what the browser keeps.

### The time axis

Under the board, in the same slot, so its height comes from the board's
share rather than from the column the console already negotiates for. It
says the height its lanes need and `view_slot.mjs` finds it: the slot is as
tall as the board and the strip together ask for, short of what the console
keeps, and the same on either tab. One `<canvas>`: a few thousand marks as
DOM nodes would spend the board's per-batch layout budget many times over.

Everything is binned into the columns the strip actually has. Two
hundred events in one pixel drawn as two hundred marks is a solid block,
and a solid block reads as "continuously busy" whether it was two events
or two thousand; a window of single events falls out of the same
arithmetic as plain ticks, so there is no mode to switch.

A lane whose records cover a stretch is painted as bands under the marks,
and split into one sub-lane per core the board published. Stretches on
different cores overlap in time, so one band per lane would stack them
and a run of switches would read as a solid block rather than as a gantt
of who held which core. Where a lane appears, and which record draws in
it, both come from the catalogue the topology carried.

The canvas is an output and never the storage. Following moves the x
mapping every frame and a resize rescales it, so a strip keeping its
history in painted pixels would lose it at the first resize and — since
following asks only for the tail — never get it back.

What it holds is the answers it was given: stretches of the run, each as
its records or, where there are too many to list, as their density.
Following asks for the stretch since the last answer, whichever kind that
was, and keeps those the last five seconds still reach. So a burst is a
patch of density between listed marks, and stepping does not call the two
marks either side of it neighbours. A folded strip does not follow, and
asks for the present when it is opened.

Drag narrows and stops following, double-click widens to everything the
bridge holds, and the follow button returns to the present. A replay opens
on everything it holds and has no present to follow, so that button stands
down; a recording with more records than the strip may ask for opens as
density, and dragging narrows it to the records themselves. Clicking a
mark names the record and lights its path on the board; shift-clicking a
second gives the gap between them. A picked mark offers **여기서 멈추기**,
which is where one catalogue for two consumers is repaid: the moment
found in the trace is already a stop point, so wanting the next one is a
lookup rather than a second table.

### Observation surfaces

`board.attach_workbench(command, *, shm_path, gdb_path=None)` extends
a composed QEMU command **additively** — the frozen `MACHINE_ARGS` are never
edited. Guest RAM becomes a shareable file (`memory-backend-file`, `share=on`),
and gdb listens on a unix socket. `open_surfaces()` holds the endpoints under
a short `/dev/shm/nova-wb-*` directory (unix socket paths are limited to ~108
bytes) and removes it when its `with` block ends; the session resets them when
a run ends, so neither a restart nor a terminal reads a dead machine's RAM.

The image a run boots is there too, copied with its view as soon as it is
built. Whatever is built next replaces the tree's image and leaves the run's
alone, so a terminal, a step and a debugger read a machine with the addresses it
was built with. Builds take turns: the tree's directory is locked while its
output changes, and a second builder says that it waits. A build started by
CMake or an IDE takes no part in that.

The opener keeps that directory locked for as long as it lives, and the kernel
lets go of the lock when it dies, however it dies. So `nova workbench command`
and `trace` find only a run whose opener is alive, and the next run to open
removes what a killed one left behind, once that has been untouched for a
minute. A QEMU that outlives a killed `nova demo run` is not found either.

Two files in it say what a terminal may do. `guest-ram` is there while a
machine is, and goes with it. `driven` is there when the opener writes the
command ring itself, as a bridge and a verification do: a ring has one write
cursor, so `nova workbench command` goes to the newest machine without it.

Address translation is one constant: the image is identity-mapped from
`RAM_BASE = 0x4000_0000`, so `file_offset = address − RAM_BASE`.

### Wire protocol

Every frame is one envelope; a WebSocket message is a **batch** (JSON array)
flushed every 50 ms:

```json
{"v": 13, "seq": 412, "topic": "sched.cpu", "kind": "snapshot",
 "ts": 3417000000, "src": "S", "data": {"values": [...]}}
```

- A frame is a broadcast, an opening or an answer, and carries one of `seq`,
  `as_of` and `reply_to` accordingly.
- `seq` numbers what every page is sent, and is monotonic per bridge; clients
  drop duplicates (a frame may be seen twice across connect replay and the next
  flush). The opening frame is made for one socket: its `as_of` is the newest
  broadcast it already accounts for, from where that client goes on counting.
  Once the batch it opens is applied, a broadcast up to `as_of` still in flight
  is dropped: it is older than what the batch said.
- An answer goes only to the page that asked, in the next batch, at the place
  among the broadcast where it was ready. It takes no number, and no other page,
  late joiner or recording has it.
- `ts` is session-monotonic nanoseconds, anchored at bridge start.
- Each page has a queue of its own and nothing waits for one that has stopped
  reading: after a second of messages it has not taken, it is disconnected, and
  a bridge that is shutting down drops its pages without a goodbye.
- On connect a client receives a topology snapshot made for its socket plus
  what this machine has said, in the order it said it: every topic's newest
  snapshot, and the events of each stream up to that stream's own limit
  (`LOGS` in `protocol.py`), so a busy stream never empties a quiet one. A new
  machine, a verify run included, starts from nothing. The connect topo also
  carries `bridge` (a per-bridge token — a change means the bridge restarted)
  and `session`, the state below.
- **What is true now** is the `session` snapshot, published whole each time any
  of it changes, so a page that watched and one that just joined hold the same:

  | Field | Meaning |
  |---|---|
  | `phase` | `idle`, `building`, `running`, `verifying`, `exited`, `failed` or `replay` |
  | `code` | how an `exited` session ended, else null |
  | `run_id` | which machine this is about; a change is a run boundary, where a client clears panel values and counters |
  | `booted`, `halted` | the firmware said it booted; every vCPU has ended |
  | `panic` | the panic line, or empty |
  | `rest` | null while the machine runs, else the event it is stopped on, empty when it stopped on none |
  | `hold` | the halt command the bridge holds the machine for, or null |
  | `can` | what the bridge would take now: any of `launch`, `stop`, `input` (console bytes and commands), `inspect` (pause, resume), `advance` (to an event, by instructions), `abort`, `seek`. It refuses by the same rule, so a client enables its controls by this and nothing else |

- **What happened** is the log. A `life` frame carries the `phase` a session
  entered or an `event` that happened within it, never both, and no client
  works out the state from either. `stopped` puts where the machine came to
  rest under `stop`; `armed` (`stops`) is published each time a run lets the
  machine go again, at launch and at every repeat.
- Structural downlink topics are fixed (`topo, session, console, ev, life,
  verify, sysreg, trace, records, probe, cursor`); **S-layer topics are plain
  strings taken from the manifest this run's image answers**, so adding an
  observation adds a topic without touching the protocol.
- Every panel-consumed snapshot (S topics and `sysreg`) carries its payload
  under `data.values` — one contract for the whole panel drawer — and, where
  the firmware clock is known, `data.ts`: the publisher's stamp for a polled
  copy, the stop's floor (newest ring record, else newest published slot) for
  every reading of a halt sweep.
- Uplink (client → bridge): `target` (launch a demo — `variant`, `verify`, and
  `stops` to arm as the machine boots), `stop` (point the session at nothing),
  `uart` (bytes to the focused guest), `halt`
  (`{"cmd": "stop"|"cont"|"step"|"run"|"abort", ...}` — `run` takes `stops`,
  `repeat` and `period`, `step` takes `count`, bounded by `repeats`, `period`
  and `steps` in `topo.limits`), `cmd` (an op into the firmware's command ring),
  `probe` (an address to translate), `trace` (a window `from`–`to`: when, what
  and on which core for up to `limit` records, which is `buckets` unless
  given, else their density in `buckets` columns), `records` (the same stretch
  as decoded records, or only their count past `limit`), and `cursor`
  (where in a replay the reader is looking). The last four name their answer
  too: the kind tells the two apart, and a second topic for asking would say
  the same word twice.
- Every uplink carries a `request_id`, and the frame answering it reflects it
  as `reply_to`. It need only differ from the page's own other requests. A
  topic with no handler, or one asking for what the state's `can` does not
  list, is refused by name in an `uplink-rejected` life event rather than
  ignored. So is a `cmd` that EL2 leaves in the ring, and a number out of its
  range, which is neither clamped nor rounded: a halt command is read whole
  before the machine is stopped for it. A reason that opens with
  `internal failure` is the bridge's own defect and not the request's.

### The observation manifest (S layer)

The manifest is two halves that meet at the topic, and neither answers alone:
a topic in one and not the other stops the bridge at startup.
`novakit/image/observe.py` is the build's half — which global feeds which
topic and which of its members travel, since only an image can answer that.
`observations.py` is the bridge's — how often a topic is sampled and how it is
spelled on the wire.

```python
# image/observe.py — what to read
Want("sched.cpu", "nova::vcpu::g_sched")
Want("ctx.trap",  "nova::vcpu::g_vcpus", ("ctx",))

# observations.py — how it is sampled and spelled
"sched.cpu": Policy(rate_hz=20, stamps=("since",))
"ctx.trap":  Policy(rate_hz=2, hex=True, as_of="ctx.synced")
Obs("ivc.page", pa=_BOARD["NOVA_BOARD_IVC_SHM_PA"],
    layout="ivc_ring_page", shape=derive.ivc_rings)
```

- `topic` — the wire topic the decoded value feeds, and, in its prefix, the
  drawer it is drawn in.
- `symbol` — C++ qualified name; `elfsym.mangle()` produces the linkage name
  (no external demangler), the symtab gives address/size, DWARF gives layout.
  Anonymous namespaces are written `(anonymous)` and mangle to a
  `12_GLOBAL__N_1` component **plus an internal-linkage `L` prefix** on the
  terminal name.
- `fields` — restrict a struct decode to selected members.
- `rate_hz` — per-topic polling rate (the poll loop ticks at 50 ms), checked
  against the rate the firmware itself publishes at rather than clamped to it:
  a clamp would make a typo behave like a considered number.
- `hex` — ship integers as hex strings (bit patterns; JSON loses > 2^53).
- `shape` — a firmware encoding turned into what it means before the wire
  (`derive.py`): an all-bits-set "none" becomes null, a packed list register
  becomes the interrupts it is carrying.
- `as_of` — for memory that shadows registers living in hardware: the topic
  carrying when that copy became true. It is drawn as no row of its own; it
  becomes the age on the heading, or on the rows, it dates.
- `stamps` / `durations` — which of a reading's fields hold a counter instant
  and which a count of ticks. No ELF can say it — the DWARF reader folds a
  typedef into its underlying type — so it is declared here beside `hex`, and
  it is what lets a panel show a time instead of a number.
- An enumerator travels as the image names it, without the `k` the source marks
  a constant with; nothing after `elfsym.py` takes it off again.
- What indexes an array is not declared: its type says it
  (`DomainArray<VmId, …>`), and `elfsym.py` reads it from there.
- `pa` + `layout` — for state in **guest memory** (no DWARF): a fixed physical
  address decoded with a hand-declared layout from `snapshot.PAGE_LAYOUTS`.

The reader sits behind a swappable seam:

```python
class SnapshotProvider(Protocol):
    def read(self, obs: Obs) -> object: ...
    def close(self) -> None: ...
```

`ElfRamProvider` implements it with mmap + DWARF today; a firmware-published
telemetry block can replace it later without touching the poller, store, or
UI. The bridge lets go of the provider when the session announces a new run,
because a rebuild moves symbols. A torn enum read (`TornRead`) skips that observation
for one tick; the next tick sees a consistent value.

**Adding an observation:**

1. Append a `Want` to `observe.OBSERVED` and a `Policy` to `POLICY`, under
   the same topic.
2. Confirm resolution: `./nova inspect symbols` (or run
   `tests/machine/manifest_test.py` with the debug ELF built).
3. CI enforces it from now on — the static lane's `manifest` step resolves
   every entry against the freshly built image, so a renamed symbol or a
   reshaped struct **fails the pipeline** instead of silently blanking a panel.
4. Nothing in the UI. The topic's prefix names its drawer and the reading is
   drawn there in the shape the bridge sent; an override is written only to
   join it with other topics into one table. The topic string itself is the
   wire contract.

### The halt path (H layer)

`halt.HaltInspector.pause()` = attach to the gdb stub, which stops the machine
→ for each gdb thread (one per core): select with `Hg`, read `INSPECT_REGISTERS` by name via `p<regnum>`.
Register numbers come from the stub's `target.xml` (including `xi:include`d
documents): sequential assignment unless a `regnum` attribute says otherwise.
The result is published as one `sysreg` snapshot (`src: "H"`) followed by a
`paused` life event; `resume()` drops the connection. The machine stays stopped
between the two — pausing is an inspection state, not a transient.

Every command the controller takes — `stop`, `cont`, `step`, `run`, and the
arm at launch — runs inside one hold, which is the state's `hold` from the
moment the command is accepted until the machine is let go. `abort` is the one
command taken during a hold, and it ends only the command it was sent to: a
run's wait loop asks for it between slices and a step's instruction loop
between instructions.

The sweep after a stop reads raw addresses (`SnapshotPoller.sweep`, no
stamp), so the controller stamps every reading of the stop with one floor
of the machine's clock — `TraceReader.newest_ts()`, the last record any ring
holds, or `SnapshotPoller.newest_stamp()` without a ring — rather than the
stale stamp of the last polled copy, which would date a fresher value by an
older publish.

Measured limit: the stub advertises 263 registers with no `ICH_*`/`ICC_*`,
so interrupt/list-register truth remains an S-layer concern.

### The event catalogue (T and H layers)

`events.py` is one list with two consumers, because a stop point and a trace
hook are one fact about the firmware: "here is a moment worth naming". An
entry names the symbol a breakpoint lands on, the `code` the firmware writes a
record under, what the record's three words hold (`fields`, with `x|y` where
one word carries two values), which of them are addresses (`hex`), which
word ends the stretch a record covers (`span`), which one a run's totals are
broken down by (`group`, one value and never a pair), the ABI define family
that names a coded one (`names`), the table that names one only the image can
(`image`: a timer's address, an exception class), and the value a field holds
when it holds nothing (`empty`). An entry with no symbol is a record kind and not a stop —
the two that have none say so by omission rather than by a second table.

**Adding a record kind is that one entry.** `decode()` is derived from the
spellings rather than branching per event, so nothing downstream has to learn
a layout: the picker offers it if it has a symbol, the strip gives it a lane
(a band, if it has a span), a picked mark says its fields, and a run's seal
counts it — broken down by `group` where it has one. Only one irregular word
is left as a branch, mmio's flags.

### UI drawers

`panels.mjs` derives the drawers from the topic names the topology publishes —
the prefix of `subsystem.thing` is the drawer — so a new observation needs no
entry here. `OVERRIDES` holds the seven drawers that draw for themselves, each
naming what it draws and what it reads:

```js
{
  id: "sched",
  title: "Scheduler",
  draws: ["sched.cpu", "sched.slots", "sched.run", "sched.affinity", "sched.slice"],
  reads: ["vgic.resident"],        // another drawer's topic, joined in here
  render(body) { /* build DOM from at(topic) cursors */ },
}
```

Rules the tests enforce and the design assumes:

- **One answer for an array's rows** — which entries the run has, and what each
  is called, is `world.entriesOf()`'s to say, for a drawer's own table and the
  generic one alike. It has a name for every domain an array is indexed by.
- **Latest-value re-render** — every view draws from `readings.mjs`, which
  holds the newest value of each topic, what moved in it and the counter's
  rate, so frame order and rate never matter. Never accumulate frames, and
  keep no second copy. The session alone writes it, and only then tells the
  views: `arrived(topic)` is new evidence and lights a path, `redraw(topics)`
  is the same reading drawn again (a cursor moved, the rate arrived, the
  present an instant is read against moved on).
- **One world** — what the topology says (guests, board, manifest,
  vocabularies) is held by `world.mjs` alone, by the same rule: the session
  writes it, then tells each view which parts changed with `reshape(parts)`.
  Whether a part changed is asked there once; a view compares only the list
  it drew, where drawing it anew would drop what the reader chose.
- **Thin client** — subsystem vocabulary (badges, and the layer each badge, path
  and moment belongs to) arrives in the topo snapshot;
  UI modules must not hard-code taxonomy strings, which `web/eslint.config.mjs`
  refuses by reading the badge list from `taxonomy.py` itself.
- **`draws` and `reads` are both interest.** Whatever an override does not
  draw follows it as a generic table of the shape the bridge sent, and a topic
  it reads from another drawer has to be declared or the drawer sits still on
  the frame that moved it. A topic may feed several drawers (the interest map
  is `topic → Set`; `vgic.resident` feeds Scheduler and **vgic**).
- **Open drawers are a set, not a selection.** The strip is `role="group"` of
  `aria-pressed` toggles — a `tablist` would promise single selection that
  the drawer does not honour. A frame marks only the *visible* drawers its
  topic feeds (`dirty` is a `Set`), and `settle()` redraws exactly those
  once per flush window, so cost tracks what changed, not what is open.
- **A renderer reads a cursor, never a bare value.** The cursor carries what
  moved since the previous stop and how a counter field reads as a time; a
  cell built without one is a fault this file reports rather than a table that
  quietly loses its provenance.
- Display rules are shared by every table: a flag reads as `●`/`·`, anything
  structured as its JSON, and absent as `—` — which is what an empty optional
  decodes to, and what a saturated sentinel has already become, on the bridge,
  by `derive.none_if_unset`.

A drawer is written here only when several topics belong in one table;
otherwise it is the topic name. The toggle wiring, header, freshness stamp,
moved count and topic routing are generic.

### Testing and contracts

| Test | Guards |
|---|---|
| `tests/workbench/ui_test.py` | the agreements no one language's tools see: markup → stylesheet → module (every referenced asset exists, every import resolves), and the vocabulary the bridge publishes against the UI that names it |
| `tests/machine/manifest_test.py` | that the image as built carries every entry, the layouts the manifest reads by hand, and the shape rules that hold with no image at all |
| `tests/machine/snapshot_test.py` | poll gating and change reporting (fake provider), `ElfRamProvider` against seeded RAM, short-backend rejection |
| `tests/machine/trace_test.py` | the reader against a region the test writes: geometry it refuses, every record between cursor and head, and one synthetic record per catalogued kind held to its decoded output |
| `tests/machine/completeness_test.py`, `tests/workbench/completeness_test.py` | whether a run's totals are all of it, and the seal that says so |
| `tests/machine/halt_test.py` | `GdbClient` against a scripted fake stub (target.xml regnum sequencing) |
| `tests/workbench/session_test.py` | session lifecycle, surfaces attachment, verify streaming, uplink rejection paths |
| `tests/workbench/recording_test.py` | a recording holds what was broadcast — same envelopes, same order, same records |
| `tests/automation/contract_test.py` | public CLI leaves (`workbench serve`, `inspect symbols`, …), `attach_workbench` leaves the board model frozen |
| `tests/automation/platform_test.py` | the package's own layering — which module may import what, and the facts that have a single owner |
| `web/test/*.test.mjs` | what a UI module *does*, against a small DOM: the launch button's two meanings, drawers projected from the manifest, a cell that refuses to lose its provenance, the cursor's walk over the strip, reconnect; and what the shipped page does as a whole, down to a snapshot being drawn without one layout read |
| `web/live/*.mjs` | that the page reads what the bridge sends: the shipped page, in Node, on a live bridge and then on the recording of that run. A step that never shows fails it, and so does a field the page read that no frame held |
| `web/eslint.config.mjs` | what a UI module may *say*: no taxonomy string, no hard-coded address or rate |

Run the Python suites with `./nova test`; the same ones run in the CI
`host` lane. The UI's own module tests and its lint run in the `static`
lane, beside the `manifest` step that resolves every observation against
the freshly built image. `./nova workbench check` runs the last of these
against QEMU in a few seconds, and closes the `runtime` lane. It sees a field
only when the run gives the page a reason to read it, so one that stands for a
state the demo never reaches is still a unit test's to hold.

Third-party imports are ruff's half of the same boundary: `websockets`,
`elftools`, `asyncio`, `pexpect`, `subprocess`, `argparse` and `typer` each
name an owning module in `ruff.toml`, and the owner carries the waiver on the
import itself.

### Design notes worth knowing

- **Executor fast-path**: awaiting an already-completed `run_in_executor`
  future does not yield to the event loop, so callbacks a worker queued with
  `call_soon_threadsafe` can be overtaken. The verify path yields once
  (`await asyncio.sleep(0)`) after the worker returns; keep this in mind for
  any new executor + marshalling pattern.
- **Joining costs the others nothing**: the frame a connection opens with takes
  no `seq`, so no other client sees a hole where it went.
- **A batch's layout visits every live box in a scroller**, dirty or not, so
  what a log costs follows how much of it is in the DOM rather than how much
  of it changed. The console and event logs hold their rows in groups of a
  hundred (`stream_log.mjs`): a group out of view is skipped whole and
  declares the height of the rows it still shows, and one showing none hides
  itself — a replay cursor moved into the past would otherwise leave every
  future group's estimate standing as empty space. Nothing on a draw path
  may read layout (the page test delivers a snapshot of everything and counts
  the reads); the log's own scroll pin measures in the animation frame, where
  the layout happens anyway.
- **A log finds its bottom again whenever a height changes**, not only when
  rows arrive: a taller panel, rows a filter hides, or a group taking its
  rendered height all make the browser move the position. A `ResizeObserver`
  on the box and on each group hears of it in the frame that lays it out,
  before the scroll it causes is reported, so that move is not taken for the
  reader scrolling away.
- The served UI lives in `web/workbench/`; the design mock it came from
  (`web_sim/novavisor-sim.html`) is local-only and never tracked, so
  `tokens.css` is the authoritative palette.
