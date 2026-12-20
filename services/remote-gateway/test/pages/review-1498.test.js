// node --test test/pages/review-1498.test.js — review findings on #1498 (rehearsal page fixes).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { leaseNote, runLeaseAction } from '../../public/client.js';
import { toView, monitorPickerEnabled, listenGain } from '../../public/map.js';
import { DemoTransport } from '../../public/transport-demo.js';
import { Redraw } from '../../public/redraw.js';
import { sceneSig, stripSig } from '../../public/sigs.js';

test('demo: CVP publishes the remote monitor (rmon), and the demo A1 drives it, never the desk monitor', () => {
  const t = new DemoTransport({ role: 'a1' });
  assert.ok(t.state.remoteMonitor, 'demo state carries remoteMonitor');
  const before = JSON.stringify(t.state.audioMonitor);
  assert.equal(t._invoke('audio.monitor.source.set', { source: 'pfl:dev' }).ok, true);
  assert.equal(t.state.remoteMonitor.source, 'pfl:dev');
  assert.equal(JSON.stringify(t.state.audioMonitor), before, 'the local monitor is untouched');
  const v = toView(t.state);
  assert.equal(v.audio.pfl, true); assert.equal(v.audio.monitor.source, 'pfl:dev');
  t.close(); t.chan?.close();
});

test('monitor source buttons are enabled only when CVP reports rmon (like PFL)', () => {
  assert.equal(monitorPickerEnabled(toView({ remoteMonitor: { busId: 'rmon', source: 'pgm' } }), { pfl: false }), true);
  assert.equal(monitorPickerEnabled(toView({ audioMonitor: { source: 'pgm' } }), { pfl: false }), false, 'old CVP: never move the desk monitor');
});

test('the listen level is this browser\'s volume: dB slider -> 0..1 gain', () => {
  assert.equal(listenGain(0), 1); assert.equal(listenGain(-60), 0); assert.ok(Math.abs(listenGain(-6) - 0.501) < 0.001);
  assert.equal('pflLive' in toView({ remoteMonitor: { busId: 'rmon', source: 'pgm', pflLive: true } }).audio.monitor, false, 'unused mapping removed');
});

test('a held section is not rebuilt (a focused or dragged control survives), and rebuilds once released', () => {
  const r = new Redraw(); let built = 0; let held = false;
  const draw = (sig) => r.when('side', sig, () => { built++; }, { hold: () => held });
  draw({ x: 1 }); held = true; draw({ x: 2 }); draw({ x: 3 });
  assert.equal(built, 1, 'no rebuild under the hand');
  held = false; draw({ x: 3 });
  assert.equal(built, 2, 'rebuilt on release');
});

test('a failed or refused lease action clears the pending state', async () => {
  const busy = [];
  const onBusy = (b) => busy.push(b);
  await runLeaseAction(async () => ({ ok: false, error: 'lease-held' }), onBusy);
  await runLeaseAction(async () => { throw new Error('link-down'); }, onBusy).catch(() => {});
  await runLeaseAction(async () => ({ ok: true }), onBusy);
  assert.deepEqual(busy, [true, false, true, false, true, false]);
});

test('GFX is told lower thirds and Q&A still work (rules 2); only a watch-only role is told view-only', () => {
  assert.equal(leaseNote({ roleOk: false, locked: true, lease: null, role: 'gfx', rules: 2 }),
    "Your role (GFX) can't use the switcher. Lower thirds and Q&A still work.");
  assert.equal(leaseNote({ roleOk: false, locked: true, lease: null, role: 'producer', rules: 2 }),
    "Your role (PRODUCER) can't use the switcher. These controls are view-only.");
});

test('signatures: Tile names changes the scene section; input presence and look change the strips', () => {
  const v = (over) => ({ pgm: 'a', pvw: 'b', sources: {}, tileNames: false, ...over });
  assert.notEqual(JSON.stringify(sceneSig(v({ tileNames: true }), [], [])), JSON.stringify(sceneSig(v({}), [], [])));
  const a = { audio: { strips: [], pfl: true, routeEpoch: '' }, sources: { x: { id: 'x', tally: 'none', name: 'X', online: true, look: null } } };
  const b = { audio: a.audio, sources: { x: { ...a.sources.x, online: false } } };
  const c = { audio: a.audio, sources: { x: { ...a.sources.x, look: { short: 'Y' } } } };
  const sig = (s) => JSON.stringify(stripSig(s, {}, []));
  assert.notEqual(sig(a), sig(b)); assert.notEqual(sig(a), sig(c));
});
