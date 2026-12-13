#!/usr/bin/env node
// probe-tally.mjs: end-to-end panelist tally probe and judge (#1426 Task 8). LOCAL ONLY.
//
// Runs the tally Worker under `wrangler dev --local` (never deploy, login or secret put), opens one WebSocket watcher per
// PIN on /<show>/api/watch and stamps every message with process.hrtime (QueryPerformanceCounter on Windows, the same clock
// as .NET Stopwatch and the core's steady_clock). With --drive it also drives the running app over the control API
// (127.0.0.1:8011 only): synthetic join, inputs, tally on, 40 Takes (clip, Tiles and plain), and with --kills a core kill and
// an app kill. When it stops it parses the app's launch.log lines (one per published change, PanelistTallyService)
//   tally: fact received rev=N at=<QPC ms> ... publishAt=<QPC ms> coreStagedAt=<QPC ms|-> programDeliveredAt=<QPC ms|->
// pairs every socket colour change with the line that caused it, judges every Take, and EXITS NON-ZERO on any failure.
//
// Latency spans (spec 250 ms p95 target = the real Program cut reaching the delivered Program frame to the push):
//   core-to-push   socket arrival - programDeliveredAt (a change to red) or coreStagedAt (any other change): the spec span
//                  from the core's side; "unverified" (a failure unless --allow-unverified) when the core sends no stamps
//   fact-to-push   socket arrival - at (the shell received the change): the shell + network part only
//
// Checks (each failure is listed and makes the exit code 1):
//   launch log present with publish lines; at least one paired transition; unmatched socket transitions after this run's
//   first publish line at most --max-unmatched (default 0; transitions before it are the Worker's state from an earlier run,
//   and stale/offline are the Worker's own timing); core-to-push p95 at most 250 ms; and with --drive: every Take settled,
//   every PIN's colours between one Take press and the next are exactly [] or [the new colour] (so preview -> clear ->
//   program fails); with --kills: the first publish after the core kill is no-core and both pages show no-core, and both
//   pages show stale within 5 s of the app kill.
//
// The app is launched separately on an isolated profile (docs/reference/panelist-tally.md "Local end-to-end QA").
// Usage (repo root):
//   node scripts/probe-tally.mjs --show e2e --pins 1685,2201 --launch-log <app data>\launch.log --out <folder>
//        [--drive --app-pid <pid> --media <media:id> [--clips <media:id>,...] [--tiles-scene <id>] [--kills]]
//        [--stop-file <path>] [--seconds N] [--port 8787] [--attach] [--max-unmatched N] [--allow-unverified]
//   node scripts/probe-tally.mjs --analyze --out <folder> --launch-log <path> --pins 1685,2201
// Writes <out>/ws.ndjson, <out>/drive.ndjson (with --drive), <out>/verdict.json; prints the summary and PASS/FAIL.

import { spawn, execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const WRANGLER = "wrangler@4.172.1"; // the version Task 2 pinned (services/tally README, progress ledger)
const CONTROL = "http://127.0.0.1:8011";
const TARGET_P95_MS = 250;
const STALE_WITHIN_MS = 5000;
const here = path.dirname(fileURLToPath(import.meta.url));
const workerDir = path.resolve(here, "..", "services", "tally");

export function qpcMs() {
  return Number(process.hrtime.bigint()) / 1e6;
}

export function parseArgs(argv) {
  const a = { port: 8787, seconds: 0, attach: false, analyze: false, drive: false, kills: false, maxUnmatched: 0,
    allowUnverified: false, clips: [], tilesScene: "custom-7a11e2e0" };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    const v = () => argv[++i];
    if (k === "--show") a.show = v();
    else if (k === "--pins") a.pins = v().split(",").map((p) => p.trim()).filter(Boolean);
    else if (k === "--launch-log") a.launchLog = v();
    else if (k === "--out") a.out = v();
    else if (k === "--stop-file") a.stopFile = v();
    else if (k === "--seconds") a.seconds = Number(v());
    else if (k === "--port") a.port = Number(v());
    else if (k === "--attach") a.attach = true;
    else if (k === "--analyze") a.analyze = true;
    else if (k === "--drive") a.drive = true;
    else if (k === "--kills") a.kills = true;
    else if (k === "--app-pid") a.appPid = Number(v());
    else if (k === "--media") a.media = v();
    else if (k === "--clips") a.clips = v().split(",").map((c) => c.trim()).filter(Boolean);
    else if (k === "--tiles-scene") a.tilesScene = v();
    else if (k === "--max-unmatched") a.maxUnmatched = Number(v());
    else if (k === "--allow-unverified") a.allowUnverified = true;
    else throw new Error(`unknown argument ${k}`);
  }
  if (!a.out || !a.pins?.length) throw new Error("--out and --pins are required");
  if (a.drive && (!a.appPid || !a.media)) throw new Error("--drive needs --app-pid and --media");
  if (a.drive && a.pins.length !== 2) throw new Error("--drive expects exactly two PINs (Program guest, Preview guest)");
  return a;
}

// ---- launch.log ------------------------------------------------------------------------------------------------

const LINE = /tally: fact received rev=(\d+) at=([0-9.]+) previewRev=(\d+) via=(\S+) status=(\S+) program=(\S+) preview=(\S+)(?: known=(\S+))?(?: publishAt=([0-9.]+))?(?: coreStagedAt=(\S+))?(?: programDeliveredAt=(\S+))?/;

export function parsePublishLines(text) {
  const out = [];
  const stamp = (s) => (s === undefined || s === "-" ? null : Number(s));
  for (const raw of text.split(/\r?\n/)) {
    const m = LINE.exec(raw);
    if (!m) continue;
    const pins = (s) => (s === "-" || s === undefined ? [] : s.split(",").map(Number));
    out.push({
      rev: Number(m[1]), at: Number(m[2]), previewRev: Number(m[3]), via: m[4], status: m[5],
      program: pins(m[6]), preview: pins(m[7]), known: pins(m[8]), publishAt: m[9] ? Number(m[9]) : null,
      coreStagedAt: stamp(m[10]), programDeliveredAt: stamp(m[11]),
    });
  }
  return out;
}

/** The page state one published change means for a PIN (Worker lib/tallyState.mjs rules, minus staleness). */
export function stateFor(line, pin) {
  const p = Number(pin);
  if (line.status !== "live") return line.status; // no-core | no-meeting | off
  if (line.program.includes(p)) return "program";
  if (line.preview.includes(p)) return "preview";
  if (line.known.includes(p)) return "clear";
  return "not-found";
}

/** Collapses repeated messages (the 2 s heartbeat) into the state transitions the page shows. */
export function transitions(messages) {
  const out = [];
  for (const m of messages) if (!out.length || out[out.length - 1].state !== m.state) out.push(m);
  return out;
}

function percentile(sorted, q) {
  if (!sorted.length) return null;
  const i = Math.min(sorted.length - 1, Math.max(0, Math.ceil(q * sorted.length) - 1)); // nearest rank
  return sorted[i];
}

export function stats(values) {
  const s = [...values].sort((a, b) => a - b);
  return { n: s.length, p50: percentile(s, 0.5), p95: percentile(s, 0.95), max: s.length ? s[s.length - 1] : null,
    min: s.length ? s[0] : null };
}

const WORKER_TIMING = new Set(["stale", "offline", "no-show"]);

/**
 * Pairs each socket transition for a PIN with the publish line that caused it: the latest log transition (a line whose
 * state for that PIN differs from the line before) at or before the arrival, after the previously paired one. A log
 * transition the socket never showed (latest wins in the publisher) is counted as coalesced. Socket transitions before
 * `sinceQpcMs` (the run's first publish line) are the Worker's state from before this run and are not judged.
 */
export function pair(lines, messagesByPin, sinceQpcMs = -Infinity) {
  const pairs = [];
  const unmatched = [];
  for (const [pin, msgs] of Object.entries(messagesByPin)) {
    const socket = transitions(msgs).filter((m) => !WORKER_TIMING.has(m.state) && m.t >= sinceQpcMs);
    let cursor = 0;
    let prev = null;
    const logTransitions = [];
    for (const [i, l] of lines.entries()) {
      const s = stateFor(l, pin);
      if (s !== prev) logTransitions.push({ index: i, state: s, line: l });
      prev = s;
    }
    for (const m of socket) {
      let found = -1;
      for (let j = cursor; j < logTransitions.length; j++) {
        if (logTransitions[j].line.at > m.t) break;
        if (logTransitions[j].state === m.state) found = j;
      }
      if (found < 0) { unmatched.push({ pin, state: m.state, t: m.t }); continue; }
      const l = logTransitions[found].line;
      const coreStart = m.state === "program" && l.programDeliveredAt != null ? l.programDeliveredAt : l.coreStagedAt;
      pairs.push({ pin, state: m.state, via: l.via, rev: l.rev, factAt: l.at, publishAt: l.publishAt, arrivedAt: m.t,
        factToPushMs: +(m.t - l.at).toFixed(3),
        coreToPushMs: coreStart != null ? +(m.t - coreStart).toFixed(3) : null,
        coreStart: coreStart == null ? null : m.state === "program" && l.programDeliveredAt != null ? "delivered" : "staged",
        coalescedBefore: found - cursor });
      cursor = found + 1;
    }
  }
  pairs.sort((a, b) => a.arrivedAt - b.arrivedAt);
  return { pairs, unmatched };
}

/** Each Take's window (press to the next press): every PIN's socket colours must be exactly [] or [its new colour]. */
export function judgeTakes(takes, messagesByPin, endQpcMs = Infinity) {
  const tr = Object.fromEntries(Object.entries(messagesByPin).map(([p, m]) => [p, transitions(m).filter((x) => x.state !== "no-show")]));
  const stateAt = (pin, t) => { let s = null; for (const m of tr[pin]) { if (m.t <= t) s = m.state; else break; } return s; };
  const want = (e, pin) => e.program.includes(Number(pin)) ? "program" : e.preview.includes(Number(pin)) ? "preview" : "clear";
  return takes.map((t, i) => {
    const from = t.press, to = takes[i + 1]?.press ?? endQpcMs;
    const pins = {};
    let pass = t.settled !== false;
    for (const pin of Object.keys(tr)) {
      const start = stateAt(pin, from);
      const seq = tr[pin].filter((m) => m.t > from && m.t < to).map((m) => m.state);
      const w = want(t.expected, pin);
      const expected = start === w ? [] : [w];
      const ok = JSON.stringify(seq) === JSON.stringify(expected);
      if (!ok) pass = false;
      pins[pin] = { start, seq, expected, ok };
    }
    return { n: t.n, kind: t.kind, hold: t.hold?.status ?? null, settled: t.settled !== false, pass, pins };
  });
}

/** All checks; returns { failures, unverified, ... }. Pure: the unit tests drive it with synthetic inputs. */
export function judge({ launchLogText, ws, drive = [], pins, maxUnmatched = 0, allowUnverified = false, kills = false }) {
  const failures = [];
  const unverified = [];
  if (launchLogText == null) {
    return { failures: ["launch log missing or unreadable"], unverified, pairs: [], unmatched: [], takes: [] };
  }
  const lines = parsePublishLines(launchLogText);
  if (!lines.length) failures.push("no `tally: fact received` publish lines in the launch log");
  const since = lines.length ? Math.min(...lines.map((l) => l.at)) : -Infinity;
  const byPin = Object.fromEntries(pins.map((p) => [p, ws.filter((m) => m.pin === p && m.state)]));
  const { pairs, unmatched } = pair(lines, byPin, since);
  if (!pairs.length) failures.push("zero socket transitions could be paired with a publish line");
  if (unmatched.length > maxUnmatched) {
    failures.push(`${unmatched.length} unmatched socket transition(s) (tolerance ${maxUnmatched}): ` +
      unmatched.slice(0, 5).map((u) => `${u.pin} ${u.state}`).join(", "));
  }
  const takeRows = drive.filter((d) => d.step === "take");
  const coreKill = drive.find((d) => d.step === "core-killed");
  const appKill = drive.find((d) => d.step === "app-killed");
  const end = coreKill?.tKill ?? appKill?.tKill ?? Infinity;
  const first = takeRows[0]?.press ?? -Infinity;
  const window = pairs.filter((p) => p.arrivedAt >= first && p.arrivedAt < end && ["program", "preview", "clear"].includes(p.state));
  const factToPush = stats(window.map((p) => p.factToPushMs));
  const timed = window.filter((p) => p.coreToPushMs != null);
  const coreToPush = stats(timed.map((p) => p.coreToPushMs));
  const deliveredToPush = stats(timed.filter((p) => p.coreStart === "delivered").map((p) => p.coreToPushMs));
  if (!timed.length) {
    unverified.push("core-to-push (spec span): the core sent no QPC stamps");
    if (!allowUnverified) failures.push("core-to-push latency unverified (no core stamps); pass --allow-unverified to accept");
  } else if (coreToPush.p95 > TARGET_P95_MS) {
    failures.push(`core-to-push p95 ${coreToPush.p95.toFixed(1)} ms is above ${TARGET_P95_MS} ms`);
  }
  if (factToPush.n && factToPush.p95 > TARGET_P95_MS) failures.push(`fact-to-push p95 ${factToPush.p95.toFixed(1)} ms is above ${TARGET_P95_MS} ms`);
  const takes = judgeTakes(takeRows, byPin, end);
  for (const t of takes) {
    if (!t.settled) failures.push(`Take ${t.n} (${t.kind}): the expected colours never settled`);
    for (const [pin, v] of Object.entries(t.pins)) {
      if (!v.ok) failures.push(`Take ${t.n} (${t.kind}) PIN ${pin}: ${[v.start, ...v.seq].join(" -> ")} (expected ${[v.start, ...v.expected].join(" -> ")})`);
    }
  }
  let core = null, app = null;
  if (kills) {
    if (!coreKill) failures.push("core kill was not run");
    else {
      const after = lines.filter((l) => (l.publishAt ?? l.at) > coreKill.tKill);
      const firstAfter = after[0];
      const sockets = pins.map((p) => { const f = transitions(byPin[p]).find((m) => m.t > coreKill.tKill); return { pin: p, state: f?.state ?? null, afterKillMs: f ? +(f.t - coreKill.tKill).toFixed(1) : null }; });
      core = { firstPublish: firstAfter ? { status: firstAfter.status, afterKillMs: +((firstAfter.publishAt ?? firstAfter.at) - coreKill.tKill).toFixed(1) } : null, sockets };
      if (firstAfter?.status !== "no-core") failures.push(`first publish after the core kill was ${firstAfter?.status ?? "missing"}, not no-core`);
      for (const s of sockets) if (s.state !== "no-core") failures.push(`PIN ${s.pin} showed ${s.state ?? "nothing"} after the core kill, not no-core`);
    }
    if (!appKill) failures.push("app kill was not run");
    else {
      app = pins.map((p) => { const s = transitions(byPin[p]).find((m) => m.t > appKill.tKill && m.state === "stale"); return { pin: p, staleAfterKillMs: s ? +(s.t - appKill.tKill).toFixed(0) : null }; });
      for (const s of app) {
        if (s.staleAfterKillMs == null) failures.push(`PIN ${s.pin} never showed stale after the app kill`);
        else if (s.staleAfterKillMs > STALE_WITHIN_MS) failures.push(`PIN ${s.pin} showed stale ${s.staleAfterKillMs} ms after the app kill (limit ${STALE_WITHIN_MS})`);
      }
    }
  }
  return { failures, unverified, publishLines: lines.length, pairs: pairs.length, unmatched,
    latency: { coreToPush, deliveredToPush, factToPush, timedPairs: timed.length },
    takes, takesPassed: takes.filter((t) => t.pass).length,
    coldHolds: takes.filter((t) => t.kind === "cold" && t.hold === "warming").map((t) => t.n), core, app };
}

function readNdjson(file) {
  if (!fs.existsSync(file)) return [];
  return fs.readFileSync(file, "utf8").split(/\r?\n/).filter(Boolean).map((l) => JSON.parse(l));
}

function analyze(args) {
  let launchLogText = null;
  try { launchLogText = fs.readFileSync(args.launchLog, "utf8"); } catch { /* reported as a failure */ }
  const verdict = judge({ launchLogText, ws: readNdjson(path.join(args.out, "ws.ndjson")), drive: readNdjson(path.join(args.out, "drive.ndjson")),
    pins: args.pins, maxUnmatched: args.maxUnmatched, allowUnverified: args.allowUnverified, kills: args.kills ||
      readNdjson(path.join(args.out, "drive.ndjson")).some((d) => d.step === "core-killed") });
  fs.writeFileSync(path.join(args.out, "verdict.json"), JSON.stringify(verdict, null, 2));
  const f = (s) => s.n ? `n=${s.n} p50=${s.p50.toFixed(1)} ms p95=${s.p95.toFixed(1)} ms max=${s.max.toFixed(1)} ms` : "n=0";
  console.log(`publish lines ${verdict.publishLines ?? 0}, paired ${verdict.pairs}, unmatched ${verdict.unmatched.length}`);
  if (verdict.latency) {
    console.log(`core-to-push (delivered cut or core stage -> page): ${f(verdict.latency.coreToPush)}`);
    console.log(`  of which delivered cut -> red: ${f(verdict.latency.deliveredToPush)}`);
    console.log(`fact-to-push (shell received -> page, partial span): ${f(verdict.latency.factToPush)}`);
  }
  if (verdict.takes.length) console.log(`Takes with the right colour sequence: ${verdict.takesPassed} of ${verdict.takes.length}; cold holds (warming): ${verdict.coldHolds.join(", ") || "none"}`);
  if (verdict.core) console.log(`core kill: first publish ${JSON.stringify(verdict.core.firstPublish)}; pages ${JSON.stringify(verdict.core.sockets)}`);
  if (verdict.app) console.log(`app kill: ${JSON.stringify(verdict.app)}`);
  for (const u of verdict.unverified) console.log(`UNVERIFIED: ${u}`);
  for (const x of verdict.failures) console.log(`FAIL: ${x}`);
  console.log(verdict.failures.length ? `RESULT: FAIL (${verdict.failures.length})` : "RESULT: PASS");
  return verdict;
}

// ---- the Take driver (control API only) --------------------------------------------------------------------------

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function invoke(action, args = []) {
  const r = await fetch(CONTROL + "/invoke", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify({ action, args }) });
  const text = await r.text();
  let body; try { body = JSON.parse(text); } catch { body = text; }
  if (r.status !== 200 || body?.ok === false) throw new Error(`${action} ${JSON.stringify(args)}: ${r.status} ${JSON.stringify(body)}`);
  return body;
}
const get = async (route) => (await fetch(CONTROL + route)).json();
async function until(pred, ms, step = 50) {
  const end = Date.now() + ms;
  while (Date.now() < end) { try { const v = await pred(); if (v) return v; } catch { } await sleep(step); }
  return null;
}
const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);

/**
 * The plan: Program guest A (pins[0], Show Input 1) and Preview guest B (pins[1], Show Input 2) on the catalog scenes
 * `intro` and `closing`; 5 rounds of [cue `interview` = clip (Show Input 3) + B and Take at once (a cold Take when the clip
 * is not ready), Take back, cue the Tiles scene and Take, Take back, cue `closing` and Take, 3 plain Takes].
 */
async function drive(args, log) {
  const [pinA, pinB] = args.pins.map(Number);
  const S = {
    A: { id: "intro", routes: { "intro-1": 1 }, pins: [pinA] },
    B: { id: "closing", routes: { "closing-1": 2 }, pins: [pinB] },
    C: { id: "interview", routes: { "interview-1": 3, "interview-2": 2 }, pins: [pinB] },
    T: { id: args.tilesScene, routes: null, pins: [pinA, pinB] },
  };
  const cue = (k) => S[k].routes ? invoke("scene.cueWithRoutes", [S[k].id, JSON.stringify(S[k].routes)]) : invoke("scene.select", [S[k].id]);
  const expectFor = (p, v) => ({ program: [...S[p].pins].sort(), preview: S[v].pins.filter((x) => !S[p].pins.includes(x)).sort() });
  await until(async () => (await fetch(CONTROL + "/state")).ok, 60000, 500);
  await invoke("zoom.join", ["https://zoom.us/j/1234567890", "tally-probe"]);
  if (!(await until(async () => (await get("/snapshot")).snapshot?.meetingState === "in_meeting", 30000, 250))) throw new Error("not in the meeting after 30 s");
  await invoke("automation.autoAssignInputs.set", [false]);
  await until(async () => ((await get("/snapshot")).snapshot?.participants ?? []).length >= 2, 30000, 250);
  for (const [slot, id] of [[1, "zoom:101"], [2, "zoom:102"], [3, args.media]]) await invoke("input.assign", [slot, id]);
  await invoke("tally.enabled.set", [true]);
  await cue("A"); await sleep(1000); await invoke("transport.take"); await sleep(1500);
  await cue("B"); await sleep(1500);
  let program = "A", preview = "B";
  const ready = await until(async () => { const t = (await get("/state")).tally; return t.status === "sending" && same(t.program, [pinA]) && same(t.preview, [pinB]); }, 20000);
  log({ step: "ready", ok: !!ready });
  if (!ready) throw new Error(`tally is not live with ${pinA} on Program and ${pinB} on Preview`);
  await sleep(3000);
  const round = [{ cue: "C", kind: "cold" }, { kind: "plain" }, { cue: "T", kind: "tiles" }, { kind: "plain" },
    { cue: "B", kind: "plain" }, { kind: "plain" }, { kind: "plain" }, { kind: "plain" }];
  let n = 0;
  for (let r = 0; r < 5; r++) {
    for (const step of round) {
      n++;
      if (step.cue) {
        if (step.kind === "cold" && args.clips[r]) await invoke("input.assign", [3, args.clips[r]]); // a fresh clip: cold
        await cue(step.cue); preview = step.cue;
        if (step.kind !== "cold") await sleep(800);
      }
      const press = qpcMs();
      await invoke("transport.take");
      [program, preview] = [preview, program];
      const expected = expectFor(program, preview);
      let hold = null;
      if (step.kind === "cold") {
        const s = (await get("/snapshot")).snapshot;
        hold = { status: s?.takeTransition?.status ?? null, coldSourceIds: s?.takeTransition?.coldSourceIds ?? [] };
      }
      const settled = !!(await until(async () => { const t = (await get("/state")).tally; return same(t.program, expected.program) && same(t.preview, expected.preview); }, 6000));
      log({ step: "take", n, kind: step.kind, program: S[program].id, preview: S[preview].id, press, expected, settled, hold });
      await sleep(1200 + Math.floor(Math.random() * 400));
    }
  }
  log({ step: "takes-done", n });
  if (!args.kills) return;
  await sleep(3000);
  const children = (parent, name) => execFileSync("powershell", ["-NoProfile", "-Command",
    `Get-CimInstance Win32_Process -Filter "ParentProcessId=${Number(parent)} AND Name='${name}'" | ForEach-Object { $_.ProcessId }`])
    .toString().split(/\s+/).filter(Boolean).map(Number);
  const cores = children(args.appPid, "corevideo-native.exe");
  if (cores.length !== 1) throw new Error(`expected one core under app ${args.appPid}, found ${cores.length}`);
  const tCore = qpcMs();
  execFileSync("taskkill", ["/PID", String(cores[0]), "/F"], { stdio: "ignore" });
  log({ step: "core-killed", pid: cores[0], tKill: tCore });
  await until(async () => (await get("/state")).tally.sentStatus === "live", 60000, 250);
  await sleep(4000);
  const tApp = qpcMs();
  execFileSync("taskkill", ["/PID", String(args.appPid), "/F"], { stdio: "ignore" });
  log({ step: "app-killed", pid: args.appPid, tKill: tApp });
  await sleep(STALE_WITHIN_MS + 4000);
}

// ---- live watch ------------------------------------------------------------------------------------------------

async function waitForWorker(port, ms) {
  const deadline = Date.now() + ms;
  while (Date.now() < deadline) {
    try { if ((await fetch(`http://127.0.0.1:${port}/`)).ok) return true; } catch { /* not up yet */ }
    await sleep(500);
  }
  return false;
}

function startWrangler(port, logPath) {
  const log = fs.openSync(logPath, "a");
  // `dev --local` only: no login, deploy or secret put, ever. shell: true for npx.cmd on Windows; fixed text, no user input.
  const command = `npx --yes ${WRANGLER} dev --local --ip 127.0.0.1 --port ${Number(port)}`;
  return spawn(command, { cwd: workerDir, shell: true, stdio: ["ignore", log, log], windowsHide: true });
}

function stopTree(child) {
  if (!child || child.exitCode !== null) return;
  try {
    if (process.platform === "win32") execFileSync("taskkill", ["/PID", String(child.pid), "/T", "/F"], { stdio: "ignore" });
    else child.kill("SIGTERM");
  } catch { /* already gone */ }
}

function watchPin(args, pin, sink) {
  let closed = false;
  let socket;
  const open = () => {
    if (closed) return;
    socket = new WebSocket(`ws://127.0.0.1:${args.port}/${args.show}/api/watch?pin=${pin}`);
    socket.addEventListener("open", () => sink({ pin, t: qpcMs(), event: "open" }));
    socket.addEventListener("message", (e) => {
      const t = qpcMs();
      let body = null;
      try { body = JSON.parse(String(e.data)); } catch { /* pong or text */ }
      sink({ pin, t, state: body?.state ?? null, ageMs: body?.ageMs ?? null, raw: body ? undefined : String(e.data) });
    });
    socket.addEventListener("close", () => { sink({ pin, t: qpcMs(), event: "close" }); if (!closed) setTimeout(open, 250); });
    socket.addEventListener("error", () => { /* close follows */ });
  };
  open();
  return () => { closed = true; try { socket?.close(); } catch { } };
}

async function watch(args) {
  fs.mkdirSync(args.out, { recursive: true });
  const stream = fs.createWriteStream(path.join(args.out, "ws.ndjson"), { flags: "a" });
  const sink = (o) => stream.write(JSON.stringify(o) + "\n");
  let wrangler = null;
  let driveError = null;
  if (!args.attach) wrangler = startWrangler(args.port, path.join(args.out, "wrangler.log"));
  try {
    if (!(await waitForWorker(args.port, 120000))) throw new Error("the local Worker did not answer on port " + args.port);
    console.log(`[probe-tally] worker up on 127.0.0.1:${args.port}; watching ${args.pins.join(", ")} on /${args.show}/`);
    fs.writeFileSync(path.join(args.out, "ready"), String(qpcMs()));
    const closers = args.pins.map((p) => watchPin(args, p, sink));
    if (args.drive) {
      const driveFile = path.join(args.out, "drive.ndjson");
      const log = (o) => { fs.appendFileSync(driveFile, JSON.stringify({ t: qpcMs(), utc: new Date().toISOString(), ...o }) + "\n"); };
      try { await drive(args, log); } catch (e) { driveError = e.message; log({ step: "error", message: e.message }); }
    } else {
      const started = Date.now();
      await new Promise((resolve) => {
        const tick = setInterval(() => {
          const timeUp = args.seconds > 0 && Date.now() - started > args.seconds * 1000;
          if (timeUp || (args.stopFile && fs.existsSync(args.stopFile))) { clearInterval(tick); resolve(); }
        }, 100);
        process.once("SIGINT", () => { clearInterval(tick); resolve(); });
      });
    }
    closers.forEach((c) => c());
  } finally {
    await new Promise((r) => stream.end(r));
    stopTree(wrangler);
  }
  const verdict = analyze(args);
  if (driveError) { console.log(`FAIL: the drive stopped: ${driveError}`); return 1; }
  return verdict.failures.length ? 1 : 0;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  let args;
  try { args = parseArgs(process.argv.slice(2)); } catch (e) { console.error(e.message); process.exit(2); }
  (args.analyze ? Promise.resolve(analyze(args).failures.length ? 1 : 0) : watch(args))
    .then((code) => process.exit(code))
    .catch((e) => { console.error("FAIL: " + e.message); process.exit(1); });
}
