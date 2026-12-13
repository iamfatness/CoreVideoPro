#!/usr/bin/env node
// probe-tally.mjs: end-to-end panelist tally probe (#1426 Task 8). LOCAL ONLY.
//
// Runs the tally Worker under `wrangler dev --local` (never deploy, login or secret put), opens one WebSocket watcher per
// PIN on /<show>/api/watch, records the arrival of every message on the QPC clock (process.hrtime on Windows is
// QueryPerformanceCounter, the same clock as .NET Stopwatch), and, when it stops, parses the app's launch.log lines
//   tally: fact received rev=N at=<QPC-ms> previewRev=M via=<fact|snapshot|hold|none> status=<s> program=<pins> preview=<pins> ...
// (one per published change, written by PanelistTallyService) to report fact-to-push latency: the time from the shell
// receiving the core's change to the page socket receiving the new state for that PIN. Prints p50 / p95 / max.
//
// It does not drive the app: a separate driver Takes through the control API and writes the stop file (or press Ctrl+C).
//
// Usage (from the repo root):
//   node scripts/probe-tally.mjs --show officehours --pins 1685,2201 --launch-log <app data>\launch.log \
//        --out <folder> [--stop-file <path>] [--seconds 600] [--port 8787] [--attach]
//   node scripts/probe-tally.mjs --analyze --out <folder> --launch-log <path> --pins 1685,2201
// --attach uses a Worker already listening on --port instead of starting wrangler.
// Writes <out>/ws.ndjson (every socket message), <out>/latency.json (pairs and stats) and prints the summary.

import { spawn, execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const WRANGLER = "wrangler@4.172.1"; // the version Task 2 pinned (services/tally README, progress ledger)
const here = path.dirname(fileURLToPath(import.meta.url));
const workerDir = path.resolve(here, "..", "services", "tally");

export function qpcMs() {
  return Number(process.hrtime.bigint()) / 1e6;
}

function parseArgs(argv) {
  const a = { port: 8787, seconds: 0, attach: false, analyze: false };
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
    else throw new Error(`unknown argument ${k}`);
  }
  if (!a.out || !a.pins?.length) throw new Error("--out and --pins are required");
  return a;
}

// ---- launch.log ------------------------------------------------------------------------------------------------

const LINE = /tally: fact received rev=(\d+) at=([0-9.]+) previewRev=(\d+) via=(\S+) status=(\S+) program=(\S+) preview=(\S+)(?: known=(\S+))?(?: publishAt=([0-9.]+))?/;

export function parsePublishLines(text) {
  const out = [];
  for (const raw of text.split(/\r?\n/)) {
    const m = LINE.exec(raw);
    if (!m) continue;
    const pins = (s) => (s === "-" || s === undefined ? [] : s.split(",").map(Number));
    out.push({
      rev: Number(m[1]), at: Number(m[2]), previewRev: Number(m[3]), via: m[4], status: m[5],
      program: pins(m[6]), preview: pins(m[7]), known: pins(m[8]), publishAt: m[9] ? Number(m[9]) : null,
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

/**
 * Pairs each socket transition for a PIN with the publish line that caused it: the earliest line after the previously
 * paired one whose state for that PIN equals the socket's new state and differs from the line before it (a transition
 * in the log too). A log transition the socket never showed (latest wins in the publisher) is reported as coalesced.
 */
export function pair(lines, messagesByPin) {
  const pairs = [];
  const unmatched = [];
  for (const [pin, msgs] of Object.entries(messagesByPin)) {
    const socket = transitions(msgs).filter((m) => m.state !== "no-show");
    let cursor = 0;
    let prev = null;
    const logTransitions = [];
    for (const [i, l] of lines.entries()) {
      const s = stateFor(l, pin);
      if (s !== prev) logTransitions.push({ index: i, state: s, line: l });
      prev = s;
    }
    for (const m of socket) {
      if (m.state === "stale" || m.state === "offline") continue; // the Worker's own timing, not a publish
      let found = -1;
      for (let j = cursor; j < logTransitions.length; j++) {
        if (logTransitions[j].state === m.state && logTransitions[j].line.at <= m.t) { found = j; }
        if (logTransitions[j].line.at > m.t) break;
      }
      if (found < 0) { unmatched.push({ pin, state: m.state, t: m.t }); continue; }
      const lt = logTransitions[found];
      pairs.push({ pin, state: m.state, via: lt.line.via, rev: lt.line.rev, factAt: lt.line.at, publishAt: lt.line.publishAt,
        arrivedAt: m.t, factToPushMs: +(m.t - lt.line.at).toFixed(3), coalescedBefore: found - cursor });
      cursor = found + 1;
    }
  }
  pairs.sort((a, b) => a.arrivedAt - b.arrivedAt);
  return { pairs, unmatched };
}

export function stats(values) {
  const s = [...values].sort((a, b) => a - b);
  return { n: s.length, p50: percentile(s, 0.5), p95: percentile(s, 0.95), max: s.length ? s[s.length - 1] : null,
    min: s.length ? s[0] : null };
}

function analyze(args) {
  const ws = fs.readFileSync(path.join(args.out, "ws.ndjson"), "utf8").split(/\r?\n/).filter(Boolean).map((l) => JSON.parse(l));
  const lines = parsePublishLines(fs.readFileSync(args.launchLog, "utf8"));
  const byPin = Object.fromEntries(args.pins.map((p) => [p, ws.filter((m) => m.pin === p && m.state)]));
  const { pairs, unmatched } = pair(lines, byPin);
  const live = pairs.filter((p) => ["program", "preview", "clear"].includes(p.state));
  const result = {
    publishLines: lines.length,
    socketMessages: ws.length,
    factToPush: { all: stats(pairs.map((p) => p.factToPushMs)), liveColours: stats(live.map((p) => p.factToPushMs)),
      viaFact: stats(live.filter((p) => p.via === "fact").map((p) => p.factToPushMs)) },
    unmatched,
    pairs,
  };
  fs.writeFileSync(path.join(args.out, "latency.json"), JSON.stringify(result, null, 2));
  const f = (s) => `n=${s.n} p50=${s.p50?.toFixed(1)} ms p95=${s.p95?.toFixed(1)} ms max=${s.max?.toFixed(1)} ms`;
  console.log(`publish lines ${lines.length}, socket messages ${ws.length}, unmatched socket transitions ${unmatched.length}`);
  console.log(`fact-to-push (colour changes): ${f(result.factToPush.liveColours)}`);
  console.log(`fact-to-push (colour changes, via fact only): ${f(result.factToPush.viaFact)}`);
  console.log(`fact-to-push (all transitions): ${f(result.factToPush.all)}`);
  return result;
}

// ---- live watch ------------------------------------------------------------------------------------------------

async function waitForWorker(port, ms) {
  const deadline = Date.now() + ms;
  while (Date.now() < deadline) {
    try {
      const r = await fetch(`http://127.0.0.1:${port}/`);
      if (r.ok) return true;
    } catch { /* not up yet */ }
    await new Promise((r) => setTimeout(r, 500));
  }
  return false;
}

function startWrangler(port, logPath) {
  const log = fs.openSync(logPath, "a");
  // shell: true for npx.cmd on Windows. `dev --local` only: no login, deploy or secret put, ever.
  const command = `npx --yes ${WRANGLER} dev --local --ip 127.0.0.1 --port ${Number(port)}`; // fixed text, no user input
  const child = spawn(command, { cwd: workerDir, shell: true, stdio: ["ignore", log, log], windowsHide: true });
  return child;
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
  const wsPath = path.join(args.out, "ws.ndjson");
  const stream = fs.createWriteStream(wsPath, { flags: "a" });
  const sink = (o) => stream.write(JSON.stringify(o) + "\n");
  let wrangler = null;
  if (!args.attach) {
    wrangler = startWrangler(args.port, path.join(args.out, "wrangler.log"));
    fs.writeFileSync(path.join(args.out, "wrangler.pid"), String(wrangler.pid));
  }
  if (!(await waitForWorker(args.port, 120000))) { stopTree(wrangler); throw new Error("the local Worker did not answer on port " + args.port); }
  console.log(`[probe-tally] worker up on 127.0.0.1:${args.port}; watching ${args.pins.join(", ")} on /${args.show}/ (qpc ${qpcMs().toFixed(3)} ms)`);
  fs.writeFileSync(path.join(args.out, "ready"), String(qpcMs()));
  const closers = args.pins.map((p) => watchPin(args, p, sink));
  const started = Date.now();
  await new Promise((resolve) => {
    const tick = setInterval(() => {
      const timeUp = args.seconds > 0 && Date.now() - started > args.seconds * 1000;
      if (timeUp || (args.stopFile && fs.existsSync(args.stopFile))) { clearInterval(tick); resolve(); }
    }, 100);
    process.once("SIGINT", () => { clearInterval(tick); resolve(); });
  });
  closers.forEach((c) => c());
  await new Promise((r) => stream.end(r));
  stopTree(wrangler);
  if (args.launchLog && fs.existsSync(args.launchLog)) analyze(args);
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const args = parseArgs(process.argv.slice(2));
  (args.analyze ? Promise.resolve(analyze(args)) : watch(args)).catch((e) => { console.error(e.message); process.exit(1); });
}
