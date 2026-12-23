// node --test test/pages/returns.test.js — #1538: the remote A1 meters CVP's return buses read-only.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { returnMeters, toView } from '../../public/map.js';

const RETURNS = [
  { busId: 'ret-1', mode: 'program-minus', levelDb: -3, muted: false, exclude: ['zoom:7'] },
  { busId: 'ret-2', mode: 'manual', levelDb: 0, muted: true, exclude: [] },
];

test('one row per return CVP reports, values from the meters frame, "not measured" stays null', () => {
  const meters = { buses: [
    { busId: 'master', peakDbfs: -6, lufsS: -16 },
    { busId: 'ret-1', peakDbfs: -9.5, rmsDbfs: -20, lufsM: -17, lufsS: -18.2, lufsI: null, truePeakDbfs: -8.9 },
    { busId: 'aux-1', peakDbfs: -3 },
  ] };
  const rows = returnMeters(RETURNS, meters);
  assert.deepEqual(rows.map(r => r.id), ['ret-1', 'ret-2']);
  assert.equal(rows[0].label, 'RET 1');
  assert.equal(rows[0].mode, 'Program −');
  assert.equal(rows[0].excluded, 1);
  assert.equal(rows[0].lufsS, -18.2);
  assert.equal(rows[0].truePeakDbfs, -8.9);
  assert.equal(rows[0].lufsI, null);
  assert.equal(rows[1].mode, 'Manual');
  assert.equal(rows[1].muted, true);
  assert.equal(rows[1].peakDbfs, null, 'not in the frame: not measured');
});

test('no meters frame and no returns are both handled; only ret-1..ret-4 are returns', () => {
  assert.deepEqual(returnMeters([], null), []);
  assert.deepEqual(returnMeters(undefined, undefined), []);
  assert.equal(returnMeters(RETURNS, null)[0].lufsS, null);
  assert.deepEqual(returnMeters([{ busId: 'ret-9' }, { busId: 'aux-1' }], null), []);
});

test('the state view carries state.audioReturns; an older CVP has none', () => {
  assert.deepEqual(toView({ audioReturns: RETURNS }).audio.returns.map(r => r.busId), ['ret-1', 'ret-2']);
  assert.deepEqual(toView({}).audio.returns, []);
});

test('the A1 page renders returns read-only: no action is sent from the Returns block', async () => {
  const js = (await readFile(new URL('../../public/a1.js', import.meta.url), 'utf8')).replace(/\r\n/g, '\n');
  const at = js.indexOf('function drawReturns'), body = js.slice(at, js.indexOf('\n}\n', at));
  assert.ok(at > 0);
  assert.ok(!/cmd\(|send\(/.test(body), 'read-only');
  assert.match(await readFile(new URL('../../public/a1.html', import.meta.url), 'utf8'), /id="returns"/);
});
