// node --test test/pages/rehearsal.test.js — page defects found in the 2026-12-20 rehearsal against remote.corevideo.io.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { RemoteClient, leaseButtons, leaseFreeFor } from '../../public/client.js';
import { GatewayTransport } from '../../public/transport-gateway.js';
import { toView, mapScenes, scenesUsing } from '../../public/map.js';
import { Redraw } from '../../public/redraw.js';

const sockets = [];
class FakeWS {
  constructor(url) { this.url = url; this.readyState = 0; this.sent = []; sockets.push(this); }
  send(s) { this.sent.push(JSON.parse(s)); }
  close(code = 1000) { this.readyState = 3; this.onclose?.({ code }); }
  open() { this.readyState = 1; this.onopen?.(); }
  push(m) { this.onmessage?.({ data: JSON.stringify(m) }); }
}
const timers = { now: () => 0, setTimeout: () => 0, clearTimeout() {}, setInterval: () => 0, clearInterval() {} };
function setup(role, id = 'me') {
  sockets.length = 0;
  const transport = new GatewayTransport({ url: 'wss://gw.test/show/s1/client?invite=abc', WebSocketImpl: FakeWS, timers, random: () => 0.5 });
  const client = new RemoteClient({ transport, timers, now: timers.now });
  client.start(); const ws = sockets[0]; ws.open();
  ws.push({ type: 'hello', client: { id, name: 'X', role }, cvp: 'up' });
  return { client, ws };
}
const LEASE = (holderId) => ({ lease: { holderId, holderName: 'TD A', role: 'td', since: 1, local: false } });

// Owner ruling 2026-12-20: under the lease rules CVP advertises (2), lower thirds and Q&A sit outside the switcher
// lease. The TD page marks those buttons .lease-free, so the lock never greys them for a role that may press them.
test('graphics stay live for GFX and for a TD without the switcher (rules 2); producer never; Tile names stays locked', () => {
  let { client, ws } = setup('gfx');
  ws.push({ type: 'state', seq: 1, state: { ...LEASE('td-a'), leaseRules: 2 } });
  assert.equal(client.canSwitch(), false);
  assert.equal(client.leaseRules, 2);
  for (const a of ['graphics.playIn', 'graphics.playOut', 'qa.in', 'qa.next', 'qa.out', 'qa.approve'])
    assert.equal(leaseFreeFor('gfx', a, undefined, client.leaseRules), true, a);
  ({ client, ws } = setup('td', 'td-b'));
  ws.push({ type: 'state', seq: 1, state: { ...LEASE('td-a'), leaseRules: 2 } });
  assert.equal(leaseFreeFor('td', 'graphics.playIn', undefined, client.leaseRules), true, 'a TD without the switcher still runs graphics');
  assert.equal(leaseFreeFor('td', 'scene.tiles.names.set', undefined, client.leaseRules), false, 'Tile names changes the Preview shot');
  assert.equal(leaseFreeFor('producer', 'graphics.playIn', undefined, 2), false);
  assert.equal(leaseFreeFor('gfx', 'graphics.playIn', undefined, 1), false, 'an older CVP (rules 1): graphics are switcher actions');
});

test('view-only is decided by the role alone (any page), so the A1 page of a producer is watch-only too', () => {
  assert.equal(setup('producer').client.viewOnly(), true);
  assert.equal(setup('a1').client.viewOnly(), false);
  assert.equal(setup('gfx').client.viewOnly(), false);
  const sockets0 = new RemoteClient({ transport: new GatewayTransport({ url: 'wss://x/show/s/client', WebSocketImpl: FakeWS, timers }), timers });
  assert.equal(sockets0.viewOnly(), false, 'before hello: not yet known, never view-only by guess');
});

test('lease buttons: the holder can release; others take; a role without lease rights gets none', () => {
  assert.deepEqual(leaseButtons({ mine: true, lease: { holderName: 'Me' }, mayTake: true, mayRelease: true }), ['release']);
  assert.deepEqual(leaseButtons({ mine: false, lease: null, mayTake: true, mayRelease: true }), ['acquire']);
  assert.deepEqual(leaseButtons({ mine: false, lease: { holderName: 'TD A' }, mayTake: true, mayRelease: true }), ['takeover']);
  assert.deepEqual(leaseButtons({ mine: false, lease: null, mayTake: false, mayRelease: false }), []);
});

test('A1 listens on the remote monitor bus (rmon), never the CVP machine monitor', () => {
  const v = toView({
    audioStrips: [{ sourceId: '103', name: 'Producer', faderDb: 0 }],
    audioMonitor: { source: 'pgm', volumeDb: -2.5 },
    remoteMonitor: { busId: 'rmon', source: 'pfl:103', pflSourceId: '103', pflLive: true },
  });
  assert.equal(v.audio.monitor.source, 'pfl:103');
  assert.equal(v.audio.monitor.volumeDb, null, 'rmon has no level control in CVP; the local monitor volume is not ours');
  assert.equal(v.audio.monitor.remote, true);
  assert.equal(v.audio.strips[0].pfl, true);
  assert.equal(v.audio.pfl, true, 'CVP reports a remote monitor bus: pre-fader listen is available');
  const old = toView({ audioStrips: [{ sourceId: '103' }], audioMonitor: { source: 'pfl:103', volumeDb: -3 } });
  assert.equal(old.audio.pfl, false, 'an older CVP without rmon: PFL stays unavailable');
  assert.equal(old.audio.strips[0].pfl, false, 'the local monitor PFL is never shown as the remote listen');
});

test('"in all N scenes" counts layout-placed routes too', () => {
  const scenes = mapScenes({ scenes: [
    { id: 'two', routes: [{ routeIndex: 0, sourceId: 'zoom:1', x: 0, y: 0, w: 0.5, h: 1 }, { routeIndex: 1, sourceId: 'zoom:2', x: 0.5, y: 0, w: 0.5, h: 1 }] },
    { id: 'panel', routes: [{ routeIndex: 0, sourceId: 'zoom:1', x: null }, { routeIndex: 1, sourceId: 'zoom:2', x: null }] },
    { id: 'solo', routes: [{ routeIndex: 0, sourceId: 'zoom:3', x: 0, y: 0, w: 1, h: 1 }] },
  ] });
  assert.equal(scenesUsing(scenes, 'zoom:2').length, 2);
  assert.equal(scenesUsing(scenes, 'zoom:3').length, 1);
});

test('a section is rebuilt only when what it shows changes, so a click is never lost to a re-render', () => {
  const r = new Redraw(); let built = 0;
  const draw = (sig) => r.when('l3', sig, () => { built++; });
  draw({ rows: [{ id: 'a', on: true }] });
  draw({ rows: [{ id: 'a', on: true }] });
  assert.equal(built, 1, 'same content (an on-air timer ticking is not content): no rebuild');
  draw({ rows: [{ id: 'a', on: false }] });
  assert.equal(built, 2);
  r.invalidate('l3'); draw({ rows: [{ id: 'a', on: false }] });
  assert.equal(built, 3, 'invalidate forces the next draw');
});
