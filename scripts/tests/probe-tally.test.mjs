import { test } from "node:test";
import assert from "node:assert/strict";
import { parsePublishLines, stateFor, transitions, pair, stats, judgeTakes, judge, parseArgs } from "../probe-tally.mjs";

const L = (rev, at, program, preview, extra = "") =>
  `[2026-12-13T08:22:50Z] [pid=1 role=app] tally: fact received rev=${rev} at=${at.toFixed(3)} previewRev=${rev} via=fact status=live ` +
  `program=${program} preview=${preview} known=1685,2201 publishAt=${(at + 0.05).toFixed(3)}${extra}`;

test("parses only the publish lines, empty lists as -, and the core stamps or their absence", () => {
  const lines = parsePublishLines([
    L(3, 1000, "1685", "2201", " coreStagedAt=995.000 programDeliveredAt=990.000"),
    "[2026-12-13T08:22:51Z] [pid=1 role=app] tally: status sending",
    L(4, 2000, "1685", "-", " coreStagedAt=- programDeliveredAt=-"),
    L(5, 3000, "2201", "1685"), // an older shell: no stamps at all
  ].join("\n"));
  assert.equal(lines.length, 3);
  assert.equal(lines[0].coreStagedAt, 995);
  assert.equal(lines[0].programDeliveredAt, 990);
  assert.deepEqual([lines[1].preview, lines[1].coreStagedAt, lines[1].programDeliveredAt], [[], null, null]);
  assert.equal(lines[2].coreStagedAt, null);
  assert.equal(stateFor(lines[1], "2201"), "clear");
  assert.equal(stateFor(lines[0], "2201"), "preview");
  assert.equal(stateFor(lines[0], "999"), "not-found");
});

test("pairs each socket change with the latest matching log change; core span starts at the delivered cut for red", () => {
  const lines = parsePublishLines([
    L(1, 1000, "1685", "2201", " coreStagedAt=998.000 programDeliveredAt=-"),
    L(2, 2000, "1685", "-", " coreStagedAt=1998.000 programDeliveredAt=-"),
    L(3, 2080, "2201", "1685", " coreStagedAt=2078.000 programDeliveredAt=2070.000"),
  ].join("\n"));
  const msgs = { "2201": [{ t: 1010, state: "preview" }, { t: 2010, state: "preview" }, { t: 2090, state: "program" }, { t: 9000, state: "stale" }] };
  assert.equal(transitions(msgs["2201"]).length, 3);
  const { pairs, unmatched } = pair(lines, msgs);
  assert.deepEqual(unmatched, []);
  assert.deepEqual(pairs.map((p) => [p.state, p.factToPushMs, p.coreToPushMs, p.coreStart, p.coalescedBefore]),
    [["preview", 10, 12, "staged", 0], ["program", 10, 20, "delivered", 1]]);
});

test("transitions before the run's first publish line are the Worker's earlier state, not unmatched", () => {
  const lines = parsePublishLines(L(1, 1000, "1685", "2201", " coreStagedAt=999.000 programDeliveredAt=-"));
  const { unmatched } = pair(lines, { "1685": [{ t: 10, state: "off" }, { t: 1005, state: "program" }] }, 1000);
  assert.deepEqual(unmatched, []);
});

test("nearest-rank percentiles", () => {
  const s = stats([5, 1, 4, 2, 3, 10, 9, 8, 7, 6, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20]);
  assert.deepEqual([s.n, s.p50, s.p95, s.max, s.min], [20, 10, 19, 20, 1]);
});

const take = (n, press, program, preview, extra = {}) => ({ step: "take", n, kind: "plain", press, expected: { program, preview }, settled: true, ...extra });

test("a Take passes only with [] or [new colour] per PIN; preview -> clear -> program fails", () => {
  const takes = [take(1, 1000, [2201], [1685])];
  const good = judgeTakes(takes, {
    "1685": [{ t: 500, state: "program" }, { t: 1100, state: "preview" }],
    "2201": [{ t: 500, state: "preview" }, { t: 1110, state: "program" }],
  });
  assert.equal(good[0].pass, true);
  const flash = judgeTakes(takes, {
    "1685": [{ t: 500, state: "program" }, { t: 1100, state: "preview" }],
    "2201": [{ t: 500, state: "preview" }, { t: 1050, state: "clear" }, { t: 1130, state: "program" }],
  });
  assert.equal(flash[0].pass, false);
  assert.deepEqual(flash[0].pins["2201"].seq, ["clear", "program"]);
  const unsettled = judgeTakes([take(1, 1000, [2201], [1685], { settled: false })], { "1685": [], "2201": [] });
  assert.equal(unsettled[0].pass, false);
});

function healthyRun() {
  const log = [
    L(1, 1000, "1685", "2201", " coreStagedAt=998.000 programDeliveredAt=-"),
    L(2, 2000, "2201", "1685", " coreStagedAt=1998.000 programDeliveredAt=1990.000"),
  ].join("\n");
  const ws = [
    { pin: "1685", t: 1010, state: "program" }, { pin: "2201", t: 1010, state: "preview" },
    { pin: "1685", t: 2010, state: "preview" }, { pin: "2201", t: 2010, state: "program" },
  ];
  const drive = [take(1, 1500, [1685], [2201], { settled: true }), take(2, 1995, [2201], [1685])];
  drive[0].press = 900; // the first Take opens the window before the first change
  return { log, ws, drive };
}

test("judge passes a healthy run and fails each listed problem loudly", () => {
  const { log, ws, drive } = healthyRun();
  const ok = judge({ launchLogText: log, ws, drive, pins: ["1685", "2201"] });
  assert.deepEqual(ok.failures, []);
  assert.equal(ok.latency.deliveredToPush.n, 1);

  assert.match(judge({ launchLogText: null, ws, drive, pins: ["1685", "2201"] }).failures[0], /launch log missing/);
  assert.ok(judge({ launchLogText: "nothing here", ws, drive, pins: ["1685", "2201"] }).failures.some((f) => /zero socket transitions/.test(f)));

  const flash = [...ws.slice(0, 3), { pin: "2201", t: 2003, state: "clear" }, ws[3]];
  assert.ok(judge({ launchLogText: log, ws: flash, drive, pins: ["1685", "2201"] }).failures.some((f) => /PIN 2201: preview -> clear -> program/.test(f)));

  const slow = ws.map((m) => (m.t === 2010 ? { ...m, t: 2400 } : m));
  assert.ok(judge({ launchLogText: log, ws: slow, drive, pins: ["1685", "2201"] }).failures.some((f) => /core-to-push p95 .* above 250/.test(f)));

  const stray = [...ws, { pin: "1685", t: 3000, state: "clear" }];
  assert.ok(judge({ launchLogText: log, ws: stray, drive, pins: ["1685", "2201"] }).failures.some((f) => /unmatched socket transition/.test(f)));
  assert.deepEqual(judge({ launchLogText: log, ws: stray, drive, pins: ["1685", "2201"], maxUnmatched: 1 }).failures.filter((f) => /unmatched/.test(f)), []);

  const noStamps = log.replace(/ coreStagedAt=\S+ programDeliveredAt=\S+/g, "");
  const unverified = judge({ launchLogText: noStamps, ws, drive, pins: ["1685", "2201"] });
  assert.ok(unverified.failures.some((f) => /unverified/.test(f)));
  assert.deepEqual(judge({ launchLogText: noStamps, ws, drive, pins: ["1685", "2201"], allowUnverified: true }).failures, []);
});

test("judge checks the kills: no-core first after a core kill, stale within 5 s of an app kill", () => {
  const { log, ws, drive } = healthyRun();
  const killLog = log + "\n" + "[x] [pid=1 role=app] tally: fact received rev=2 at=5100.000 previewRev=2 via=none status=no-core program=- preview=- known=- publishAt=5100.000 coreStagedAt=- programDeliveredAt=-";
  const k = [...drive, { step: "core-killed", tKill: 5000 }, { step: "app-killed", tKill: 8000 }];
  const sockets = [...ws, { pin: "1685", t: 5110, state: "no-core" }, { pin: "2201", t: 5110, state: "no-core" },
    { pin: "1685", t: 12000, state: "stale" }, { pin: "2201", t: 12000, state: "stale" }];
  assert.deepEqual(judge({ launchLogText: killLog, ws: sockets, drive: k, pins: ["1685", "2201"], kills: true }).failures, []);
  const late = sockets.map((m) => (m.state === "stale" ? { ...m, t: 13500 } : m));
  assert.ok(judge({ launchLogText: killLog, ws: late, drive: k, pins: ["1685", "2201"], kills: true }).failures.some((f) => /stale 5500 ms/.test(f)));
  const liveFirst = killLog.replace("via=none status=no-core program=-", "via=fact status=live program=1685");
  assert.ok(judge({ launchLogText: liveFirst, ws: sockets, drive: k, pins: ["1685", "2201"], kills: true }).failures.some((f) => /not no-core/.test(f)));
});

test("--drive needs the app pid and the clip", () => {
  assert.throws(() => parseArgs(["--out", "x", "--pins", "1,2", "--drive"]), /--app-pid/);
  assert.equal(parseArgs(["--out", "x", "--pins", "1,2", "--drive", "--app-pid", "5", "--media", "media:a"]).appPid, 5);
});
