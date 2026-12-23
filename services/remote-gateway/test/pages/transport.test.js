// node --test test/pages/*.test.js  — the remote client and gateway transport (public/) against a fake WebSocket.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { RemoteClient, encodeArgs, decodeArgs, roleAllows, isSwitcherAction, leaseFreeFor } from '../../public/client.js';
import { GatewayTransport, gatewayUrl } from '../../public/transport-gateway.js';
import { toWire, fromWire, clampDraft, boxGeom } from '../../public/framing.js';
import { toView } from '../../public/map.js';

// ---- fakes ----
function fakeTimers() {
  let t = 0, id = 0; const q = new Map();
  return {
    now: () => t,
    setTimeout(fn, ms) { q.set(++id, { fn, at: t + ms }); return id; },
    clearTimeout(i) { q.delete(i); },
    setInterval(fn, ms) { const i = ++id; const arm = () => q.set(i, { fn: () => { arm(); fn(); }, at: t + ms }); arm(); return i; },
    clearInterval(i) { q.delete(i); },
    advance(ms) {
      const end = t + ms;
      for (;;) {
        const next = [...q.entries()].filter(([, v]) => v.at <= end).sort((a, b) => a[1].at - b[1].at)[0];
        if (!next) break;
        q.delete(next[0]); t = next[1].at; next[1].fn();
      }
      t = end;
    },
  };
}
const sockets = [];
class FakeWS {
  constructor(url) { this.url = url; this.readyState = 0; this.sent = []; sockets.push(this); }
  send(s) { this.sent.push(JSON.parse(s)); }
  close(code = 1000) { this.readyState = 3; this.onclose?.({ code }); }
  open() { this.readyState = 1; this.onopen?.(); }
  push(m) { this.onmessage?.({ data: JSON.stringify(m) }); }
  drop(code = 1006) { this.readyState = 3; this.onclose?.({ code }); }
  last() { return this.sent.filter(m => m.type === 'invoke').pop(); }
}
const flush = () => new Promise(r => setImmediate(r));
function setup({ ackTimeoutMs = 10000 } = {}) {
  sockets.length = 0;
  const timers = fakeTimers();
  const transport = new GatewayTransport({ url: 'wss://gw.test/show/s1/client?invite=abc', WebSocketImpl: FakeWS, timers, random: () => 0.5 });
  const client = new RemoteClient({ transport, timers, now: timers.now, ackTimeoutMs });
  const evts = []; client.subscribe((v, e) => evts.push(e));
  client.start();
  const ws = sockets[0]; ws.open();
  return { client, ws, timers, evts, transport };
}
const STATE = (over = {}) => ({ activeSceneId: 'a', previewSceneId: 'b', inputs: [{ slot: 1, inShow: true, kind: 'zoom', sourceId: 'zoom:1', name: 'Maya', online: true, tally: 'pgm' }], ...over });

test('gateway URL is same-host wss with show and invite', () => {
  assert.equal(gatewayUrl({ protocol: 'https:', host: 'remote.example' }, 'ep 212', 'a/b'), 'wss://remote.example/show/ep%20212/client?invite=a%2Fb');
  assert.equal(gatewayUrl({ protocol: 'http:', host: 'localhost:8787' }, 'friday', null), 'ws://localhost:8787/show/friday/client'); // signed in: the cookie authenticates
});

test('contract actions send one object; existing actions stay positional', () => {
  assert.deepEqual(encodeArgs('transport.cut', {}), [{}]);
  assert.deepEqual(encodeArgs('scene.route.framing.set', { sceneId: 's', routeIndex: 1 }), [{ sceneId: 's', routeIndex: 1 }]);
  assert.deepEqual(encodeArgs('scene.select', { sceneId: 'two' }), ['two']);
  assert.deepEqual(encodeArgs('graphics.playIn', { rowId: 'guest', sourceId: 'zoom:1' }), ['guest', 'zoom:1']);
  assert.deepEqual(encodeArgs('graphics.playOut', { rowId: 'guest', sourceId: 'zoom:1' }), ['guest', 'zoom:1']);
  assert.deepEqual(encodeArgs('audio.mastering.target', { index: 2 }), [2]);
  const route = { sourceId: 'x', busId: 'pgm', enabled: true, gainDb: 0, authorityEpoch: 'e', expectedRevision: 3, operationId: 'o' };
  assert.deepEqual(decodeArgs('audio.route.set', encodeArgs('audio.route.set', route)), route);
});

test('a command is applied only after its result AND a state frame with seq >= result.seq', async () => {
  const { client, ws } = setup();
  ws.push({ type: 'hello', client: { id: 'inv-td', name: 'Ana', role: 'td' }, cvp: 'up' });
  ws.push({ type: 'state', seq: 5, state: STATE() });
  assert.equal(client.link.status, 'up');
  let done = null; const p = client.send('transport.cut').then(r => { done = r; });
  const inv = ws.last();
  assert.equal(inv.type, 'invoke'); assert.equal(inv.action, 'transport.cut'); assert.deepEqual(inv.args, [{}]); assert.ok(inv.requestId);
  ws.push({ type: 'result', requestId: inv.requestId, ok: true, seq: 7 });
  await flush(); assert.equal(done, null, 'reply alone is not enough');
  ws.push({ type: 'state', seq: 6, state: STATE() });
  await flush(); assert.equal(done, null, 'older state frame is not enough');
  ws.push({ type: 'state', seq: 7, state: STATE({ activeSceneId: 'b', previewSceneId: 'a' }) });
  await p;
  assert.equal(done.ok, true); assert.equal(done.seq, 7);
  assert.equal(client.view.pgm, 'b', 'the page sees the new state when the promise resolves');
});

test('a result whose seq is already visible resolves at once', async () => {
  const { client, ws } = setup();
  ws.push({ type: 'state', seq: 9, state: STATE() });
  const p = client.send('scene.select', { sceneId: 'b' });
  const inv = ws.last(); assert.deepEqual(inv.args, ['b']);
  ws.push({ type: 'result', requestId: inv.requestId, ok: true, seq: 9 });
  assert.equal((await p).seq, 9);
});

test('cvp down: "show is holding" status, in-flight fails as link-lost, new commands fail as cvp-offline without sending', async () => {
  const { client, ws } = setup();
  ws.push({ type: 'state', seq: 1, state: STATE() });
  const inflight = client.send('transport.auto');
  ws.push({ type: 'link', cvp: 'down' });
  assert.equal(client.link.status, 'cvp-down');
  await assert.rejects(inflight, { code: 'link-lost' });
  const before = ws.sent.length;
  await assert.rejects(client.send('transport.cut'), { code: 'cvp-offline' });
  assert.equal(ws.sent.length, before, 'nothing queued or sent while CVP is down');
  assert.equal(client.view.pgm, 'a', 'state is untouched: the show holds');
  ws.push({ type: 'link', cvp: 'up' });
  assert.equal(client.link.status, 'up');
});

test('hello carries the initial CVP link state and who we are', () => {
  const { client, ws } = setup();
  assert.equal(client.link.status, 'waiting');
  ws.push({ type: 'hello', client: { id: 'inv-1', name: 'Ana', role: 'a1' }, cvp: 'down' });
  assert.equal(client.link.status, 'cvp-down');
  assert.deepEqual(client.me, { id: 'inv-1', name: 'Ana', role: 'a1' });
});

test('gateway error codes surface as readable errors (forbidden = role)', async () => {
  const { client, ws, evts } = setup();
  ws.push({ type: 'state', seq: 1, state: STATE() });
  const p = client.send('transport.cut');
  ws.push({ type: 'result', requestId: ws.last().requestId, ok: false, error: 'forbidden' });
  await assert.rejects(p, (e) => e.code === 'forbidden' && /role does not allow/.test(e.message));
  assert.ok(evts.some(e => e.kind === 'error' && e.error.code === 'forbidden'), 'pages get an error event to show');
  const q = client.send('transport.cut');
  ws.push({ type: 'result', requestId: ws.last().requestId, ok: false, error: 'rate-limited' });
  await assert.rejects(q, { code: 'rate-limited' });
  ws.push({ type: 'error', error: 'bad-json' });            // no requestId: logged, not fatal
  ws.push({ type: 'something-new', x: 1 });                // unknown frame types are ignored
  assert.equal(client.link.status, 'up');
});

test('role allow-lists mirror the contract', () => {
  assert.ok(roleAllows('td', 'transport.cut')); assert.ok(roleAllows('td', 'control.lease.takeover')); assert.ok(!roleAllows('td', 'audio.strip.set'));
  assert.ok(roleAllows('a1', 'audio.mastering.target')); assert.ok(!roleAllows('a2', 'audio.mastering.target')); assert.ok(roleAllows('a2', 'audio.strip.set'));
  assert.ok(roleAllows('gfx', 'qa.in')); assert.ok(!roleAllows('gfx', 'transport.cut')); assert.ok(!roleAllows('producer', 'qa.in'));
});

test('ping is answered with pong; our pings measure the link', () => {
  const { client, ws, timers } = setup();
  assert.deepEqual(ws.sent.find(m => m.type === 'ping'), { type: 'ping' }, 'client pings on open');
  ws.push({ type: 'ping' });
  assert.deepEqual(ws.sent[ws.sent.length - 1], { type: 'pong' });
  timers.advance(180); ws.push({ type: 'pong' });
  assert.equal(client.link.rttMs, 180);
});

test('socket loss: in-flight fails, reconnects with growing backoff, recovers on a fresh snapshot', async () => {
  const { client, ws, timers } = setup();
  ws.push({ type: 'state', seq: 3, state: STATE() });
  const inflight = client.send('transport.cut');
  ws.drop(1006);
  await assert.rejects(inflight, { code: 'link-lost' });
  assert.equal(client.link.status, 'reconnecting');
  assert.equal(client.link.retryInMs, 500);
  await assert.rejects(client.send('transport.cut'), { code: 'link-down' });
  timers.advance(499); assert.equal(sockets.length, 1);
  timers.advance(1); assert.equal(sockets.length, 2, 'retried after the backoff');
  assert.equal(sockets[1].url, ws.url);
  sockets[1].drop(1006);
  assert.equal(client.link.retryInMs, 1000, 'backoff doubles');
  timers.advance(1000);
  sockets[2].open();
  assert.equal(client.link.status, 'waiting');
  sockets[2].push({ type: 'hello', client: { id: 'inv-td', role: 'td' }, cvp: 'up' });
  sockets[2].push({ type: 'state', seq: 0, state: STATE({ activeSceneId: 'c' }) });   // CVP restarted: seq starts over
  assert.equal(client.link.status, 'up');
  assert.equal(client.view.pgm, 'c');
  const p = client.send('transport.cut');
  sockets[2].push({ type: 'result', requestId: sockets[2].last().requestId, ok: true, seq: 1 });
  sockets[2].push({ type: 'state', seq: 1, state: STATE() });
  assert.equal((await p).seq, 1);
});

test('a refused invite stops reconnecting', () => {
  const { client, ws, timers } = setup();
  ws.drop(4403);
  assert.equal(client.link.status, 'rejected');
  timers.advance(60000);
  assert.equal(sockets.length, 1);
});

test('an invite in use on another device (4009) is fatal and says so', () => {
  const { client, ws, timers } = setup();
  ws.readyState = 3; ws.onclose({ code: 4009, reason: 'invite-in-use' });
  assert.equal(client.link.status, 'rejected');
  assert.equal(client.link.reason, 'invite-in-use');
  timers.advance(60000);
  assert.equal(sockets.length, 1);
});

function deviceSetup(reloadResult) {
  sockets.length = 0;
  const timers = fakeTimers();
  let reloads = 0;
  const transport = new GatewayTransport({ url: 'wss://gw.test/show/s1/client?invite=abc', WebSocketImpl: FakeWS, timers, random: () => 0.5, reload: () => { reloads++; return reloadResult; } });
  const client = new RemoteClient({ transport, timers, now: timers.now });
  client.start();
  sockets[0].open();
  return { client, timers, reloads: () => reloads };
}

test('4010 device-required reloads the page (which claims the invite) and does not reconnect', () => {
  const { client, timers, reloads } = deviceSetup(true);
  sockets[0].readyState = 3; sockets[0].onclose({ code: 4010, reason: 'device-required' });
  assert.equal(reloads(), 1);
  assert.notEqual(client.link.status, 'rejected');
  timers.advance(60000);
  assert.equal(sockets.length, 1);
});

test('4010 again right after a reload is shown as in use, not a reload loop', () => {
  const { client, timers, reloads } = deviceSetup(false);
  sockets[0].readyState = 3; sockets[0].onclose({ code: 4010, reason: 'device-required' });
  assert.equal(reloads(), 1);
  assert.equal(client.link.status, 'rejected');
  assert.equal(client.link.reason, 'invite-in-use');
  timers.advance(60000);
  assert.equal(sockets.length, 1);
});

test('a reply with no confirming state frame times out instead of staying pending forever', async () => {
  const { client, ws, timers } = setup({ ackTimeoutMs: 3000 });
  ws.push({ type: 'state', seq: 1, state: STATE() });
  const p = client.send('transport.cut');
  ws.push({ type: 'result', requestId: ws.last().requestId, ok: true, seq: 2 });
  timers.advance(3000);
  await assert.rejects(p, { code: 'ack-timeout' });
});

test('lease: holder comes from state, "mine" from the hello id', () => {
  const { client, ws } = setup();
  ws.push({ type: 'hello', client: { id: 'inv-td', name: 'Ana', role: 'td' }, cvp: 'up' });
  ws.push({ type: 'state', seq: 1, state: STATE({ lease: { holderId: 'inv-other', holderName: 'Sam', role: 'td', since: 1, local: false } }) });
  assert.equal(client.view.lease.holderName, 'Sam'); assert.equal(client.holdsLease(), false); assert.equal(client.canSwitch(), false);
  ws.push({ type: 'state', seq: 2, state: STATE({ lease: { holderId: 'inv-td', holderName: 'Ana', role: 'td', since: 2, local: false } }) });
  assert.equal(client.holdsLease(), true); assert.equal(client.canSwitch(), true);
  ws.push({ type: 'state', seq: 3, state: STATE({ lease: null }) });
  assert.equal(client.canSwitch(), true, 'a free lease does not block');
});

test('meters are passed through untouched; nulls stay null; cleared when CVP drops', () => {
  const { client, ws } = setup();
  ws.push({ type: 'state', seq: 1, state: STATE() });
  const got = []; client.onMeters(m => got.push(m));
  ws.push({ type: 'meters', seq: 1, t: 1, strips: [{ sourceId: 'zoom:1', peakDbfs: -12, rmsDbfs: null, lufsM: null, lufsS: null, truePeakDbfs: null }], buses: [] });
  assert.equal(got.length, 1); assert.equal(got[0].strips[0].rmsDbfs, null);
  ws.push({ type: 'link', cvp: 'down' });
  assert.equal(client.meters, null);
});

test('an input coming online becomes a "joined" event', () => {
  const { client, ws } = setup();
  const inp = (online) => [{ slot: 3, inShow: true, kind: 'zoom', sourceId: 'zoom:3', name: 'Lena', online, tally: 'none' }];
  ws.push({ type: 'state', seq: 1, state: STATE({ inputs: inp(false) }) });
  assert.equal(client.events.length, 0);
  ws.push({ type: 'state', seq: 2, state: STATE({ inputs: inp(true) }) });
  assert.equal(client.events.length, 1); assert.equal(client.events[0].name, 'Lena');
  client.ackEvent(client.events[0].id); assert.equal(client.events.length, 0);
});

test('state mapping degrades honestly', () => {
  const v = toView({
    activeSceneId: 'hidden-solo', previewSceneId: 'two',
    inputs: [{ slot: 1, inShow: true, kind: 'zoom', sourceId: 'z1', name: 'Maya', online: true, tally: 'pgm' }],
    graphicsPlaylist: [{ id: 'g', kind: 'guest', playOutAfterMs: 8000 }], graphicsStrip: { onProgram: [{ rowId: 'g', sourceId: 'z1', instanceId: 'i1' }] },
    audioStrips: [{ sourceId: 'z1', name: 'Maya', faderDb: -3, mute: false, solo: false, pan: 0, trimDb: 0, locked: false }],
    audioRoutes: [{ sourceId: 'z1', busId: 'master', gainDb: 0 }], remoteMonitor: { busId: 'rmon', source: 'pfl:z1', pflSourceId: 'z1', pflLive: true }, masteringTarget: 2,
  }, { sceneList: [{ id: 'two', name: 'Two-up', layout: 'split' }] });
  assert.equal(v.sceneById.two.name, 'Two-up'); assert.equal(v.sceneById.two.boxes, null, 'no route geometry reported: no invented boxes');
  assert.equal(v.sceneById['hidden-solo'].name, 'Maya full');
  assert.equal(v.l3.rows[0].on, true); assert.equal(v.l3.autoOutMs, 8000);
  assert.equal(v.audio.strips[0].sends.master, true); assert.equal(v.audio.strips[0].sends['aux-1'], false); assert.equal(v.audio.strips[0].pfl, true);
  assert.equal(v.audio.master.targetLufs, -23);
  assert.equal(v.qa, null); assert.equal(v.trans, null); assert.equal(v.lease, null);
});

test('framing: percent drafts <-> scale/offset, clamped to the compositor travel', () => {
  const two = boxGeom({ x: 1, y: 12, w: 48.6, h: 76 });       // narrow box: a 16:9 source overflows sideways
  const w = toWire({ x: 20, y: -4, z: 1.2 }, two);
  assert.ok(w.scale === 1.2 && w.offsetX < 0 && w.offsetY > 0, 'picture right = negative offset (compositor pans the other way)');
  const back = fromWire(w, two);
  assert.ok(Math.abs(back.x - 20) < 0.01 && Math.abs(back.y + 4) < 0.01 && back.z === 1.2);
  const full = boxGeom({ x: 0, y: 0, w: 100, h: 100 });
  assert.deepEqual(toWire({ x: 30, y: 10, z: 1 }, full), { scale: 1, offsetX: 0, offsetY: 0 }, 'no travel at zoom 1 on a matching box');
  assert.deepEqual(clampDraft({ x: 99, y: 0, z: 1.5 }, full), { x: 25, y: 0, z: 1.5 });
  const edge = toWire({ x: -25, y: 25, z: 1.5 }, full);
  assert.equal(edge.offsetX, 1); assert.equal(edge.offsetY, -1);
  assert.equal(toWire({ x: 0, y: 0, z: 9 }, full).scale, 4, 'scale capped at 4');
});

test('isSwitcherAction follows what CVP advertises; the gateway and the pages run the same generated code', async () => {
  const { readFile } = await import('node:fs/promises');
  const manifest = JSON.parse(await readFile(new URL('../../../../contracts/control.manifest.json', import.meta.url), 'utf8'));
  const gateway = await readFile(new URL('../../src/access-rules.ts', import.meta.url), 'utf8');
  const page = await readFile(new URL('../../public/access-rules.js', import.meta.url), 'utf8');
  // Same code: the .ts is the .js plus types.
  const strip = (t) => t.replace(/\?: unknown/g, "").replace(/: (ReadonlySet<string>|Readonly<Record<[^=]*>>|readonly string\[\]|unknown|number|string|boolean|Record<string, unknown> \| null)/g, '').replace(/ as Record<string, unknown>/g, '');
  assert.equal(strip(gateway), page);
  for (const a of manifest.Actions) assert.equal(isSwitcherAction(a.Id, undefined, 2), a.Switcher || !!a.ExemptFields, a.Id);
  assert.equal(isSwitcherAction('graphics.someFutureThing', [], 2), true, 'unknown actions are covered');
  // No advertisement (CVP v1.5.0 and older): the v1 rules.
  assert.equal(isSwitcherAction('graphics.playIn', [], 1), true);
  assert.equal(isSwitcherAction('graphics.playIn'), true, 'without rules the page assumes rules 1');
  assert.equal(isSwitcherAction('graphics.playIn', undefined, 2), false);
});

test('a CVP v2 to v1.5 relaunch: the link frame and the state say rules 1, and the hello value is never used again', () => {
  const { client, ws } = setup();
  ws.push({ type: 'hello', client: { id: 'inv-g', name: 'G', role: 'gfx' }, cvp: 'up', leaseRules: 2 });
  ws.push({ type: 'state', seq: 1, state: STATE({ lease: null, leaseRules: 2 }) });
  assert.equal(client.leaseRules, 2);
  ws.push({ type: 'link', cvp: 'down' });
  ws.push({ type: 'link', cvp: 'up', leaseRules: 1 });  // the gateway: a new CVP has advertised nothing yet
  assert.equal(client.leaseRules, 1);
  ws.push({ type: 'state', seq: 1, state: STATE({ lease: null }) });  // v1.5 never advertises
  assert.equal(client.leaseRules, 1, 'state says 1: never the hello value');
});

test('send() lets GFX run every call on its allow-list (arguments reach the role check)', async () => {
  for (const rules of [1, 2]) {
    const { client, ws } = setup();
    ws.push({ type: 'hello', client: { id: 'inv-g', name: 'G', role: 'gfx' }, cvp: 'up', leaseRules: rules });
    ws.push({ type: 'state', seq: 1, state: STATE({ lease: null, ...(rules === 2 ? { leaseRules: 2 } : {}) }) });
    const calls = [
      ['graphics.playIn', { rowId: 'guest', sourceId: 'zoom:7' }], ['graphics.playOut', { rowId: 'guest' }],
      ['graphics.row.update', { rowId: 'title' }], ['graphics.scoreboard.set', ['score', 2, 1, 'Q3']],
      ['graphics.playlist.clock', ['clock', 'start']], ['graphics.playlist.clock.sync', ['clock', 60000, true]],
      ['qa.in', { id: 7 }], ['qa.next', {}], ['qa.out', {}], ['qa.approve', { id: 7 }],
    ];
    for (const [action, args] of calls) {
      client.send(action, args).catch(() => {});
      assert.equal(ws.last().action, action, `${action} under rules ${rules}`);
    }
    await assert.rejects(client.send('graphics.layout.take', {}), (e) => e.code === 'forbidden');
  }
});

test('a GFX call CVP refuses because its target needs the switcher reads plainly', async () => {
  const { client, ws } = setup();
  ws.push({ type: 'hello', client: { id: 'inv-g', name: 'G', role: 'gfx' }, cvp: 'up', leaseRules: 2 });
  ws.push({ type: 'state', seq: 1, state: STATE({ lease: null, leaseRules: 2 }) });
  const sent = client.send('graphics.playIn', { rowId: 'names' });
  ws.push({ type: 'result', requestId: ws.last().requestId, ok: false, error: 'needs-switcher', seq: 1 });
  await assert.rejects(sent, (e) => e.code === 'needs-switcher' && /only the TD/.test(e.message));
});

test('each client keeps its own advertised rules (no module state): from hello, then from state', () => {
  const a = setup(), b = setup();
  a.ws.push({ type: 'hello', client: { id: 'inv-g', name: 'G', role: 'gfx' }, cvp: 'up', leaseRules: 2 });
  b.ws.push({ type: 'hello', client: { id: 'inv-t', name: 'T', role: 'td' }, cvp: 'up' });
  assert.equal(a.client.leaseRules, 2, 'the hello says it before the first state');
  assert.equal(b.client.leaseRules, 1);
  a.ws.push({ type: 'state', seq: 1, state: STATE({ lease: null, leaseRules: 2 }) });
  b.ws.push({ type: 'state', seq: 1, state: STATE({ lease: null }) });
  assert.equal(a.client.leaseRules, 2);
  assert.equal(b.client.leaseRules, 1, 'another client never inherits it');
  assert.equal(a.client.isSwitcherAction('qa.in'), false);
  assert.equal(b.client.isSwitcherAction('qa.in'), true);
});

test('an ordinary lease-held refusal of a graphic says someone else has the switcher (only needs-switcher says the shot changes)', async () => {
  const { client, ws } = setup();
  ws.push({ type: 'hello', client: { id: 'inv-g', name: 'G', role: 'gfx' }, cvp: 'up', leaseRules: 2 });
  ws.push({ type: 'state', seq: 1, state: STATE({ lease: { holderId: 'inv-t', holderName: 'Sam', role: 'td', since: 1, local: false }, leaseRules: 2 }) });
  const sent = client.send('graphics.playIn', { rowId: 'names' });
  const req = ws.last();
  ws.push({ type: 'result', requestId: req.requestId, ok: false, error: 'lease-held', seq: 1 });
  await assert.rejects(sent, (e) => e.code === 'lease-held' && e.message === 'Someone else has the switcher.');
});

test('GFX gets the same allow-list under any rules, never a switcher call (same as the gateway)', () => {
  for (const a of ['graphics.playIn', 'graphics.playOut', 'qa.in', 'qa.out', 'qa.approve']) assert.equal(roleAllows('gfx', a, []), true, a);
  for (const a of ['graphics.layout.take', 'graphics.layout.cue', 'graphics.toPreview', 'graphics.group.trigger',
    'graphics.tileNames.person.set', 'graphics.cue.create', 'transport.cut']) assert.equal(roleAllows('gfx', a, []), false, a);
  for (const a of ['graphics.playIn', 'qa.in']) assert.equal(roleAllows('gfx', a, []), true, a);
  assert.equal(roleAllows('gfx', 'graphics.layout.take', []), false, 'never a switcher call');
  assert.equal(roleAllows('gfx', 'graphics.strip', []), true, 'reads stay');
  assert.equal(roleAllows('td', 'graphics.layout.take', []), true);
});

test('the demo transport follows its own advertised rules and the generated reads', async () => {
  const { readFile } = await import('node:fs/promises');
  const js = await readFile(new URL('../../public/transport-demo.js', import.meta.url), 'utf8');
  assert.ok(js.includes('READ_ONLY_ACTIONS.has(action)'), 'reads come from the generated data');
  assert.ok(js.includes('s.leaseRules'), 'the demo applies the rules its state advertises');
});

test('leaseFreeFor needs the role AND an exempt call: a1 and producer keep every graphics button greyed', () => {
  assert.equal(leaseFreeFor('gfx', 'graphics.playIn', [], 2), true);
  assert.equal(leaseFreeFor('td', 'qa.in', [], 2), true);
  assert.equal(leaseFreeFor('gfx', 'scene.tiles.names.set', [], 2), false);
  for (const role of ['a1', 'producer', undefined]) assert.equal(leaseFreeFor(role, 'graphics.playIn', [], 2), false, String(role));
  assert.equal(leaseFreeFor('gfx', 'graphics.playIn', [], 1), false, 'older CVP: graphics are switcher actions, so the lock keeps them');
});

test('a producer is view-only: no switcher, and switcher/audio commands are refused before sending', async () => {
  const { client, ws } = setup();
  ws.push({ type: 'hello', client: { id: 'acc-p', name: 'Pat', role: 'producer' }, cvp: 'up' });
  ws.push({ type: 'state', seq: 1, state: STATE({ lease: null }) });
  assert.equal(client.canSwitch(), false, 'a free lease must not make a producer a switcher');
  const sentBefore = ws.sent.filter(m => m.type === 'invoke').length;
  for (const action of ['transport.cut', 'scene.select', 'graphics.playIn', 'qa.in', 'audio.strip.set', 'control.lease.acquire']) {
    await assert.rejects(client.send(action, {}), (e) => e.code === 'forbidden', action);
  }
  assert.equal(ws.sent.filter(m => m.type === 'invoke').length, sentBefore, 'nothing a producer may not do reaches the gateway');
});

test('role gates are per action: gfx runs graphics but not the switcher; a1 mixes but cannot switch', async () => {
  const { client, ws } = setup();
  ws.push({ type: 'hello', client: { id: 'acc-g', name: 'Gil', role: 'gfx' }, cvp: 'up' });
  ws.push({ type: 'state', seq: 1, state: STATE({ lease: null, leaseRules: 2 }) });
  assert.equal(client.canSwitch(), false);
  assert.equal(client.mayInvoke('graphics.playIn'), true);
  assert.equal(client.mayInvoke('transport.cut'), false);
  client.send('graphics.playIn', ['row', 'src']);
  assert.equal(ws.last().action, 'graphics.playIn');
  await assert.rejects(client.send('transport.cut', {}), (e) => e.code === 'forbidden');
  // An older CVP (no leaseRules): GFX fails closed to reads.
  ws.push({ type: 'state', seq: 2, state: STATE({ lease: null }) });
  assert.equal(client.mayInvoke('graphics.playIn'), true, 'an older CVP: GFX keeps the same allow-list (CVP enforces its old lease)');
  assert.equal(client.mayInvoke('graphics.layout.take'), false);
});

test('before hello the switcher is off (role unknown), and a td gets it once hello arrives', () => {
  const { client, ws } = setup();
  ws.push({ type: 'state', seq: 1, state: STATE({ lease: null }) });
  assert.equal(client.canSwitch(), false, 'no role yet: controls stay off');
  ws.push({ type: 'hello', client: { id: 'acc-t', name: 'Tess', role: 'td' }, cvp: 'up' });
  assert.equal(client.canSwitch(), true);
});
