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

// identities: array of integers, or null for a frame whose counter did not decode.
// ptsNs: presentation time of each frame, in nanoseconds, one per identity, strictly
// increasing. A missing array, a null entry, a length that differs from `identities`, or
// a zero or backward step is a defect of the evidence and is counted in `ptsInvalid`
// (judgeRun fails on it); a frame that has no usable PTS cannot vouch for timing.
export function judgeIdentities({ identities, ptsNs, step = 1, periodNs = DEFAULT_PERIOD_NS }) {
  let missing = 0, repeated = 0, reordered = 0, invalid = 0, ptsGaps = 0, readable = 0, ptsInvalid = 0;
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
    const limit = 1.5 * periodNs * step;
    for (let i = 0; i < ptsNs.length; i += 1) {
      if (!Number.isFinite(ptsNs[i])) { ptsInvalid += 1; continue; }
      if (i === 0) continue;
      if (!Number.isFinite(ptsNs[i - 1])) continue;  // the null before it was already counted
      const delta = ptsNs[i] - ptsNs[i - 1];
      if (delta <= 0) ptsInvalid += 1;
      else if (delta > limit) ptsGaps += 1;
    }
  } else {
    ptsInvalid = identities.length;
  }
  return { count: identities.length, readable, first, last, missing, repeated, reordered, invalid, ptsGaps,
    ptsInvalid, ptsLengthMismatch, step };
}

// ---- The intended window --------------------------------------------------------------------
// Consecutive identities prove nothing about how MANY frames should exist: a file that lost
// its first or last second is perfectly consecutive. The expected window therefore comes from
// evidence the consumer does not write: the Program tick (`programFrame.programTick`, the
// render loop's slot) the core reports in its own snapshot just before and just after the
// recording start command, and just before and after the stop command. The file's first
// identity must fall near the start ticks, its last near the stop ticks, and the span between
// them must match.
//
// Tolerances, in Program ticks (1 tick = 1/60 s). MEASURED on this Mac (Apple Silicon, load about 2.4)
// with the buffer gate OFF (the unbuffered recording path; the gated path records no video until
// Task 8): five 8-second recordings made by this CLI, ticks read from the core's snapshot around
// each command. Observed: first identity - startAfter tick = 0..3, first - startBefore = 2..4,
// last - stopBefore = 0..1 (never below it), last - stopAfter = -3..-1. The constants carry
// headroom of about 3x over the largest observation and must be re-measured on a buffered file
// in Task 8 (a buffered recording lags delivery by the depth, which these do not yet model).
export const WINDOW_TOLERANCES = Object.freeze({
  // The snapshot reports the most recent frame; the render loop may advance between that read
  // and the command (or the command and the read). Observed need: 0 (first >= startBefore + 2).
  snapshotSkewTicks: 4,
  // From the start command returning to the first frame the writer accepts (writer startup).
  // Observed: 3 at most.
  startLatencyTicks: 10,
  // From the stop command being sent to the last frame the writer accepted before it closed
  // the video (frames already submitted drain, then finalize).
  // Observed: the last frame was never below the pre-stop tick (0..1 above it).
  stopLatencyTicks: 10,
});

const isTick = (v) => Number.isInteger(v) && v >= 0;
const windowComplete = (w) => !!w && ['startBefore', 'startAfter', 'stopBefore', 'stopAfter'].every((k) => isTick(w[k]));

function checkWindow(pixel, window, tolerances) {
  const { snapshotSkewTicks: skew, startLatencyTicks: startLat, stopLatencyTicks: stopLat } = tolerances;
  const step = pixel.step ?? 1;
  const problems = [];
  const firstLo = window.startBefore - skew, firstHi = window.startAfter + startLat;
  const lastLo = window.stopBefore - stopLat, lastHi = window.stopAfter + skew;
  if (pixel.first < firstLo || pixel.first > firstHi)
    problems.push(`first identity ${pixel.first} outside [${firstLo}, ${firstHi}] around the start tick ${window.startBefore}..${window.startAfter}`);
  if (pixel.last < lastLo || pixel.last > lastHi)
    problems.push(`last identity ${pixel.last} outside [${lastLo}, ${lastHi}] around the stop tick ${window.stopBefore}..${window.stopAfter}`);
  const span = (pixel.last - pixel.first) / step + 1;
  const spanLo = Math.ceil((lastLo - firstHi) / step) + 1, spanHi = Math.floor((lastHi - firstLo) / step) + 1;
  if (span < spanLo || span > spanHi) problems.push(`identity span ${span} outside [${spanLo}, ${spanHi}] for the window`);
  return problems;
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

export function judgeRun({ before, after, depth, outputs, pixels = {}, window, tolerances = WINDOW_TOLERANCES }) {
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
        if (pixel.readable === 0) {
          note('unverified', `counter unreadable in all ${pixel.count} decoded frames`);
        } else {
          for (const k of ['missing', 'repeated', 'reordered', 'invalid', 'ptsGaps'])
            if (pixel[k] > 0) note('fail', `${k} ${pixel[k]}`);
          // The window: the only bound on HOW MANY frames, independent of the consumer.
          if (!windowComplete(window)) note('unverified', 'window ticks unavailable (start/stop Program tick not read from the core)');
          else for (const problem of checkWindow(pixel, window, tolerances)) note('fail', problem);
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
    else if (k === '--outputs') o.outputs = v.split(',').filter(Boolean);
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
    if (!existsSync(dump)) return { error: `decode failed: ${String(r.stdout ?? '').concat(String(r.stderr ?? '')).slice(0, 400)}` };
    let verdict;
    try { verdict = JSON.parse(r.stdout); } catch { return { error: `decoder verdict unreadable: ${String(r.stdout).slice(0, 200)}` }; }
    const { identities, ptsNs } = JSON.parse(readFileSync(dump, 'utf8'));
    return { result: { ...judgeIdentities({ identities, ptsNs }),
      decoder: { complete: verdict.decoderComplete === true, errors: String(verdict.decoderErrors ?? '') } } };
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
  const tickOf = async () => {
    const t = (await core.snapshot())?.programFrame?.programTick;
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
      if (options.gate === '0' && isTick(snap?.programFrame?.programTick)) break;
      await sleep(250);
    }
    evidence.before = (await core.snapshot()).programBuffer;
    // The window evidence is read from the core's own snapshot around each command.
    evidence.window.startBefore = await tickOf();
    await core.sync([{ type: 'start-recording-session', sessionId: 'verdict' }], 60000);
    evidence.window.startAfter = await tickOf();
    await sleep(options.seconds * 1000);
    evidence.window.stopBefore = await tickOf();
    await core.sync([{ type: 'stop-recording-session', reason: 'verdict complete' }], 60000);
    evidence.window.stopAfter = await tickOf();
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
  const extra = [];
  if (o.outputs.includes('recording')) {
    const found = discoverProgramFiles(resolve(o.out), o.expectFiles);
    extra.push(...found.problems.map((p) => `recording: ${p}`));
    const results = [];
    if (!found.files.length && !found.problems.length)
      results.push({ ...judgeIdentities({ identities: [], ptsNs: [] }), decoder: { complete: true, errors: '' } });
    for (const file of found.files) {
      const d = decodeRecording(file, o);
      if (d.error) extra.push(`recording ${file}: ${d.error}`); else results.push(d.result);
    }
    if (results.length) pixels.recording = results.length === 1 ? results[0] : results;
  }
  const verdict = judgeRun({ before: evidence.before ?? {}, after: evidence.after ?? {}, depth: o.depth, outputs: o.outputs,
    pixels, window: evidence.window });
  let final = verdict.verdict;
  // File-discovery problems fail the run; decode errors on a file that exists leave it unverified.
  if (extra.some((r) => /Program files|undeclared|missing/.test(r))) final = 'fail';
  else if (extra.length && final === 'pass') final = 'unverified';
  const reasons = [...verdict.reasons, ...extra];
  const report = { verdict: final, reasons, rows: verdict.rows, depth: o.depth, seconds: o.seconds,
    gate: o.gate ?? '1', tolerances: verdict.tolerances, window: evidence.window, before: evidence.before,
    after: evidence.after, shutdown: evidence.shutdown };
  writeFileSync(join(resolve(o.out), 'verdict.json'), `${JSON.stringify(report, null, 2)}\n`);
  console.log(JSON.stringify({ verdict: final, reasons, tolerances: verdict.tolerances, window: evidence.window,
    pixelVerdicts: verdict.rows.map((r) => ({ output: r.output, pixelVerdict: r.pixelVerdict })) }, null, 2));
  return final === 'pass' ? 0 : final === 'fail' ? 1 : 2;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  main(process.argv.slice(2)).then((code) => process.exit(code), (e) => { console.error(e.stack ?? e.message); process.exit(1); });
}
