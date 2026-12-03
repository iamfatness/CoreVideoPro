// Per-output pixel judge for the macOS Program buffer (Stage 2, Task 2).
//
// An output is judged by what DECODES from its own pixels: the QA Program counter
// (COREVIDEO_QA_PROGRAM_COUNTER=1) paints the Program tick, so a missing, repeated
// or out-of-order identity in the file is a missing, repeated or out-of-order frame
// on that output. Counters in the snapshot are only RECONCILED with that evidence;
// they never stand in for it. An output whose counter cannot be read, or that has no
// pixel evidence at all, is `unverified`, never `pass`.
//
// Exit codes: 0 pass, 1 fail, 2 unverified.
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { startCore } from './core-harness.mjs';

const here = dirname(fileURLToPath(import.meta.url));
const DEFAULT_PERIOD_NS = 16_666_667;

// identities: array of integers, or null for a frame whose counter did not decode.
// ptsNs: presentation time of each frame, in nanoseconds (same length), or omitted.
export function judgeIdentities({ identities, ptsNs = [], step = 1, periodNs = DEFAULT_PERIOD_NS }) {
  let missing = 0, repeated = 0, reordered = 0, invalid = 0, ptsGaps = 0, readable = 0;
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
  const limit = 1.5 * periodNs * step;
  for (let i = 1; i < ptsNs.length; i += 1)
    if (Number.isFinite(ptsNs[i]) && Number.isFinite(ptsNs[i - 1]) && ptsNs[i] - ptsNs[i - 1] > limit) ptsGaps += 1;
  return { count: identities.length, readable, first, last, missing, repeated, reordered, invalid, ptsGaps };
}

const GROWTH_COUNTERS = ['underruns', 'deadlineMisses', 'overflows', 'outputSequenceGaps'];
const num = (v) => (typeof v === 'number' && Number.isFinite(v) ? v : null);
const rowFor = (node, output) => (Array.isArray(node?.outputs) ? node.outputs.find((r) => r?.id === output) : undefined);

export function judgeRun({ before, after, depth, outputs, pixels = {} }) {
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

  // 3-5. Per requested output.
  for (const output of outputs) {
    const pixel = pixels[output];
    const row = { output, verdict: 'pass', reasons: [], pixel: pixel ?? null };
    const f = (r) => { row.verdict = 'fail'; row.reasons.push(r); fail(`${output}: ${r}`); };
    const u = (r) => { if (row.verdict === 'pass') row.verdict = 'unverified'; row.reasons.push(r); unver(`${output}: ${r}`); };
    if (!pixel) {
      u('no pixel evidence');
    } else if (pixel.count === 0) {
      f('count 0');
    } else if (pixel.readable === 0) {
      u(`counter unreadable in all ${pixel.count} decoded frames`);
    } else {
      for (const k of ['missing', 'repeated', 'reordered', 'invalid', 'ptsGaps'])
        if (pixel[k] > 0) f(`${k} ${pixel[k]}`);
    }
    // 4/5. The ledger row, reconciled with the pixels.
    const afterRow = rowFor(after, output);
    if (!afterRow) {
      u('no ledger row in programBuffer.outputs');
    } else if (afterRow.completionEvidence === 'unverified' || num(afterRow.completed) === null) {
      u('ledger completion is unverified');
    } else if (pixel && pixel.count > 0) {
      const base = num(rowFor(before, output)?.completed) ?? 0;
      const delta = afterRow.completed - base;
      if (delta !== pixel.count) f(`ledger completed +${delta} but ${pixel.count} frames decoded`);
    }
    row.ledger = afterRow ?? null;
    rows.push(row);
  }
  return { verdict: failed ? 'fail' : unverified ? 'unverified' : 'pass', reasons, rows };
}

// ---- CLI ---------------------------------------------------------------------------

const WIRED = new Set(['recording']);

function parseArgs(argv) {
  const o = { seconds: 30, outputs: ['recording'] };
  for (let i = 0; i < argv.length; i += 2) {
    const k = argv[i], v = argv[i + 1];
    if (v === undefined) throw new Error(`missing value for ${k}`);
    if (k === '--build-dir') o.buildDir = v;
    else if (k === '--depth') o.depth = Number(v);
    else if (k === '--outputs') o.outputs = v.split(',').filter(Boolean);
    else if (k === '--seconds') o.seconds = Number(v);
    else if (k === '--out') o.out = v;
    else if (k === '--ffmpeg-bin-dir') o.ffmpegBinDir = v;
    else if (k === '--gate') o.gate = v;  // 1 (default) or 0: record with the buffer gate off (QA only)
    else throw new Error(`unknown option ${k}`);
  }
  if (!o.buildDir || !o.out) throw new Error('--build-dir and --out are required');
  if (![2, 3].includes(o.depth)) throw new Error('--depth must be 2 or 3');
  if (!(o.seconds >= 1 && o.seconds <= 600)) throw new Error('--seconds must be 1..600');
  const known = ['recording', 'srt', 'rtmp', 'hls', 'ndi', 'camera'];
  for (const out of o.outputs) if (!known.includes(out)) throw new Error(`unknown output ${out}`);
  return o;
}

function decodeRecording(file, { ffmpegBinDir }) {
  const bin = (n) => (ffmpegBinDir ? join(ffmpegBinDir, n) : n);
  // A file with no video stream at all (what a gated Mac recording is today: audio only)
  // recorded zero video frames: that is count 0, evidence of a failure, not a decode error.
  const probe = spawnSync(bin('ffprobe'), ['-v', 'error', '-select_streams', 'v', '-show_entries', 'stream=index', '-of', 'csv=p=0', file], { encoding: 'utf8' });
  if (probe.status === 0 && probe.stdout.trim() === '') return { result: judgeIdentities({ identities: [] }) };
  const dump = `${file}.samples.json`;
  const r = spawnSync('python3', [join(here, 'recording-pixel-verdict.py'), file, '--minimum-seconds', '1',
    '--ffmpeg', bin('ffmpeg'), '--ffprobe', bin('ffprobe'), '--frame-rate', 'any', '--dump-samples', dump], { encoding: 'utf8' });
  if (!existsSync(dump)) return { error: `decode failed: ${(r.stdout + r.stderr).slice(0, 400)}` };
  const { identities, ptsNs } = JSON.parse(readFileSync(dump, 'utf8'));
  return { result: judgeIdentities({ identities, ptsNs }) };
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
  const evidence = { before: null, after: null, recording: null };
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
      if (options.gate === '0') break;
      await sleep(250);
    }
    evidence.before = (await core.snapshot()).programBuffer;
    await core.sync([{ type: 'start-recording-session', sessionId: 'verdict' }], 60000);
    await sleep(options.seconds * 1000);
    await core.sync([{ type: 'stop-recording-session', reason: 'verdict complete' }], 60000);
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
  const o = parseArgs(argv);
  const unwired = o.outputs.filter((x) => !WIRED.has(x));
  const evidence = await runRecordingJudge(o);
  const pixels = {};
  const notes = [];
  if (o.outputs.includes('recording')) {
    const dir = resolve(o.out);
    const files = readdirSync(dir).filter((f) => f.endsWith('.mp4') && !f.includes('-iso')).map((f) => join(dir, f));
    if (!files.length) pixels.recording = { count: 0, readable: 0, first: null, last: null, missing: 0, repeated: 0, reordered: 0, invalid: 0, ptsGaps: 0 };
    else {
      const d = decodeRecording(files[0], o);
      if (d.error) notes.push(`recording: ${d.error}`); else pixels.recording = d.result;
    }
  }
  const verdict = judgeRun({ before: evidence.before ?? {}, after: evidence.after ?? {}, depth: o.depth, outputs: o.outputs, pixels });
  for (const x of unwired) { /* already unverified: no pixel result for it */ }
  verdict.reasons.push(...notes);
  const report = { verdict: verdict.verdict, reasons: verdict.reasons, rows: verdict.rows, depth: o.depth, seconds: o.seconds,
    gate: o.gate ?? '1', before: evidence.before, after: evidence.after, shutdown: evidence.shutdown };
  writeFileSync(join(resolve(o.out), 'verdict.json'), `${JSON.stringify(report, null, 2)}\n`);
  console.log(JSON.stringify({ verdict: verdict.verdict, reasons: verdict.reasons }, null, 2));
  return verdict.verdict === 'pass' ? 0 : verdict.verdict === 'fail' ? 1 : 2;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  main(process.argv.slice(2)).then((code) => process.exit(code), (e) => { console.error(e.message); process.exit(2); });
}
