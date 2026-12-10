// Fixtures (both produced by the product, committed verbatim or derived by the stated command):
//  - fixtures/mac-program-buffer-snapshot.json: the `programBuffer` object of the core's own
//    snapshot (the object CoreStateCapture.cpp builds), taken from a real run of
//    native/build-metal/corevideo-native at repo commit 02356302 with
//      COREVIDEO_MAC_PROGRAM_BUFFER=1 COREVIDEO_QA_PROGRAM_COUNTER=1 COREVIDEO_PROGRAM_BUFFER_FRAMES=3
//      COREVIDEO_FAKE_ENGINE_FPS=60 (fake engine), by
//      node scripts/qa/mac-buffer-output-verdict.mjs --build-dir native/build-metal --depth 3 \
//           --outputs recording --seconds 6 --out <scratch>
//    and `after` copied out of <scratch>/verdict.json (the snapshot requested over the core's stdio
//    RPC after the recording stopped). No ledger rows: `outputs` does not exist before Task 7.
//  - fixtures/mac-program-buffer-recording-samples.json: {identities, ptsNs, window} of a REAL
//    recording. Produced by
//      node scripts/qa/mac-buffer-output-verdict.mjs --build-dir native/build-metal --depth 3 \
//           --outputs recording --seconds 8 --gate 0 --out <fresh scratch dir>
//    (QA switch on, buffer gate OFF: a gated recording holds no video until Task 8), then
//      python3 scripts/qa/recording-pixel-verdict.py <scratch>/verdict-program-0.mp4 \
//           --minimum-seconds 1 --frame-rate any --dump-samples <file>
//    `window` is the run's own verdict.json `window`: the Program tick the core reported in its
//    snapshot around the start and stop commands. It was read from `programFrame.programTick`,
//    which with the gate OFF is the frame just composited, i.e. the same value the judge now
//    reads from the top-level `compositedProgramTick` (review round 2); with the gate ON the
//    two differ (the old field is the delivered frame's tick, from a peek). The recording: h264 1920x1080, 481 frames,
//    identities 18..498 contiguous. Rebuilt in review round 1 from a fresh run (commit 5bf74621 + review fixes).
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { mkdtempSync, writeFileSync, mkdirSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { judgeIdentities, judgeRun, WINDOW_TOLERANCES, WINDOW_TOLERANCES_GATE_ON, BUFFER_DEPTH_TICKS, PROGRAM_FPS, DURATION_ERROR_MEASURED_MAX_NS, discoverProgramFiles, requireFreshDir,
  decodeRecording, finalVerdict, UsageError, main } from '../qa/mac-buffer-output-verdict.mjs';

const load = (name) => JSON.parse(readFileSync(new URL(`./fixtures/${name}`, import.meta.url), 'utf8'));
const fixture = load('mac-program-buffer-snapshot.json');
const real = load('mac-program-buffer-recording-samples.json');

test('fixture invariants (a stale fixture fails loudly)', () => {
  assert.equal(fixture.status, 'running');
  assert.equal(fixture.requestedFrames, fixture.activeFrames);
  assert.equal(typeof fixture.misses.hostSleep, 'number');
  assert.equal(real.identities.length, real.ptsNs.length);
  assert.ok(real.window && Number.isInteger(real.window.startBefore));
});

const seqPts = (n, period = 16_666_667) => Array.from({ length: n }, (_, i) => i * period);
const clean = { count: 60, readable: 60, first: 1, last: 60, missing: 0, repeated: 0, reordered: 0, invalid: 0, ptsGaps: 0 };
// seconds/bufferDepthTicks: what the CLI passes for a gate-off run of that length (the window
// checks need both; a test that omits a window gets `unverified` from the window rule as before).
const run = (over = {}) => judgeRun({ before: fixture, after: fixture, depth: fixture.requestedFrames, outputs: ['recording'], pixels: {},
  seconds: 1, bufferDepthTicks: BUFFER_DEPTH_TICKS.gateOff, ...over });
const withRow = (row, node = fixture) => ({ ...node, outputs: [{ id: 'recording', completed: 60, completionEvidence: 'export-complete', ...row }] });

test('identities: one gap, one repeat, one reorder are each counted once', () => {
  const r = judgeIdentities({ identities: [1, 2, 3, 5, 6, 6, 4], ptsNs: [0, 1, 2, 3, 4, 5, 6].map((i) => i * 16_666_667) });
  assert.deepEqual([r.count, r.first, r.last, r.missing, r.repeated, r.reordered, r.invalid], [7, 1, 4, 1, 1, 1, 0]);
});
test('a 30 fps stream expects every second identity', () => {
  const r = judgeIdentities({ identities: [2, 4, 6, 10, 11], ptsNs: [0, 1, 2, 4, 5].map((i) => i * 33_333_333), step: 2 });
  assert.deepEqual([r.missing, r.invalid], [1, 1]);
});
test('a PTS hole with consecutive identities is still a gap', () => {
  assert.equal(judgeIdentities({ identities: [1, 2, 3], ptsNs: [0, 16_666_667, 50_000_001] }).ptsGaps, 1);
});
test('an unreadable frame is invalid, and the pair across it is not double counted', () => {
  const r = judgeIdentities({ identities: [1, null, 3] });
  assert.deepEqual([r.invalid, r.missing, r.readable, r.count], [1, 0, 2, 3]);
});

test('counters that moved fail even when the pixels are clean', () => {
  const v = run({ after: { ...fixture, underruns: fixture.underruns + 1 }, pixels: { recording: clean } });
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons[0], /underruns \+1/);
});
test('each growth counter fails on its own', () => {
  for (const key of ['underruns', 'deadlineMisses', 'overflows', 'outputSequenceGaps']) {
    const v = run({ after: { ...fixture, [key]: fixture[key] + 2 }, outputs: [] });
    assert.equal(v.verdict, 'fail', key);
    assert.match(v.reasons.join(' '), new RegExp(`${key} \\+2`));
  }
});
test('a missing counter is a failure, never a zero', () => {
  const { underruns, ...rest } = fixture;
  assert.equal(run({ after: rest, outputs: [] }).verdict, 'fail');
});
test('an output with no pixel evidence is unverified, never pass', () => {
  assert.equal(run().verdict, 'unverified');
});
test('no pixel evidence stays unverified even when a measured ledger row exists', () => {
  const v = run({ before: withRow({ completed: 0 }), after: withRow({ completed: 60 }), pixels: {} });
  assert.equal(v.verdict, 'unverified');
  assert.match(v.reasons.join(' '), /no pixel evidence/);
});
test('status other than running fails', () => {
  assert.equal(run({ after: { ...fixture, status: 'failed' }, outputs: [] }).verdict, 'fail');
});
test('depth, active depth and generation mismatches fail', () => {
  assert.equal(run({ depth: 2, outputs: [] }).verdict, 'fail');
  assert.equal(run({ after: { ...fixture, activeFrames: 2 }, outputs: [] }).verdict, 'fail');
  assert.equal(run({ after: { ...fixture, generation: fixture.generation + 1 }, outputs: [] }).verdict, 'fail');
});

test('clean pixels with a measured ledger that agrees pass', () => {
  const v = run({ before: withRow({ completed: 0 }), after: withRow({ completed: 60 }), pixels: { recording: clean },
    window: { startBefore: 1, startAfter: 1, stopBefore: 60, stopAfter: 60 } });
  assert.equal(v.verdict, 'pass', v.reasons.join('; '));
});
test('clean pixels without a ledger row are unverified (before Task 7), not pass', () => {
  assert.equal(run({ pixels: { recording: clean } }).verdict, 'unverified');
});
test('a ledger that says completion is unverified keeps the output unverified', () => {
  const after = withRow({ completed: null, completionEvidence: 'unverified' });
  assert.equal(run({ after, pixels: { recording: clean } }).verdict, 'unverified');
});
test('a ledger completed delta that disagrees with the decoded count fails', () => {
  const v = run({ before: withRow({ completed: 0 }), after: withRow({ completed: 58 }), pixels: { recording: clean } });
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons.join(' '), /completed \+58 but 60 frames decoded/);
});
test('count 0 fails, whatever else is missing', () => {
  const v = run({ pixels: { recording: { ...clean, count: 0, readable: 0 } } });
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons.join(' '), /recording: count 0/);
});
test('an absent or unreadable counter is unverified, never pass and never a clean read', () => {
  const unreadable = judgeIdentities({ identities: Array(120).fill(null), ptsNs: seqPts(120) });
  assert.equal(unreadable.readable, 0);
  const v = run({ before: withRow({ completed: 0 }), after: withRow({ completed: 120 }), pixels: { recording: unreadable } });
  assert.equal(v.verdict, 'unverified');
  assert.match(v.reasons.join(' '), /counter unreadable/);
});
test('any missing, repeated, reordered, invalid or PTS-gapped frame fails that output', () => {
  for (const k of ['missing', 'repeated', 'reordered', 'invalid', 'ptsGaps']) {
    const v = run({ pixels: { recording: { ...clean, [k]: 1 } } });
    assert.equal(v.verdict, 'fail', k);
    assert.match(v.reasons.join(' '), new RegExp(`recording: ${k} 1`));
  }
});
test('fail outranks unverified', () => {
  const v = judgeRun({ before: fixture, after: fixture, depth: 3, outputs: ['recording', 'srt'],
    pixels: { recording: { ...clean, repeated: 1 } } });
  assert.equal(v.verdict, 'fail');
  assert.equal(v.rows.find((r) => r.output === 'srt').verdict, 'unverified');
});

test('a REAL recording decodes clean: 481 frames, contiguous, valid PTS, no PTS gap', () => {
  const r = judgeIdentities({ identities: real.identities, ptsNs: real.ptsNs });
  assert.deepEqual([r.count, r.readable, r.first, r.last, r.missing, r.repeated, r.reordered, r.invalid, r.ptsGaps, r.ptsInvalid, r.ptsLengthMismatch],
    [481, 481, 18, 498, 0, 0, 0, 0, 0, 0, false]);
});

// The ledger row below is hand-built in the Task 7 shape (plan: programBuffer.outputs[]); the
// product does not emit it yet. Everything else is the real recording and the real window.
// The real run was 8 s with the gate off (header): seconds 8, bufferDepthTicks 0.
const REAL_SECONDS = 8;
const realRun = (identities, ptsNs, over = {}) => {
  const pixel = { ...judgeIdentities({ identities, ptsNs }), decoder: { complete: true, errors: '' } };
  return judgeRun({ before: withRow({ completed: 0 }), after: withRow({ completed: pixel.count }), depth: 3,
    outputs: ['recording'], pixels: { recording: pixel }, window: real.window, seconds: REAL_SECONDS,
    bufferDepthTicks: BUFFER_DEPTH_TICKS.gateOff, ...over });
};
test('the REAL recording PASSES with its real start/stop window', () => {
  const v = realRun(real.identities, real.ptsNs);
  assert.equal(v.verdict, 'pass', v.reasons.join('; '));
  assert.equal(v.rows[0].pixelVerdict, 'pass');
});
test('the SAME real recording with its LAST 60 frames removed FAILS (consecutive, ledger agrees, short)', () => {
  const v = realRun(real.identities.slice(0, -60), real.ptsNs.slice(0, -60));
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons.join(' '), /last identity/);
});
test('the SAME real recording with its FIRST 60 frames removed FAILS', () => {
  const v = realRun(real.identities.slice(60), real.ptsNs.slice(60));
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons.join(' '), /first identity/);
});
test('the real recording\'s PTS spacing is recorded and stays inside the unchanged limit (headroom is one 1/600 s quantum)', () => {
  const d = real.ptsNs.slice(1).map((p, i) => (p - real.ptsNs[i]) / 1e6);
  assert.ok(Math.min(...d) >= 10 - 1e-6);
  assert.ok(Math.max(...d) <= 23.34, `max spacing ${Math.max(...d)} ms against the 25 ms limit`);
});
test('the same real recording with a frame deleted, one repeated and two swapped reports each from the pixels', () => {
  const ids = [...real.identities], pts = [...real.ptsNs];
  ids.splice(100, 1); pts.splice(100, 1);                    // a missing frame
  ids.splice(200, 0, ids[200]); pts.splice(200, 0, pts[200]);  // a repeated frame
  [ids[250], ids[251]] = [ids[251], ids[250]];                // an out-of-order pair
  const r = judgeIdentities({ identities: ids, ptsNs: pts });
  assert.equal(r.missing >= 1, true);
  assert.equal(r.repeated, 1);
  assert.equal(r.reordered >= 1, true);
  assert.equal(judgeRun({ before: fixture, after: fixture, depth: 3, outputs: ['recording'], pixels: { recording: r } }).verdict, 'fail');
});
test('a real recording whose middle 100 ms is gone shows a PTS gap with consecutive identities', () => {
  const ids = real.identities.slice(), pts = real.ptsNs.map((p, i) => (i >= 150 ? p + 100_000_000 : p));
  assert.equal(judgeIdentities({ identities: ids, ptsNs: pts }).ptsGaps, 1);
});

// ---- Review round 1 ---------------------------------------------------------------------------

const T = WINDOW_TOLERANCES;
// A 30 s run: record start at tick 1000, stop at tick 2800 (1800 ticks = 30 s at 60 Hz).
const window30 = { startBefore: 1000, startAfter: 1001, stopBefore: 2800, stopAfter: 2801 };
const fileOf = (first, last, over = {}) => {
  const ids = Array.from({ length: last - first + 1 }, (_, i) => first + i);
  return { ...judgeIdentities({ identities: ids, ptsNs: seqPts(ids.length) }), ...over };
};
const ledgerFor = (n) => ({ before: withRow({ completed: 0 }), after: withRow({ completed: n }) });
const judgeWindow = (pixel, window = window30) =>
  run({ ...ledgerFor(pixel.count), pixels: { recording: pixel }, window, seconds: 30 });

test('WRONG PASS 1: a 30 s run that recorded 60 consecutive frames, with an agreeing ledger, fails', () => {
  const v = judgeWindow(fileOf(1002, 1061));
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons.join(' '), /last identity 1061 .*stop ticks/);
});
test('losing the first second, or the last second, of a full run fails; the full run passes', () => {
  assert.equal(judgeWindow(fileOf(1002, 2800)).verdict, 'pass');
  assert.equal(judgeWindow(fileOf(1062, 2800)).verdict, 'fail');   // first 60 frames lost
  assert.equal(judgeWindow(fileOf(1002, 2740)).verdict, 'fail');   // last 60 frames lost
});
test('a file that runs far past the stop tick fails', () => {
  const pixel = fileOf(1002, 2800);
  assert.equal(judgeWindow(pixel).verdict, 'pass');
  assert.equal(judgeWindow(fileOf(1002, 2801 + T.stopSlackTicks + 50)).verdict, 'fail');
});
test('without start/stop ticks the output is unverified, never pass', () => {
  for (const w of [null, { ...window30, startAfter: null }, { ...window30, stopBefore: undefined }, {}]) {
    const v = judgeWindow(fileOf(1002, 2800), w);
    assert.equal(v.verdict, 'unverified', JSON.stringify(w));
    assert.match(v.reasons.join(' '), /window ticks unavailable/);
  }
});
test('the tolerances are named constants and are carried in the verdict', () => {
  assert.deepEqual(Object.keys(T).sort(), ['clockMarginTicks', 'countMarginTicks', 'declaredSecondsMarginTicks', 'elapsedClockMarginTicks',
    'endSkewTicks', 'startSlackTicks', 'stopSlackTicks']);
  for (const k of Object.keys(T)) assert.equal(Number.isInteger(T[k]) && T[k] >= 0, true, k);
  assert.deepEqual(judgeWindow(fileOf(1002, 2800)).tolerances, T);
});
test('a 30 fps stream (step 2) is bounded by the same window in stride units', () => {
  const ids = Array.from({ length: 900 }, (_, i) => 1002 + 2 * i);
  const pixel = judgeIdentities({ identities: ids, ptsNs: seqPts(900, 33_333_334), step: 2 });
  const v = run({ ...ledgerFor(900), pixels: { recording: { ...pixel, step: 2 } }, window: window30, seconds: 30 });
  assert.equal(v.verdict, 'pass', v.reasons.join('; '));
  const shortIds = ids.slice(0, 450);
  const short = judgeIdentities({ identities: shortIds, ptsNs: seqPts(450, 33_333_334), step: 2 });
  assert.equal(run({ ...ledgerFor(450), pixels: { recording: { ...short, step: 2 } }, window: window30, seconds: 30 }).verdict, 'fail');
});

test('PTS: null, missing, mismatched, equal and backward timestamps all fail', () => {
  const ids = [1, 2, 3, 4];
  const bad = {
    'all null': judgeIdentities({ identities: ids, ptsNs: [null, null, null, null] }),
    'missing ptsNs': judgeIdentities({ identities: ids }),
    'one null': judgeIdentities({ identities: ids, ptsNs: [0, 1e7, null, 3e7] }),
    'length mismatch': judgeIdentities({ identities: ids, ptsNs: [0, 1e7, 2e7] }),
    'all equal': judgeIdentities({ identities: ids, ptsNs: [5, 5, 5, 5] }),
    'backward': judgeIdentities({ identities: ids, ptsNs: [0, 2e7, 1e7, 3e7] }),
  };
  for (const [name, pixel] of Object.entries(bad)) {
    const v = run({ pixels: { recording: pixel } });
    assert.equal(v.verdict, 'fail', name);
    assert.match(v.reasons.join(' '), /pts/i, name);
  }
  assert.equal(judgeIdentities({ identities: ids, ptsNs: seqPts(4) }).ptsInvalid, 0);
});

test('decoder errors and an incomplete decode fail; nothing decoded at all is unverified', () => {
  const ok = { ...clean, decoder: { complete: true, errors: '' } };
  assert.equal(run({ ...ledgerFor(60), pixels: { recording: ok }, window: undefined }).verdict, 'unverified'); // no window
  const withWindow = (pixel) => run({ ...ledgerFor(pixel.count), pixels: { recording: pixel }, window: { startBefore: 1, startAfter: 1, stopBefore: 60, stopAfter: 60 } });
  assert.equal(withWindow(ok).verdict, 'pass');
  const err = withWindow({ ...ok, decoder: { complete: true, errors: 'Invalid NAL unit size' } });
  assert.equal(err.verdict, 'fail');
  assert.match(err.reasons.join(' '), /decoder error/);
  assert.equal(withWindow({ ...ok, decoder: { complete: false, errors: '' } }).verdict, 'fail');
  const nothing = withWindow({ ...ok, count: 0, readable: 0, decoder: { complete: false, errors: 'moov atom not found' } });
  assert.equal(nothing.verdict, 'unverified');
});

test('an unknown ledger row shape fails loudly instead of reading as unverified', () => {
  for (const row of [{ id: 'recording', completed: '60', completionEvidence: 'export-complete' },
                     { id: 'recording', completed: 60 },
                     { id: 'recording', completed: 60, completionEvidence: 7 }]) {
    const v = run({ before: withRow({ completed: 0 }), after: { ...fixture, outputs: [row] }, pixels: { recording: clean } });
    assert.equal(v.verdict, 'fail', JSON.stringify(row));
    assert.match(v.reasons.join(' '), /unknown ledger row shape/);
  }
  const v = run({ after: { ...fixture, outputs: { recording: {} } }, pixels: { recording: clean } });
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons.join(' '), /unknown ledger row shape/);
});

test('--out must be fresh: a non-empty directory is refused as a usage error', () => {
  const dir = mkdtempSync(join(tmpdir(), 'verdict-out-'));
  assert.doesNotThrow(() => requireFreshDir(dir));
  assert.doesNotThrow(() => requireFreshDir(join(dir, 'does-not-exist-yet')));
  writeFileSync(join(dir, 'stale-program-0.mp4'), 'x');
  assert.throws(() => requireFreshDir(dir), UsageError);
});

test('more than one Program file fails unless the run declares the expected files; declared files are all judged', () => {
  const dir = mkdtempSync(join(tmpdir(), 'verdict-files-'));
  for (const f of ['a-program-0.mp4', 'a-program-1.mp4', 'a-iso-zoom1-0.mp4', 'note.txt']) writeFileSync(join(dir, f), 'x');
  const undeclared = discoverProgramFiles(dir, null);
  assert.equal(undeclared.problems.length, 1);
  assert.match(undeclared.problems[0], /2 Program files/);
  const declared = discoverProgramFiles(dir, ['a-program-0.mp4', 'a-program-1.mp4']);
  assert.deepEqual(declared.problems, []);
  assert.deepEqual(declared.files.map((f) => f.split('/').pop()).sort(), ['a-program-0.mp4', 'a-program-1.mp4']);
  assert.match(discoverProgramFiles(dir, ['a-program-0.mp4']).problems.join(' '), /undeclared/);
  assert.match(discoverProgramFiles(dir, ['a-program-0.mp4', 'a-program-1.mp4', 'gone.mp4']).problems.join(' '), /missing/);
  const empty = mkdtempSync(join(tmpdir(), 'verdict-none-'));
  assert.deepEqual(discoverProgramFiles(empty, null), { files: [], problems: [] });
});

test('a stale <file>.samples.json is never read: a decode that wrote nothing is an error, not the old dump', () => {
  const dir = mkdtempSync(join(tmpdir(), 'verdict-stale-'));
  const file = join(dir, 'x-program-0.mp4');
  writeFileSync(file, 'x');
  writeFileSync(`${file}.samples.json`, JSON.stringify({ identities: [1, 2, 3], ptsNs: [1, 2, 3] }));
  const fakeSpawn = () => ({ status: 1, stdout: '{"recordedPixelContinuityPassed": false, "error": "boom"}', stderr: '' });
  const r = decodeRecording(file, {}, { spawn: fakeSpawn });
  assert.equal(r.result, undefined);
  assert.match(r.error, /decoder refused the file: boom/);
  const silent = () => ({ status: 1, stdout: '', stderr: 'Traceback' });
  const r2 = decodeRecording(file, {}, { spawn: silent });
  assert.equal(r2.result, undefined);
  assert.match(r2.error, /decode failed/);
});

test('bad or refused command lines exit 64 (usage), distinct from pass 0, fail 1 and unverified 2; nothing is run', async () => {
  const quiet = async (argv) => { const e = console.error; console.error = () => {}; try { return await main(argv); } finally { console.error = e; } };
  assert.equal(await quiet(['--bogus', 'x']), 64);
  assert.equal(await quiet(['--build-dir', '/nonexistent']), 64);
  assert.equal(await quiet(['--build-dir', '/x', '--depth', '4', '--out', join(tmpdir(), 'never-created-x')]), 64);
  const dirty = mkdtempSync(join(tmpdir(), 'verdict-dirty-'));
  writeFileSync(join(dirty, 'old-program-0.mp4'), 'x');
  assert.equal(await quiet(['--build-dir', '/x', '--depth', '3', '--out', dirty]), 64);
});

// ---- Review round 2 ---------------------------------------------------------------------------
// Every case below is derived from the REAL sample dump (identities 18..498, window start 16..17,
// stop 498..501, 8 s, gate off); nothing is re-recorded. Each was a wrong PASS before round 2
// (reproduced by the reviewer's probe on commit edebe641).

const ids = real.identities, pts = real.ptsNs;
const dropLast = (k) => realRun(ids.slice(0, -k), pts.slice(0, -k));
const dropFirst = (k) => realRun(ids.slice(k), pts.slice(k));

test('R2: the intact real recording passes and its verdict prints every bound and measured value', () => {
  const v = realRun(ids, pts);
  assert.equal(v.verdict, 'pass', v.reasons.join('; '));
  const w = v.rows[0].window;
  for (const k of ['firstLo', 'firstHi', 'lastLo', 'lastHi', 'minCount', 'expectedTicks', 'bufferDepthTicks'])
    assert.equal(Number.isInteger(w.bounds[k]), true, k);
  assert.deepEqual(w.measured, { first: 18, last: 498, count: 481, span: 481, firstMinusStartBefore: 2, firstMinusStartAfter: 1,
    lastMinusStopBefore: 0, lastMinusStopAfter: -3, windowTicks: 481, windowMinusExpected: 1, countMinusWindow: 0, ptsDurationErrorMs: -3.333 });
});

test('R2 defect 1: frames lost at the END fail (last 2, 10, 60 removed)', () => {
  for (const k of [2, 10, 60]) {
    const v = dropLast(k);
    assert.equal(v.verdict, 'fail', `last ${k} removed`);
    assert.match(v.reasons.join(' '), /last identity/, `last ${k} removed`);
  }
});

// The end bound allows exactly ONE composite in flight (endSkewTicks 1). Evidence: a second REAL,
// intact recording from the round-2 measurement (run 2 of 12, same command as the main fixture),
// identities 19..498 contiguous, stopBefore 499: it ended one tick before the pre-stop tick because
// the video-output worker submits a composite after the render tick that made it. The main
// fixture with only its last frame removed has the same offsets as that real file
// (first - startAfter 1, last - stopBefore -1, count - window -1), so no bound built from these
// four ticks can fail one without failing the other. Both pass; losing a second frame fails.
const early = load('mac-program-buffer-recording-samples-ends-early.json');
test('R2: a REAL intact file that ends one tick before stopBefore passes; the main fixture minus its last frame has the same shape', () => {
  const r = judgeIdentities({ identities: early.identities, ptsNs: early.ptsNs });
  assert.deepEqual([r.count, r.first, r.last, r.missing, r.ptsInvalid, r.ptsShort, r.ptsGaps], [480, 19, 498, 0, 0, 0, 0]);
  const v = realRun(early.identities, early.ptsNs, { window: early.window });
  assert.equal(v.verdict, 'pass', v.reasons.join('; '));
  const m = v.rows[0].window.measured;
  const one = dropLast(1);
  assert.equal(one.verdict, 'pass', one.reasons.join('; '));
  const n = one.rows[0].window.measured;
  for (const k of ['firstMinusStartAfter', 'lastMinusStopBefore', 'countMinusWindow']) assert.equal(n[k], m[k], k);
  assert.equal(realRun(early.identities.slice(0, -1), early.ptsNs.slice(0, -1), { window: early.window }).verdict, 'fail');
});

test('R2 defect 3: frames lost at the START beyond the measured start slack fail', () => {
  // first - startAfter is 1 in this file; one more frame than the slack allows puts it out.
  const k0 = T.startSlackTicks - (ids[0] - real.window.startAfter) + 1;
  assert.ok(k0 >= 1 && k0 <= 4, `first out-of-slack drop is ${k0}`);
  for (const k of [k0, k0 + 1, k0 + 5, 60]) {
    const v = dropFirst(k);
    assert.equal(v.verdict, 'fail', `first ${k} removed`);
    assert.match(v.reasons.join(' '), /first identity/, `first ${k} removed`);
  }
});

test('R2 defect 2: loss at BOTH ends fails (first 8 + last 10 = 300 ms)', () => {
  const v = realRun(ids.slice(8, -10), pts.slice(8, -10));
  assert.equal(v.verdict, 'fail');
});

test('R2 defect 2: the count check is not derived from the end bounds (it fails on its own)', () => {
  // Loose end bounds that both admit first 3 + last 3 removed; only the count rule is left.
  const loose = { startSlackTicks: 10, endSkewTicks: 5, stopSlackTicks: 0, countMarginTicks: 0, clockMarginTicks: 5 };
  const v = realRun(ids.slice(3, -3), pts.slice(3, -3), { tolerances: loose });
  assert.equal(v.verdict, 'fail');
  assert.doesNotMatch(v.reasons.join(' '), /first identity|last identity/);
  assert.match(v.reasons.join(' '), /frame count 475 below 481/);
});

test('R2: count must equal the identity span exactly (consecutiveness implies it; asserted anyway)', () => {
  const pixel = { ...judgeIdentities({ identities: ids, ptsNs: pts }), decoder: { complete: true, errors: '' }, count: 482 };
  const v = judgeRun({ before: withRow({ completed: 0 }), after: withRow({ completed: 482 }), depth: 3, outputs: ['recording'],
    pixels: { recording: pixel }, window: real.window, seconds: REAL_SECONDS, bufferDepthTicks: 0 });
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons.join(' '), /count 482 is not the identity span 481/);
});

test('R2 defect 4: frozen ticks never pass (all four equal, tiny file and the real file)', () => {
  const X = 100;
  const tiny = Array.from({ length: 8 }, (_, i) => X - 3 + i);
  for (const [i, p, w] of [[tiny, seqPts(8), { startBefore: X, startAfter: X, stopBefore: X, stopAfter: X }],
                           [ids, pts, { startBefore: 498, startAfter: 498, stopBefore: 498, stopAfter: 498 }]]) {
    const v = realRun(i, p, { window: w });
    assert.notEqual(v.verdict, 'pass');
    assert.equal(v.verdict, 'unverified');
    assert.match(v.reasons.join(' '), /clock evidence is not credible/);
  }
});

test('R2: out-of-order ticks, or a window that does not match the run length, are not credible', () => {
  const W = real.window;
  for (const w of [{ ...W, startAfter: W.startBefore - 1 }, { ...W, stopBefore: W.startAfter }, { ...W, stopAfter: W.stopBefore - 1 },
                   { startBefore: 500, startAfter: 16, stopBefore: 17, stopAfter: 16 },
                   { ...W, stopBefore: W.startAfter + REAL_SECONDS * PROGRAM_FPS + T.clockMarginTicks + 1, stopAfter: 10_000 },
                   { ...W, stopBefore: W.startAfter + REAL_SECONDS * PROGRAM_FPS - T.clockMarginTicks - 1 }]) {
    const v = realRun(ids, pts, { window: w });
    assert.equal(v.verdict, 'unverified', JSON.stringify(w));
    assert.match(v.reasons.join(' '), /clock evidence is not credible/, JSON.stringify(w));
  }
  assert.equal(realRun(ids, pts, { seconds: undefined }).verdict, 'unverified');
});

test('R2: bufferDepthTicks is an explicit, separate term: undeclared is unverified, and it shifts every bound', () => {
  const missing = realRun(ids, pts, { bufferDepthTicks: undefined });
  assert.equal(missing.verdict, 'unverified');
  assert.match(missing.reasons.join(' '), /bufferDepthTicks/);
  const b0 = realRun(ids, pts).rows[0].window.bounds;
  const b3 = realRun(ids, pts, { bufferDepthTicks: 3 }).rows[0].window.bounds;
  for (const k of ['firstLo', 'firstHi', 'lastLo', 'lastHi']) assert.equal(b3[k], b0[k] - 3, k);
  assert.equal(BUFFER_DEPTH_TICKS.gateOff, 0);
  // Task 8 review round 1: a gated recording is its take's composed slots (lag 0).
  assert.equal(BUFFER_DEPTH_TICKS.gateOn, 0);
});

test('Task 8 round 1: gate on, the Stop drain leaves no end skew, so a file missing only its last frame fails', () => {
  assert.equal(WINDOW_TOLERANCES_GATE_ON.endSkewTicks, 0);
  for (const k of Object.keys(WINDOW_TOLERANCES)) if (k !== 'endSkewTicks') assert.equal(WINDOW_TOLERANCES_GATE_ON[k], WINDOW_TOLERANCES[k], k);
  const short = real.identities.slice(0, -1);
  const shortPts = real.ptsNs.slice(0, -1);
  const gateOff = realRun(short, shortPts);
  const gateOn = realRun(short, shortPts, { tolerances: WINDOW_TOLERANCES_GATE_ON, bufferDepthTicks: BUFFER_DEPTH_TICKS.gateOn });
  assert.equal(gateOn.verdict, 'fail', 'gate on: the last composed frame must be in the file');
  assert.match(gateOn.reasons.join(' '), /last/);
  assert.notEqual(gateOff.verdict, 'fail', 'gate off keeps its one-frame end skew (unchanged)');
});

test('R2 defect 6: PTS has a lower bound (a file spaced at 120 fps fails); the upper limit is unchanged', () => {
  const v = realRun(ids, ids.map((_, i) => i * 8_333_333));
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons.join(' '), /pts spacing below half a period/);
  const P = 16_666_667;
  assert.equal(judgeIdentities({ identities: [1, 2], ptsNs: [0, Math.ceil(0.5 * P)] }).ptsShort, 0);
  assert.equal(judgeIdentities({ identities: [1, 2], ptsNs: [0, Math.ceil(0.5 * P) - 1] }).ptsShort, 1);
  assert.equal(judgeIdentities({ identities: [1, 2], ptsNs: [0, Math.floor(1.5 * P)] }).ptsGaps, 0);
  assert.equal(judgeIdentities({ identities: [1, 2], ptsNs: [0, Math.floor(1.5 * P) + 2] }).ptsGaps, 1);
});

test('R2 defect 5: a run that judged no output is never pass; an empty or unknown --outputs list is a usage error', async () => {
  const v = judgeRun({ before: fixture, after: fixture, depth: 3, outputs: [], pixels: {}, window: real.window, seconds: 8, bufferDepthTicks: 0 });
  assert.notEqual(v.verdict, 'pass');
  assert.match(v.reasons.join(' '), /no output was judged/);
  const quiet = async (argv) => { const e = console.error; console.error = () => {}; try { return await main(argv); } finally { console.error = e; } };
  const base = ['--build-dir', '/x', '--depth', '3', '--out', join(tmpdir(), 'never-created-r2')];
  for (const outputs of [',', '', ',,', 'bogus', 'recording,bogus']) assert.equal(await quiet([...base, '--outputs', outputs]), 64, outputs);
});

test('R2 defect 7: a counter layout flip reported by the decoder fails the output', () => {
  const pixel = { ...judgeIdentities({ identities: ids, ptsNs: pts }), decoder: { complete: true, errors: '', layoutFlips: 1, counterLayout: 'scaled' } };
  const v = judgeRun({ before: withRow({ completed: 0 }), after: withRow({ completed: pixel.count }), depth: 3, outputs: ['recording'],
    pixels: { recording: pixel }, window: real.window, seconds: 8, bufferDepthTicks: 0 });
  assert.equal(v.verdict, 'fail');
  assert.match(v.reasons.join(' '), /counter layout changed in 1 frame/);
});

test('R2 defect 9: a decode error is classified by where it came from, never by a word in its text', () => {
  // Real decoder error forms that contain "missing"/"Missing" (ffmpeg h264 and the python judge).
  for (const text of ['decoder refused the file: Missing recording time base',
                      'decode failed: [h264 @ 0x1] missing picture in access unit with size 4']) {
    assert.equal(finalVerdict('pass', { discoveryProblems: [], decodeErrors: [text] }), 'unverified', text);
  }
  assert.equal(finalVerdict('pass', { discoveryProblems: ['declared file a.mp4 is missing'], decodeErrors: [] }), 'fail');
  assert.equal(finalVerdict('pass', { discoveryProblems: [], decodeErrors: [] }), 'pass');
  assert.equal(finalVerdict('fail', { discoveryProblems: [], decodeErrors: ['x'] }), 'fail');
});

test('R2 defect 9: the python judge\'s own error JSON is surfaced as a decoder refusal', () => {
  const dir = mkdtempSync(join(tmpdir(), 'verdict-pyerr-'));
  const file = join(dir, 'x-program-0.mp4');
  writeFileSync(file, 'x');
  const fakeSpawn = (bin) => (String(bin).endsWith('ffprobe') ? { status: 0, stdout: '0\n', stderr: '' }
    : { status: 2, stdout: '{"recordedPixelContinuityPassed": false, "error": "Missing recording time base"}\n', stderr: '' });
  const r = decodeRecording(file, {}, { spawn: fakeSpawn });
  assert.equal(r.result, undefined);
  assert.equal(r.error, 'decoder refused the file: Missing recording time base');
});

// ---- Review round 3 ---------------------------------------------------------------------------

test('R3 defect 1: total duration is checked: the real identities retimed to 100 fps or 48 fps fail; both real files pass', () => {
  const us = (x) => Math.round(x / 1000) * 1000;
  for (const fps of [100, 48]) {
    const v = realRun(ids, ids.map((_, i) => us(i * 1e9 / fps)));
    assert.equal(v.verdict, 'fail', `${fps} fps`);
    assert.match(v.reasons.join(' '), /pts duration/, `${fps} fps`);
  }
  assert.equal(realRun(ids, pts).verdict, 'pass');
  assert.equal(realRun(early.identities, early.ptsNs, { window: early.window }).verdict, 'pass');
  const r = judgeIdentities({ identities: ids, ptsNs: pts });
  assert.equal(Math.round(r.ptsDurationErrorNs / 1e6), -3);
  assert.equal(r.ptsDurationBad, false);
  assert.equal(DURATION_ERROR_MEASURED_MAX_NS, 5_000_000);
  // The bound is the measured max plus one period (per step).
  const P = 16_666_667, bound = DURATION_ERROR_MEASURED_MAX_NS + P;
  assert.equal(judgeIdentities({ identities: [1, 2, 3], ptsNs: [0, P, 2 * P + bound - 1] }).ptsDurationBad, false);
  assert.equal(judgeIdentities({ identities: [1, 2, 3], ptsNs: [0, P, 2 * P + bound + 1] }).ptsDurationBad, true);
});

test('R3 defect 2: the tick window is compared with the MEASURED elapsed time when the harness gives it', () => {
  const W = real.window, F = PROGRAM_FPS;
  const elapsedFor = (ticks) => Math.round(ticks * 1e9 / F);
  // Timer overshoot: the window ran 483 ticks for a declared 8 s. Against the declared seconds
  // that is 3 over (not credible); against the measured elapsed time it is exact.
  const over = { ...W, stopBefore: W.startAfter + 483, stopAfter: W.startAfter + 485 };
  assert.equal(realRun(ids, pts, { window: over }).verdict, 'unverified');
  const measured = realRun(ids, pts, { window: { ...over, elapsedNs: elapsedFor(483) } });
  assert.doesNotMatch(measured.reasons.join(' '), /clock evidence/);
  assert.match(measured.reasons.join(' '), /last identity/);  // the file really is short for that window
  // The real window with its own elapsed time passes, and the bounds say which clock was used.
  const ok = realRun(ids, pts, { window: { ...W, elapsedNs: elapsedFor(481) } });
  assert.equal(ok.verdict, 'pass', ok.reasons.join('; '));
  assert.equal(ok.rows[0].window.bounds.clock, 'elapsed');
  assert.equal(realRun(ids, pts).rows[0].window.bounds.clock, 'declared');
  // Ticks that disagree with the measured time are not credible.
  const off = W.stopBefore - W.startAfter + T.elapsedClockMarginTicks + 1;
  const bad = realRun(ids, pts, { window: { ...W, elapsedNs: elapsedFor(off) } });
  assert.equal(bad.verdict, 'unverified');
  assert.match(bad.reasons.join(' '), /clock evidence is not credible/);
  // The declared seconds stay a coarse sanity bound, and frozen ticks are still refused.
  const halfW = { ...W, stopBefore: W.startAfter + 240, stopAfter: W.startAfter + 242, elapsedNs: elapsedFor(240) };
  assert.equal(realRun(ids.slice(0, 240), pts.slice(0, 240), { window: halfW }).verdict, 'unverified');
  const frozen = { startBefore: 100, startAfter: 100, stopBefore: 100, stopAfter: 100, elapsedNs: 8e9 };
  assert.equal(realRun(ids, pts, { window: frozen }).verdict, 'unverified');
});
