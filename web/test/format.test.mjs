/* A verification step names its own kind, so a build that does not know
   a kind still prints something a reader can act on. And the one place
   counter ticks become a duration: four callers draw one, and four
   divisions would be four chances to use the wrong clock. */

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import {
  blend,
  budgetWords,
  describeStep,
  bytes,
  enumName,
  elapsed,
  placed,
  signed,
  micros,
  sealedFields,
  wear,
} from "../workbench/js/format.mjs";
import { element, installDom } from "./dom.mjs";

describe("wear", () => {
  it("shows one guest at a time, and none", () => {
    installDom();
    const node = element("div");
    const worn = () => ["v0", "v1", "v2", "v3"].filter((name) => node.classList.contains(name));
    wear(node, 0);
    wear(node, 6);
    assert.deepEqual(worn(), ["v2"]);
    wear(node, null);
    assert.deepEqual(worn(), []);
  });
});

describe("blend", () => {
  it("goes from one colour to the other, two digits a part", () => {
    assert.equal(blend("#0a0b0c", "#ffffff", 0), "#0a0b0c");
    assert.equal(blend("#0a0b0c", "#ffffff", 1), "#ffffff");
    assert.equal(blend("#000000", "#ff1002", 0.5), "#800801");
  });
});

describe("describeStep", () => {
  it("reads a console step as its pattern", () => {
    assert.equal(
      describeStep({ kind: "pattern", subject: "demo_exit code=0" }),
      "/demo_exit code=0/",
    );
  });

  it("names a kind it has no phrasing for", () => {
    assert.equal(
      describeStep({ kind: "observe", subject: "smmu.stream" }),
      "observe smmu.stream",
    );
  });

  it("never renders blank", () => {
    assert.equal(describeStep({}), "?");
    assert.equal(describeStep(), "?");
  });

  it("says how long the step waited, which names the slow one", () => {
    assert.equal(
      describeStep({ kind: "pattern", subject: "demo_exit code=0", elapsed: 4.25 }),
      "/demo_exit code=0/ · 4.3s",
    );
  });

  it("says nothing about a wait a recording never carried", () => {
    /* A file written before the bridge timed steps has no elapsed on
       its verify frames, and a replay of one must not read as 0.0s. */
    assert.equal(describeStep({ kind: "pattern", subject: "booted" }), "/booted/");
  });
});

describe("micros", () => {
  it("turns counter ticks into microseconds at the firmware's rate", () => {
    assert.equal(micros(62_500, 62_500_000), 1000);
    assert.equal(micros(1, 1_000_000), 1);
  });

  it("refuses to guess before the rate is known", () => {
    /* Ticks drawn as a duration would be wrong by whatever the clock
       turns out to be, which is a factor of 25 on this board. */
    assert.equal(micros(62_500, 0), null);
    assert.equal(micros(62_500, undefined), null);
  });

  it("keeps a direction, so a caller can say which way", () => {
    assert.equal(micros(-62_500, 62_500_000), -1000);
  });
});

describe("elapsed", () => {
  it("reads microseconds below a millisecond, milliseconds above and seconds past a thousand of those", () => {
    assert.equal(elapsed(812), "812us");
    assert.equal(elapsed(1400), "1.4ms");
    assert.equal(elapsed(999_949), "999.9ms");
    assert.equal(elapsed(999_950), "1.0s");
  });

  it("is unsigned: the direction belongs to whoever shows it", () => {
    assert.equal(elapsed(-1400), "1.4ms");
    assert.equal(elapsed(3_200_000), "3.2s");
  });
});

describe("placed and signed", () => {
  it("say an instant is gone or to come, and against a picked one only how far", () => {
    assert.deepEqual([-1400, 0, 812].map(placed), ["1.4ms 전", "0us 전", "812us 뒤"]);
    assert.deepEqual([-1400, 812].map(signed), ["-1.4ms", "+812us"]);
  });
});

describe("bytes", () => {
  it("takes the largest unit that loses nothing, from a number or the bridge's hex", () => {
    assert.deepEqual([0, 512, 0x800000, "0x800000", 0x1ff000, 3 * 2 ** 29].map(bytes),
      ["0 B", "512 B", "8 MiB", "8 MiB", "2044 KiB", "1536 MiB"]);
  });
});

describe("enumName", () => {
  it("reads a value as the image names it", () => {
    assert.equal(enumName({ esr_ec: { 22: "HvcAa64" } }, "esr_ec", 22), "HvcAa64");
  });

  it("names nothing for a class the build did not describe", () => {
    assert.equal(enumName({}, "esr_ec", 22), "");
    assert.equal(enumName(undefined, "esr_ec", 22), "");
  });
});

/* One sealed run, as the bridge states it: a trap row broken down by its
   EC, a late timer row broken down by the timer, and a lifecycle span
   whose quantile is the only thing on screen that says how long a reset
   took. The catalogue and both vocabularies are the topology's. */
const STOPS = [
  { code: 1, id: "trap" },
  { code: 18, id: "timer.late" },
  { code: 20, id: "vm.lifecycle" },
  { code: 23, id: "vcpu.wait" },
];
const TAXONOMY = { esr_ec: { 22: "HvcAa64" } };
const TIMERS = { "0x1": "nova::vm_power::g_quiesce_timer[0]" };
const SEALED = {
  run_id: 2,
  freq_hz: 62_500_000,
  complete: true,
  lost: 0,
  tail_drained: true,
  producer_dead: true,
  absent: false,
  events: { "1:22": 314, "18:1": 2, "20:0": 1, "23:4": 6 },
  latency: { "18:1": 62_500, "20:0": 1_250_000 },
};

/* The stall W1 measured: 664 ms of which the bridge's own drain was
   99.3%. The two terms that settle it ride in every budget. */
const BUDGET = {
  capacity: 4096,
  peak_rate: 12_000,
  worst_gap_ms: 664.0,
  worst_cpu_ms: 659.4,
  worst_gc_ms: 1.2,
  horizon_ms: 341.3,
  overrun: true,
  gaps: { 50: 3, 200: 1, 1000: 1 },
};

const msTerms = (title) => [...title.matchAll(/([\d.]+)ms/gu)].map((hit) => Number(hit[1]));

describe("budgetWords", () => {
  it("names the term the worst stall mostly was", () => {
    assert.equal(
      budgetWords(BUDGET).text,
      "링 0.3초 @ 12k/s · 최악 정체 664ms (1/5) · 자기 CPU 99%",
    );
  });

  it("does not claim self CPU for a stall that was the host's", () => {
    const host = { ...BUDGET, worst_gap_ms: 57.0, worst_cpu_ms: 2.1, worst_gc_ms: 0.0 };
    const { text } = budgetWords(host);
    assert.match(text, /최악 정체 57ms \(1\/5\) · 미실행 96%$/u);
    assert.doesNotMatch(text, /자기 CPU/u);
  });

  it("reads as a ring depth alone before anything has been measured", () => {
    const fresh = { capacity: 4096, peak_rate: 0, worst_gap_ms: 0, gaps: {} };
    assert.deepEqual(budgetWords(fresh), { text: "링 4096건", title: "" });
  });

  it("decides once whether there is a stall, for the line and the tooltip", () => {
    /* The first looks of a run: a stall measured before a rate has been.
       One gate decides it for both the line and the tooltip, so the two
       cannot disagree on one budget. */
    const early = { capacity: 4096, peak_rate: 0, worst_gap_ms: 12.0, worst_cpu_ms: 1.0, gaps: { 50: 1 } };
    const words = budgetWords(early);
    assert.equal(words.text, "링 4096건 · 최악 정체 12ms (1/1) · 미실행 92%");
    assert.deepEqual(msTerms(words.title), [1, 0, 11]);
  });

  it("breaks the gap into three terms that add back up to it", () => {
    const terms = msTerms(budgetWords(BUDGET).title);
    assert.deepEqual(terms, [659.4, 1.2, 3.4]);
    assert.equal(terms.reduce((sum, ms) => sum + ms, 0), BUDGET.worst_gap_ms);
  });

  it("shows no negative remainder when the three round apart", () => {
    const tight = { ...BUDGET, worst_gap_ms: 5.0, worst_cpu_ms: 4.9, worst_gc_ms: 0.2 };
    assert.deepEqual(msTerms(budgetWords(tight).title), [4.9, 0.2, 0]);
  });

  it("says self CPU is the whole process", () => {
    assert.match(budgetWords(BUDGET).title, /자기 CPU는 드레인 루프가 아닌 프로세스 전체/u);
  });
});

describe("sealedFields", () => {
  it("names each counted key by the catalogue and its own vocabulary", () => {
    assert.deepEqual(sealedFields(SEALED, STOPS, TAXONOMY, TIMERS), {
      트레이스: "완전",
      "trap HvcAa64": 314,
      "timer.late nova::vm_power::g_quiesce_timer[0]": 2,
      "vm.lifecycle vm0": 1,
      "vcpu.wait s4": 6,
      "timer.late nova::vm_power::g_quiesce_timer[0] p99.9": "1.0ms",
      "vm.lifecycle vm0 p99.9": "20.0ms",
    });
  });

  it("says what an incomplete run lost, and why it is incomplete", () => {
    const fields = sealedFields(
      { ...SEALED, complete: false, lost: 7, tail_drained: false, events: {}, latency: {} },
      STOPS,
      TAXONOMY,
      TIMERS,
    );
    assert.deepEqual(fields, { 트레이스: "불완전", 유실: "7건", 꼬리: "미회수" });
  });

  it("keeps a quantile in ticks until the clock is known", () => {
    const fields = sealedFields({ ...SEALED, freq_hz: 0, events: {} }, STOPS, TAXONOMY, TIMERS);
    assert.equal(fields["vm.lifecycle vm0 p99.9"], "1250000틱");
  });

  it("keeps a key it has no catalogue or vocabulary for", () => {
    const fields = sealedFields(
      { ...SEALED, events: { "9:27": 4, "99:0": 1 }, latency: {} },
      STOPS,
      TAXONOMY,
      TIMERS,
    );
    assert.deepEqual(fields, { 트레이스: "완전", "code 9 27": 4, "code 99": 1 });
  });
});
