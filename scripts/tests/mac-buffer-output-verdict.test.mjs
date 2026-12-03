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
//  - fixtures/mac-program-buffer-recording-samples.json: {identities, ptsNs} of a REAL recording
//    made by the same core with the QA switch on and the buffer gate OFF (a gated recording holds
//    no video until Task 8), decoded by
//      python3 scripts/qa/recording-pixel-verdict.py <recording.mp4> --minimum-seconds 1 \
//           --frame-rate any --dump-samples <file>
//    The recording: h264 1920x1080, 353 frames, identities 6..358 contiguous.
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { judgeIdentities, judgeRun } from '../qa/mac-buffer-output-verdict.mjs';

const load = (name) => JSON.parse(readFileSync(new URL(`./fixtures/${name}`, import.meta.url), 'utf8'));
const fixture = load('mac-program-buffer-snapshot.json');
const real = load('mac-program-buffer-recording-samples.json');

test('fixture invariants (a stale fixture fails loudly)', () => {
  assert.equal(fixture.status, 'running');
  assert.equal(fixture.requestedFrames, fixture.activeFrames);
  assert.equal(typeof fixture.misses.hostSleep, 'number');
  assert.equal(real.identities.length, real.ptsNs.length);
});

const clean = { count: 60, readable: 60, first: 1, last: 60, missing: 0, repeated: 0, reordered: 0, invalid: 0, ptsGaps: 0 };
const run = (over = {}) => judgeRun({ before: fixture, after: fixture, depth: fixture.requestedFrames, outputs: ['recording'], pixels: {}, ...over });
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
  const v = run({ before: withRow({ completed: 0 }), after: withRow({ completed: 60 }), pixels: { recording: clean } });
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
  const unreadable = judgeIdentities({ identities: Array(120).fill(null) });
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

test('a REAL recording decodes clean: 353 frames, contiguous, no PTS gap', () => {
  const r = judgeIdentities({ identities: real.identities, ptsNs: real.ptsNs });
  assert.deepEqual([r.count, r.readable, r.first, r.last, r.missing, r.repeated, r.reordered, r.invalid, r.ptsGaps],
    [353, 353, 6, 358, 0, 0, 0, 0, 0]);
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
