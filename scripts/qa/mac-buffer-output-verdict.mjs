// Per-output pixel judge for the macOS Program buffer (Stage 2, Task 2).
//
// An output is judged by what DECODES from its own pixels: the QA Program counter
// (COREVIDEO_QA_PROGRAM_COUNTER=1) paints the Program tick, so a missing, repeated
// or out-of-order identity in the file is a missing, repeated or out-of-order frame
// on that output. Counters in the snapshot are only RECONCILED with that evidence;
// they never stand in for it. An output whose counter cannot be read, or that has no
// pixel evidence at all, is `unverified`, never `pass`.
//
// Exit codes (four, each distinct): 0 pass, 1 fail (including a run that could not run:
// a core that would not start is never a pass and never "unverified"), 2 unverified,
// 64 usage error (bad or refused command line; nothing was run).
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { startCore } from './core-harness.mjs';

const here = dirname(fileURLToPath(import.meta.url));
const DEFAULT_PERIOD_NS = 16_666_667;
// Total-duration check (review round 3): the per-step PTS bounds alone let a file whose every
// step is in range run at the wrong RATE (481 frames timed at 100 fps or 48 fps passed).
// |lastPts - firstPts - (count - 1) x period x step| must stay within the measured max plus one
// period. MEASURED on the twelve round-2 gate-off recordings and both committed fixtures
// (1/600 s time base): error in ms -5.000, -1.666, 1.666, 0, 5.000, -1.667, 0, -1.666, -3.333,
// -1.667, 0.001, -1.667 (runs 1..12), -3.333 and -1.666 (fixtures): max |error| 5.000 ms.
export const DURATION_ERROR_MEASURED_MAX_NS = 5_000_000;

// identities: array of integers, or null for a frame whose counter did not decode.
// ptsNs: presentation time of each frame, in nanoseconds, one per identity, strictly
// increasing. A missing array, a null entry, a length that differs from `identities`, or
// a zero or backward step is a defect of the evidence and is counted in `ptsInvalid`
// (judgeRun fails on it); a frame that has no usable PTS cannot vouch for timing.
// Spacing is bounded on BOTH sides: above 1.5 periods is a gap (`ptsGaps`, unchanged limit),
// below 0.5 period is a file timed faster than the Program clock (`ptsShort`).
export function judgeIdentities({ identities, ptsNs, step = 1, periodNs = DEFAULT_PERIOD_NS }) {
  let missing = 0, repeated = 0, reordered = 0, invalid = 0, ptsGaps = 0, ptsShort = 0, readable = 0, ptsInvalid = 0;
  let first = null, last = null, previous = null;
  for (const identity of identities) {
    if (!Number.isInteger(identity)) {
      invalid += 1;
      previous = null;  // the pair across an unreadable frame is not compared (as the python judge)
      continue;
    }
    readable += 1;
    if (previous !== null) {
      const delta = identity - previous;
      if (delta === 0) repeated += 1;
      else if (delta < 0) reordered += 1;
      else if (delta % step !== 0) invalid += 1;  // off the stride grid
      else missing += Math.max(0, delta / step - 1);
    }
    first ??= identity;
    last = previous = identity;
  }
  const ptsLengthMismatch = !Array.isArray(ptsNs) ? identities.length > 0 : ptsNs.length !== identities.length;
  if (Array.isArray(ptsNs)) {
    const upper = 1.5 * periodNs * step;
    const lower = 0.5 * periodNs * step;
    for (let i = 0; i < ptsNs.length; i += 1) {
      if (!Number.isFinite(ptsNs[i])) { ptsInvalid += 1; continue; }
      if (i === 0) continue;
      if (!Number.isFinite(ptsNs[i - 1])) continue;  // the null before it was already counted
      const delta = ptsNs[i] - ptsNs[i - 1];
      if (delta <= 0) ptsInvalid += 1;
      else if (delta > upper) ptsGaps += 1;
      else if (delta < lower) ptsShort += 1;
    }
  } else {
    ptsInvalid = identities.length;
  }
  let ptsDurationErrorNs = null, ptsDurationBad = false;
  if (Array.isArray(ptsNs) && ptsNs.length >= 2 && Number.isFinite(ptsNs[0]) && Number.isFinite(ptsNs.at(-1))) {
    ptsDurationErrorNs = ptsNs.at(-1) - ptsNs[0] - (ptsNs.length - 1) * periodNs * step;
    ptsDurationBad = Math.abs(ptsDurationErrorNs) > DURATION_ERROR_MEASURED_MAX_NS + periodNs * step;
  }
  return { count: identities.length, readable, first, last, missing, repeated, reordered, invalid, ptsGaps, ptsShort,
    ptsInvalid, ptsLengthMismatch, ptsDurationErrorNs, ptsDurationBad, step };
}

// ---- The intended window --------------------------------------------------------------------
// Consecutive identities prove nothing about how MANY frames should exist: a file that lost
// its first or last second is perfectly consecutive. The expected window therefore comes from
// evidence the consumer does not write: the compositor's own Program tick as of the last
// COMPOSITED Program frame (`compositedProgramTick`, top level of the core's snapshot: it
// advances on every Program composite, never on a peek of the delivered frame), sampled
//   startBefore  just before sending start-recording-session,
//   startAfter   after its ack,
//   stopBefore   just before sending stop-recording-session,
//   stopAfter    after the stop ack.
// The clock evidence is credible only if startBefore <= startAfter < stopBefore <= stopAfter and
// stopBefore - startAfter is within clockMarginTicks of seconds x fps; otherwise the window is
// `unverified` (a frozen or wrong tick can never bound a file). Then, with d = bufferDepthTicks
// (the identities a buffered output lags the composited tick by; 0 with the gate off):
//   first in [startBefore - d, startAfter + startSlackTicks - d]
//   last  in [stopBefore - endSkewTicks - d, stopAfter + stopSlackTicks - d]
//   count == (last - first) / step + 1                       (asserted; consecutiveness implies it)
//   count >= floor((stopBefore - startAfter) / step) - countMarginTicks
// The last two are independent of the end bounds: a file that lost frames at both ends inside
// loose end bounds still fails the count.
export const PROGRAM_FPS = 60;
// Tolerances, in Program ticks (1 tick = 1/60 s). MEASUREMENT (review round 2, 2026-12-03, this
// Mac, Apple Silicon, core built from this commit): twelve 8-second gate-OFF recordings made by
// this CLI back to back (`--depth 3 --seconds 8 --gate 0`), 1-min load average 6.0 falling to 2.0
// (a build had just finished), ticks read from `compositedProgramTick`. Distributions, as
// value:count over the 12 runs:
//   first - startBefore   1:1 2:6 3:4 4:1          first - startAfter   0:2 1:7 2:3
//   last  - stopBefore   -1:1 0:9 1:2              last  - stopAfter   -3:1 -2:9 -1:2
//   (stopBefore - startAfter) - 480   0:2 1:10     count - (stopBefore - startAfter)  -1:3 0:6 1:3
// Round 1's five runs (same tick semantics with the gate off) add first - startAfter up to 3.
// Each constant is the extreme observed plus one tick, except endSkewTicks (see its comment).
// ELAPSED (review round 3, 2026-12-03, this Mac, 1-min load 2.0-2.6): six fresh 8-second gate-off
// runs of this CLI. Measured elapsed between the startAfter and stopBefore samples 8.0127..8.0141 s
// (480.76..480.85 ticks; the overshoot of the 8 s sleep is why 10 of round 2's 12 windows read
// +1 against the declared seconds). (stopBefore - startAfter) - elapsed ticks: 0.174, 0.155, 0.207,
// -0.762, 0.174, 0.206: max |error| 0.762 tick. Margin = 0.762 + 1 tick = 1.76, rounded up to the
// integer tick 2.
const ELAPSED_CLOCK_MARGIN_TICKS = 2;
export const WINDOW_TOLERANCES = Object.freeze({
  // first - startAfter: max observed 3 (round 1; 2 in round 2's twelve) + 1. The lower bound
  // (first >= startBefore) has no slack: observed first - startBefore >= 1.
  startSlackTicks: 4,
  // last >= stopBefore - endSkewTicks. Observed need 1 (run 2: an intact, contiguous file,
  // identities 19..498, with stopBefore 499). Mechanism: with the gate off the video-output
  // worker submits each composite to the writer AFTER the render tick that made it
  // (MediaCore::renderVideoOutputTick), so the Stop barrier can land between composite N and
  // its submit; exactly one composite can be in flight. Deliberately NOT measured + 1: a
  // second missing tick is a lost frame, and catching it is this bound's purpose. Consequence,
  // stated plainly: a file missing only its very last frame is indistinguishable from run 2
  // with these four ticks and is accepted (tests pin both).
  endSkewTicks: 1,
  // last - stopAfter: max observed -1 + 1 = 0 (a file never ran past the post-stop tick).
  stopSlackTicks: 0,
  // (stopBefore - startAfter) - count: max observed 1 + 1.
  countMarginTicks: 2,
  // Clock credibility. The CLI measures the monotonic time between the startAfter and stopBefore
  // samples (window.elapsedNs); the tick window must agree with it within elapsedClockMarginTicks
  // (MEASURED, see ELAPSED below), and with the DECLARED seconds only within the coarse
  // declaredSecondsMarginTicks (0.5 s: it catches a misdeclared run length, never timer
  // overshoot). A window recorded without elapsedNs (the committed fixtures, made before round 3)
  // falls back to the declared seconds within clockMarginTicks (round 2: max observed 1 + 1).
  elapsedClockMarginTicks: ELAPSED_CLOCK_MARGIN_TICKS,
  declaredSecondsMarginTicks: 30,
  clockMarginTicks: 2,
});
// The lag of a buffered output behind the composited tick. Separate and explicit so Task 8 adds
// the buffered lag deliberately (measured on a gated recording) instead of loosening a tolerance.
// Gate off: the recording is fed the frame just composited, so the lag is 0.
// Gate on (Task 8 review round 1, spec 6.6): a recording is the slots COMPOSED for its take,
// from the first slot composed after Start to the last composed before Stop (the Stop barrier
// waits for it to be delivered), so the file's identities track the composited tick with lag 0
// at both depths. MEASURED (2026-12-03, this Mac, advisory: busy machine, 1-min load 3.5-4.8,
// 20 s runs of this CLI): depth 3 first - startAfter 1, last - stopBefore 0, count - window 0;
// depth 2 first - startAfter 0, last - stopBefore 1, count - window 2. Both depths agree: 0.
export const BUFFER_DEPTH_TICKS = Object.freeze({ gateOff: 0, gateOn: 0 });
// Gate on, the composite in flight at Stop is drained into the file (it is not with the gate off,
// see endSkewTicks), so a file missing its last frame fails: last - stopBefore >= 0 measured at
// both depths above (0 and 1).
export const WINDOW_TOLERANCES_GATE_ON = Object.freeze({ ...WINDOW_TOLERANCES, endSkewTicks: 0 });

const isTick = (v) => Number.isInteger(v) && v > 0;
const windowComplete = (w) => !!w && ['startBefore', 'startAfter', 'stopBefore', 'stopAfter'].every((k) => isTick(w[k]));

// Returns { unverified } when the clock evidence cannot be trusted, else { problems, bounds, measured }.
export function checkWindow(pixel, window, { tolerances = WINDOW_TOLERANCES, seconds, bufferDepthTicks, fps = PROGRAM_FPS } = {}) {
  const { startSlackTicks, endSkewTicks, stopSlackTicks, countMarginTicks, clockMarginTicks } = tolerances;
  const { startBefore, startAfter, stopBefore, stopAfter } = window;
  const step = pixel.step ?? 1;
  if (!(Number.isFinite(seconds) && seconds > 0)) return { unverified: 'run length (seconds) not given; the window cannot be checked' };
  if (!(Number.isInteger(bufferDepthTicks) && bufferDepthTicks >= 0))
    return { unverified: 'bufferDepthTicks not declared for this run (the buffered lag is measured in Task 8); the window cannot be checked' };
  const expectedTicks = Math.round(seconds * fps);
  const windowTicks = stopBefore - startAfter;
  const ordered = startBefore <= startAfter && startAfter < stopBefore && stopBefore <= stopAfter;
  const elapsedNs = window.elapsedNs;
  const clock = Number.isFinite(elapsedNs) && elapsedNs > 0 ? 'elapsed' : 'declared';
  const elapsedTicks = clock === 'elapsed' ? elapsedNs * fps / 1e9 : null;
  const { elapsedClockMarginTicks = 0, declaredSecondsMarginTicks = 0 } = tolerances;
  const credible = ordered && (clock === 'elapsed'
    ? Math.abs(windowTicks - elapsedTicks) <= elapsedClockMarginTicks && Math.abs(windowTicks - expectedTicks) <= declaredSecondsMarginTicks
    : Math.abs(windowTicks - expectedTicks) <= clockMarginTicks);
  if (!credible)
    return { unverified: `clock evidence is not credible: ticks ${startBefore}/${startAfter}/${stopBefore}/${stopAfter} `
      + (clock === 'elapsed'
        ? `(need startBefore <= startAfter < stopBefore <= stopAfter, stopBefore - startAfter within ${elapsedClockMarginTicks} of the `
          + `measured ${elapsedTicks.toFixed(2)} ticks and within ${declaredSecondsMarginTicks} of the declared ${expectedTicks})`
        : `(need startBefore <= startAfter < stopBefore <= stopAfter and stopBefore - startAfter within ${clockMarginTicks} of ${expectedTicks})`) };
  const d = bufferDepthTicks;
  const bounds = {
    firstLo: startBefore - d, firstHi: startAfter + startSlackTicks - d,
    lastLo: stopBefore - endSkewTicks - d, lastHi: stopAfter + stopSlackTicks - d,
    minCount: Math.floor(windowTicks / step) - countMarginTicks, expectedTicks, bufferDepthTicks: d, clock,
  };
  const span = (pixel.last - pixel.first) / step + 1;
  const measured = {
    first: pixel.first, last: pixel.last, count: pixel.count, span,
    firstMinusStartBefore: pixel.first - startBefore, firstMinusStartAfter: pixel.first - startAfter,
    lastMinusStopBefore: pixel.last - stopBefore, lastMinusStopAfter: pixel.last - stopAfter,
    windowTicks, windowMinusExpected: windowTicks - expectedTicks, countMinusWindow: pixel.count - windowTicks,
    ...(clock === 'elapsed' ? { elapsedTicks: Number(elapsedTicks.toFixed(3)), windowMinusElapsed: Number((windowTicks - elapsedTicks).toFixed(3)) } : {}),
    ptsDurationErrorMs: pixel.ptsDurationErrorNs == null ? null : Number((pixel.ptsDurationErrorNs / 1e6).toFixed(3)),
  };
  const problems = [];
  if (pixel.first < bounds.firstLo || pixel.first > bounds.firstHi)
    problems.push(`first identity ${pixel.first} outside [${bounds.firstLo}, ${bounds.firstHi}] (start ticks ${startBefore}..${startAfter})`);
  if (pixel.last < bounds.lastLo || pixel.last > bounds.lastHi)
    problems.push(`last identity ${pixel.last} outside [${bounds.lastLo}, ${bounds.lastHi}] (stop ticks ${stopBefore}..${stopAfter})`);
  if (pixel.count !== span) problems.push(`count ${pixel.count} is not the identity span ${span}`);
  if (pixel.count < bounds.minCount)
    problems.push(`frame count ${pixel.count} below ${bounds.minCount} (window ${windowTicks} ticks, margin ${countMarginTicks})`);
  return { problems, bounds, measured };
}

const GROWTH_COUNTERS = ['underruns', 'deadlineMisses', 'overflows', 'outputSequenceGaps'];
const num = (v) => (typeof v === 'number' && Number.isFinite(v) ? v : null);
const rowFor = (node, output) => {
  if (node?.outputs === undefined) return { absent: true };
  const bad = (why) => ({ shapeError: `${why} in programBuffer.outputs` });
  if (!Array.isArray(node.outputs)) return bad('outputs is not an array');
  let found;
  for (const row of node.outputs) {
    if (!row || typeof row !== 'object' || typeof row.id !== 'string') return bad('a row without a string id');
    if (row.id === output) found = row;
  }
  if (!found) return { absent: true };
  if (!(found.completed === null || num(found.completed) !== null)) return bad(`${output}.completed is neither null nor a number`);
  if (typeof found.completionEvidence !== 'string') return bad(`${output}.completionEvidence is not a string`);
  return { row: found };
};

export function judgeRun({ before, after, depth, outputs, pixels = {}, window, seconds, bufferDepthTicks, tolerances = WINDOW_TOLERANCES }) {
  const reasons = [];
  const rows = [];
  let failed = false, unverified = false;
  const fail = (reason) => { failed = true; reasons.push(reason); };
  const unver = (reason) => { unverified = true; reasons.push(reason); };

  // 1. The buffer itself.
  if (after?.status !== 'running') fail(`status is ${JSON.stringify(after?.status)}, not running`);
  if (after?.requestedFrames !== depth) fail(`requestedFrames ${after?.requestedFrames} is not depth ${depth}`);
  if (after?.activeFrames !== depth) fail(`activeFrames ${after?.activeFrames} is not depth ${depth}`);
  if (after?.generation !== before?.generation) fail(`generation changed ${before?.generation} -> ${after?.generation}`);

  // 2. Counters that must not move (a missing counter is a failure, not a zero).
  for (const key of GROWTH_COUNTERS) {
    const b = num(before?.[key]), a = num(after?.[key]);
    if (b === null || a === null) fail(`${key} is missing from the snapshot`);
    else if (a - b > 0) fail(`${key} +${a - b}`);
    else if (a - b < 0) fail(`${key} went backwards (${b} -> ${a})`);
  }

  // A run that judged no output proved nothing about any output.
  if (!Array.isArray(outputs) || outputs.length === 0) unver('no output was judged');

  // 3-5. Per requested output. `pixels[output]` is one file's result, or an array of them
  // (every declared file is judged; their frames add up for the ledger reconciliation).
  for (const output of outputs) {
    const given = pixels[output];
    const files = given === undefined ? [] : Array.isArray(given) ? given : [given];
    const row = { output, verdict: 'pass', pixelVerdict: 'pass', reasons: [], pixel: given ?? null };
    const note = (level, r, pixelRule = true) => {
      row.reasons.push(r);
      if (level === 'fail') { row.verdict = 'fail'; if (pixelRule) row.pixelVerdict = 'fail'; fail(`${output}: ${r}`); }
      else {
        if (row.verdict === 'pass') row.verdict = 'unverified';
        if (pixelRule && row.pixelVerdict === 'pass') row.pixelVerdict = 'unverified';
        unver(`${output}: ${r}`);
      }
    };
    if (files.length === 0) note('unverified', 'no pixel evidence');
    for (const pixel of files) {
      const decoder = pixel.decoder;
      const decoderBad = decoder && (decoder.complete === false || (decoder.errors ?? '') !== '');
      if (decoderBad && pixel.count === 0) {
        note('unverified', `nothing could be decoded (${String(decoder.errors).slice(0, 120) || 'decoder incomplete'})`);
      } else if (pixel.count === 0) {
        note('fail', 'count 0');
      } else {
        if (decoderBad) note('fail', `decoder error: ${String(decoder.errors).slice(0, 120) || 'decode incomplete'}`);
        if (pixel.ptsInvalid > 0) note('fail', `pts invalid in ${pixel.ptsInvalid} frames (missing, null, equal or backward)`);
        if (pixel.ptsLengthMismatch) note('fail', 'pts count differs from the decoded frame count');
        if (pixel.ptsDurationBad)
          note('fail', `pts duration off by ${(pixel.ptsDurationErrorNs / 1e6).toFixed(3)} ms for ${pixel.count} frames `
            + `(limit ${(DURATION_ERROR_MEASURED_MAX_NS / 1e6 + DEFAULT_PERIOD_NS * (pixel.step ?? 1) / 1e6).toFixed(3)} ms: the file is not timed at the Program rate)`);
        if (pixel.ptsShort > 0) note('fail', `pts spacing below half a period in ${pixel.ptsShort} frames (timed faster than the Program clock)`);
        if ((decoder?.layoutFlips ?? 0) > 0)
          note('fail', `counter layout changed in ${decoder.layoutFlips} frame(s) after it was locked to ${decoder.counterLayout}`);
        if (pixel.readable === 0) {
          note('unverified', `counter unreadable in all ${pixel.count} decoded frames`);
        } else {
          for (const k of ['missing', 'repeated', 'reordered', 'invalid', 'ptsGaps'])
            if (pixel[k] > 0) note('fail', `${k} ${pixel[k]}`);
          // The window: the only bound on HOW MANY frames, independent of the consumer.
          if (!windowComplete(window)) note('unverified', 'window ticks unavailable (start/stop composited Program tick not read from the core)');
          else {
            const w = checkWindow(pixel, window, { tolerances, seconds, bufferDepthTicks });
            if (w.unverified) note('unverified', w.unverified);
            else {
              row.window = { bounds: w.bounds, measured: w.measured };
              for (const problem of w.problems) note('fail', problem);
            }
          }
        }
      }
    }
    // 4/5. The ledger row, reconciled with the pixels. This never replaces the evidence above.
    const looked = rowFor(after, output);
    const beforeLooked = rowFor(before, output);
    const total = files.reduce((n, f) => n + (f.count ?? 0), 0);
    if (looked.shapeError || beforeLooked.shapeError) {
      note('fail', `unknown ledger row shape: ${looked.shapeError ?? beforeLooked.shapeError}`, false);
    } else if (looked.absent) {
      note('unverified', 'no ledger row in programBuffer.outputs', false);
    } else if (looked.row.completionEvidence === 'unverified' || num(looked.row.completed) === null) {
      note('unverified', 'ledger completion is unverified', false);
    } else if (total > 0) {
      const base = beforeLooked.row ? (num(beforeLooked.row.completed) ?? 0) : 0;
      const delta = looked.row.completed - base;
      if (delta !== total) note('fail', `ledger completed +${delta} but ${total} frames decoded`, false);
    }
    row.ledger = looked.row ?? null;
    rows.push(row);
  }
  return { verdict: failed ? 'fail' : unverified ? 'unverified' : 'pass', reasons, rows, tolerances };
}

// ---- CLI ---------------------------------------------------------------------------

const WIRED = new Set(['recording']);
export class UsageError extends Error {}

function parseArgs(argv) {
  const o = { seconds: 30, outputs: ['recording'], expectFiles: null };
  for (let i = 0; i < argv.length; i += 2) {
    const k = argv[i], v = argv[i + 1];
    if (v === undefined) throw new UsageError(`missing value for ${k}`);
    if (k === '--build-dir') o.buildDir = v;
    else if (k === '--depth') o.depth = Number(v);
    else if (k === '--outputs') {
      o.outputs = v.split(',').map((x) => x.trim()).filter(Boolean);
      if (o.outputs.length === 0) throw new UsageError('--outputs names no output');
    }
    else if (k === '--seconds') o.seconds = Number(v);
    else if (k === '--out') o.out = v;
    else if (k === '--ffmpeg-bin-dir') o.ffmpegBinDir = v;
    else if (k === '--expect-files') o.expectFiles = v.split(',').filter(Boolean);
    else if (k === '--gate') o.gate = v;  // 1 (default) or 0: record with the buffer gate off (QA only)
    else throw new UsageError(`unknown option ${k}`);
  }
  if (!o.buildDir || !o.out) throw new UsageError('--build-dir and --out are required');
  if (![2, 3].includes(o.depth)) throw new UsageError('--depth must be 2 or 3');
  if (!(o.seconds >= 1 && o.seconds <= 600)) throw new UsageError('--seconds must be 1..600');
  if (o.gate !== undefined && !['0', '1'].includes(o.gate)) throw new UsageError('--gate must be 0 or 1');
  const known = ['recording', 'srt', 'rtmp', 'hls', 'ndi', 'camera'];
  for (const out of o.outputs) if (!known.includes(out)) throw new UsageError(`unknown output ${out}`);
  return o;
}

// A run never reuses a directory: stale recordings or dumps from an earlier run must not be
// judged as this run's output.
export function requireFreshDir(dir) {
  if (existsSync(dir) && readdirSync(dir).length > 0)
    throw new UsageError(`--out ${dir} is not empty; give a fresh directory (a stale file could be judged as this run's)`);
}

// The Program files of a run. Exactly one unless the run declares which files to expect (then
// exactly those). ISO files are not Program files.
export function discoverProgramFiles(dir, expected) {
  const present = readdirSync(dir).filter((f) => f.endsWith('.mp4') && !f.includes('-iso')).sort();
  const problems = [];
  if (expected === null || expected === undefined) {
    if (present.length > 1) problems.push(`${present.length} Program files (${present.join(', ')}) and none declared with --expect-files`);
    return { files: present.slice(0, 1).map((f) => join(dir, f)).filter(() => present.length === 1), problems };
  }
  for (const f of expected) if (!present.includes(f)) problems.push(`declared file ${f} is missing`);
  for (const f of present) if (!expected.includes(f)) problems.push(`undeclared Program file ${f}`);
  return { files: expected.filter((f) => present.includes(f)).map((f) => join(dir, f)), problems };
}

// Decodes one recording with the python judge. The sample dump goes to a fresh private
// directory and is deleted: a dump that already exists next to the file is never read.
export function decodeRecording(file, { ffmpegBinDir } = {}, { spawn = spawnSync } = {}) {
  const bin = (n) => (ffmpegBinDir ? join(ffmpegBinDir, n) : n);
  // A file with no video stream at all (what a gated Mac recording is today: audio only)
  // recorded zero video frames: that is count 0, evidence of a failure, not a decode error.
  const probe = spawn(bin('ffprobe'), ['-v', 'error', '-select_streams', 'v', '-show_entries', 'stream=index', '-of', 'csv=p=0', file], { encoding: 'utf8' });
  if (probe.status === 0 && probe.stdout.trim() === '')
    return { result: { ...judgeIdentities({ identities: [], ptsNs: [] }), decoder: { complete: true, errors: '' } } };
  const scratch = mkdtempSync(join(tmpdir(), 'mac-buffer-verdict-'));
  const dump = join(scratch, 'samples.json');
  try {
    const r = spawn('python3', [join(here, 'recording-pixel-verdict.py'), file, '--minimum-seconds', '1',
      '--ffmpeg', bin('ffmpeg'), '--ffprobe', bin('ffprobe'), '--frame-rate', 'any', '--dump-samples', dump], { encoding: 'utf8' });
    let verdict = null;
    try { verdict = JSON.parse(r.stdout); } catch { /* handled below */ }
    // The python judge's refusal form: exit 2 and {"recordedPixelContinuityPassed": false, "error": "..."}.
    if (verdict && typeof verdict.error === 'string') return { error: `decoder refused the file: ${verdict.error.slice(0, 400)}` };
    if (!existsSync(dump)) return { error: `decode failed: ${String(r.stdout ?? '').concat(String(r.stderr ?? '')).slice(0, 400)}` };
    if (!verdict) return { error: `decoder verdict unreadable: ${String(r.stdout).slice(0, 200)}` };
    const { identities, ptsNs } = JSON.parse(readFileSync(dump, 'utf8'));
    return { result: { ...judgeIdentities({ identities, ptsNs }),
      decoder: { complete: verdict.decoderComplete === true, errors: String(verdict.decoderErrors ?? ''),
        counterLayout: verdict.counterLayout ?? null, layoutFlips: verdict.layoutFlips ?? 0 } } };
  } finally {
    rmSync(scratch, { recursive: true, force: true });
  }
}

export async function runRecordingJudge(options) {
  const buildDir = resolve(options.buildDir);
  const out = resolve(options.out);
  mkdirSync(out, { recursive: true });
  const fakeEngine = join(buildDir, 'corevideo-zoom-engine-fake');
  const core = startCore({
    corePath: join(buildDir, 'corevideo-native'), cwd: buildDir,
    env: {
      COREVIDEO_MAC_PROGRAM_BUFFER: options.gate === '0' ? '0' : '1',
      COREVIDEO_QA_PROGRAM_COUNTER: '1',
      COREVIDEO_PROGRAM_BUFFER_FRAMES: String(options.depth),
      COREVIDEO_FAKE_ENGINE_FPS: '60',
      COREVIDEO_ZOOM_ENGINE_PATH: fakeEngine,
      ...(options.ffmpegBinDir ? { COREVIDEO_FFMPEG_BIN_DIR: options.ffmpegBinDir } : {}),
    },
  });
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  // The compositor's own tick as of its last Program composite (an observation; see the window
  // notes above). Never programFrame.programTick: that is the DELIVERED frame's tick, which with
  // the buffer on comes from a peek and can stand still while Program composites.
  const sampledAtNs = {};
  const tickOf = async (name) => {
    const t = (await core.snapshot())?.compositedProgramTick;
    sampledAtNs[name] = process.hrtime.bigint();  // monotonic, when the sample arrived
    return isTick(t) ? t : null;
  };
  const evidence = { before: null, after: null, recording: null, window: {} };
  try {
    await core.hello();
    await core.sync([{ type: 'load-scene-graph', sceneId: 'mac-buffer-verdict', routes: [] },
      { type: 'start-program-output', destinations: ['recording'], isoSourceIds: [], isoParticipantIds: [] },
      { type: 'set-recording-targets', targetFolder: out, filenamePrefix: 'verdict', format: 'mp4', quality: 'high',
        isoSourceIds: [], isoParticipantIds: [] }]);
    // Wait for the buffer to prime (gate on) before the interval starts.
    const deadline = Date.now() + 20000;
    let snap;
    while (Date.now() < deadline) {
      snap = await core.snapshot();
      const b = snap?.programBuffer;
      if (b?.activeFrames === options.depth && b.delivered >= options.depth + 5) break;
      if (options.gate === '0' && isTick(snap?.compositedProgramTick)) break;
      await sleep(250);
    }
    evidence.before = (await core.snapshot()).programBuffer;
    // The window evidence is read from the core's own snapshot around each command.
    evidence.window.startBefore = await tickOf('startBefore');
    await core.sync([{ type: 'start-recording-session', sessionId: 'verdict' }], 60000);
    evidence.window.startAfter = await tickOf('startAfter');
    await sleep(options.seconds * 1000);
    evidence.window.stopBefore = await tickOf('stopBefore');
    await core.sync([{ type: 'stop-recording-session', reason: 'verdict complete' }], 60000);
    evidence.window.stopAfter = await tickOf('stopAfter');
    // Measured run length between the two samples that bound the window (round 3): the clock
    // check compares the tick window with THIS, not with the declared --seconds.
    evidence.window.elapsedNs = Number(sampledAtNs.stopBefore - sampledAtNs.startAfter);
    await sleep(3000);  // the writer finalizes on its own thread
    snap = await core.snapshot();
    evidence.after = snap.programBuffer;
    evidence.recording = snap.recording ?? null;
  } finally {
    evidence.shutdown = await core.stop();
    evidence.stderrTail = core.stderrTail.slice(-2000);
  }
  return evidence;
}

// Run-level problems are classified by WHERE they came from, never by words in their text:
// a file-discovery problem (the wrong set of files) fails the run; a decoder that could not
// read a file that exists leaves it unverified (the decoder's own messages can say "missing").
export function finalVerdict(judged, { discoveryProblems = [], decodeErrors = [] } = {}) {
  if (judged === 'fail' || discoveryProblems.length) return 'fail';
  if (decodeErrors.length || judged === 'unverified') return 'unverified';
  return judged;
}

export async function main(argv) {
  let o;
  try { o = parseArgs(argv); requireFreshDir(resolve(o.out)); }
  catch (e) {
    if (!(e instanceof UsageError)) throw e;
    console.error(`usage error: ${e.message}\nusage: mac-buffer-output-verdict.mjs --build-dir D --depth 2|3 --out FRESH_DIR [--outputs recording[,..]] [--seconds N] [--expect-files a.mp4,..] [--ffmpeg-bin-dir D] [--gate 0|1]\nexit codes: 0 pass, 1 fail, 2 unverified, 64 usage`);
    return 64;
  }
  let evidence;
  try { evidence = await runRecordingJudge(o); }
  catch (e) {
    console.log(JSON.stringify({ verdict: 'fail', reasons: [`run error: ${e.message}`] }, null, 2));
    return 1;  // a run that could not run is not a pass, and not "unverified" either
  }
  const pixels = {};
  const discoveryProblems = [], decodeErrors = [];
  if (o.outputs.includes('recording')) {
    const found = discoverProgramFiles(resolve(o.out), o.expectFiles);
    discoveryProblems.push(...found.problems.map((p) => `recording: ${p}`));
    const results = [];
    if (!found.files.length && !found.problems.length)
      results.push({ ...judgeIdentities({ identities: [], ptsNs: [] }), decoder: { complete: true, errors: '' } });
    for (const file of found.files) {
      const d = decodeRecording(file, o);
      if (d.error) decodeErrors.push(`recording ${file}: ${d.error}`); else results.push(d.result);
    }
    if (results.length) pixels.recording = results.length === 1 ? results[0] : results;
  }
  // Gate off: the recording takes the frame just composited (lag 0). Gate on: the take's composed
  // slots (lag 0, and the Stop drain means no end skew).
  const bufferDepthTicks = o.gate === '0' ? BUFFER_DEPTH_TICKS.gateOff : BUFFER_DEPTH_TICKS.gateOn;
  const tolerances = o.gate === '0' ? WINDOW_TOLERANCES : WINDOW_TOLERANCES_GATE_ON;
  const verdict = judgeRun({ before: evidence.before ?? {}, after: evidence.after ?? {}, depth: o.depth, outputs: o.outputs,
    pixels, window: evidence.window, seconds: o.seconds, bufferDepthTicks, tolerances });
  const final = finalVerdict(verdict.verdict, { discoveryProblems, decodeErrors });
  const reasons = [...verdict.reasons, ...discoveryProblems, ...decodeErrors];
  const windowRows = verdict.rows.map((r) => ({ output: r.output, pixelVerdict: r.pixelVerdict, bounds: r.window?.bounds ?? null,
    measured: r.window?.measured ?? null }));
  const report = { verdict: final, reasons, rows: verdict.rows, depth: o.depth, seconds: o.seconds,
    gate: o.gate ?? '1', tolerances: verdict.tolerances, bufferDepthTicks: bufferDepthTicks ?? null, window: evidence.window,
    before: evidence.before, after: evidence.after, shutdown: evidence.shutdown };
  writeFileSync(join(resolve(o.out), 'verdict.json'), `${JSON.stringify(report, null, 2)}\n`);
  console.log(JSON.stringify({ verdict: final, reasons, tolerances: verdict.tolerances, bufferDepthTicks: bufferDepthTicks ?? null,
    window: evidence.window, outputs: windowRows }, null, 2));
  return final === 'pass' ? 0 : final === 'fail' ? 1 : 2;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  main(process.argv.slice(2)).then((code) => process.exit(code), (e) => { console.error(e.stack ?? e.message); process.exit(1); });
}
