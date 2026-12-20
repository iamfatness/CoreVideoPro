// node --test test/pages/video.test.js — the WHEP player state machine (public/video.js) against a
// fake RTCPeerConnection, fetch and timers; and the client's video demand / video frames.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { WhepPlayer, whepEndpoint, syncVideoState, allowedTracks } from '../../public/video.js';
import { RemoteClient } from '../../public/client.js';
import { GatewayTransport } from '../../public/transport-gateway.js';

function fakeTimers() {
  let t = 0, id = 0; const q = new Map();
  return {
    now: () => t,
    pending: () => q.size,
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
const flush = async () => { for (let i = 0; i < 20; i++) await new Promise(r => setImmediate(r)); };

class FakePC {
  constructor(cfg) { this.cfg = cfg; this.connectionState = 'new'; this.iceGatheringState = 'new'; this.closed = false; this.localDescription = null; FakePC.all.push(this); }
  async setRemoteDescription(d) { this.remote = d; if (FakePC.failRemote) throw new Error('bad offer'); }
  async createAnswer() { return { type: 'answer', sdp: 'v=0\r\ns=browser-answer\r\n' }; }
  async setLocalDescription(d) { this.localDescription = d; this.iceGatheringState = 'complete'; }
  close() { this.closed = true; this.connectionState = 'closed'; }
  set(state) { this.connectionState = state; this.onconnectionstatechange?.(); }
  track(mid, kind = 'video') { this.ontrack?.({ transceiver: { mid }, track: { kind, id: `t${mid}` } }); }
  // Each stats read sees one more decoded frame, unless the picture is frozen.
  async getStats() { if (!this.frozen) this.frames = (this.frames || 0) + 1; return new Map([['v', { type: 'inbound-rtp', kind: 'video', framesDecoded: this.frames || 0 }]]); }
}
FakePC.all = [];

const OFFER = (over = {}) => ({
  status: 201,
  body: { type: 'offer', sdp: 'v=0\r\ns=sfu-offer\r\n', tracks: [{ trackName: 'multiview', mid: '0' }, { trackName: 'monitor-audio', mid: '1' }], resource: '/show/s1/whep/r1', epoch: 1, iceServers: [{ urls: 'stun:stun.cloudflare.com:3478' }], ...over },
});

/** fetch fake: POST answers come from `posts` in order (last one repeats); PATCH/DELETE from `other`. */
function fakeFetch({ posts = [OFFER()], patch = { status: 204 } } = {}) {
  const calls = [];
  let i = 0;
  const fn = async (url, init = {}) => {
    calls.push({ url, ...init });
    if (init.method === 'POST') {
      const r = posts[Math.min(i++, posts.length - 1)];
      if (r instanceof Error) throw r;
      return { status: r.status, ok: r.status >= 200 && r.status < 300, json: async () => (typeof r.body === 'function' ? r.body() : r.body) };
    }
    const r = init.method === 'PATCH' ? patch : { status: 204 };
    return { status: r.status, ok: r.status >= 200 && r.status < 300, json: async () => ({}) };
  };
  fn.calls = calls;
  fn.of = (m) => calls.filter(c => c.method === m);
  return fn;
}

function setup(opts = {}) {
  FakePC.all = []; FakePC.failRemote = false;
  const timers = fakeTimers();
  const fetchImpl = fakeFetch(opts);
  const player = new WhepPlayer({ endpoint: '/show/s1/whep?tracks=multiview,monitor-audio', invite: opts.invite ?? 'inv-123', fetchImpl, PeerConnection: FakePC, timers, random: () => 0.5, ...opts.player });
  const states = []; player.onChange((s, d) => states.push([s, d.reason]));
  const tracks = []; player.onTrack((name, t) => tracks.push([name, t.id]));
  return { player, timers, fetchImpl, states, tracks, pc: () => FakePC.all.at(-1) };
}

test('endpoint url names the page socket and lists the tracks', () => {
  assert.equal(whepEndpoint('ep 1', ['multiview', 'monitor-audio'], 'c/1'), '/show/ep%201/whep?conn=c%2F1&tracks=multiview,monitor-audio');
});

test('no socket yet (endpoint null): wait and try again, never POST', async () => {
  const { fetchImpl, timers } = setup();
  let conn = null;
  const p = new WhepPlayer({ endpoint: () => (conn ? `/w?conn=${conn}` : null), fetchImpl, PeerConnection: FakePC, timers, random: () => 0.5 });
  p.start(); await flush();
  assert.equal(p.state, 'waiting');
  assert.equal(p.detail.reason, 'no-socket');
  assert.equal(fetchImpl.of('POST').length, 0);
  conn = 'c1';
  timers.advance(1000); await flush();
  assert.deepEqual(fetchImpl.of('POST').map(c => c.url), ['/w?conn=c1']);
});

test('a 201 that arrives after stop() is deleted at once (no orphan session)', async () => {
  let release;
  const gate = new Promise(r => { release = r; });
  const { player, fetchImpl } = setup();
  const inner = fetchImpl;
  player.fetchImpl = async (url, init) => { if (init.method === 'POST') await gate; return inner(url, init); };
  player.start(); await flush();
  player.stop(); await flush();
  release(); await flush();
  assert.deepEqual(fetchImpl.of('DELETE').map(c => c.url), ['/show/s1/whep/r1']);
  assert.equal(FakePC.all.length, 0);
  assert.equal(player.state, 'stopped');
});

test('a 201 that arrives after restart() is deleted; only the new attempt plays', async () => {
  let release;
  const gate = new Promise(r => { release = r; });
  const { player, fetchImpl } = setup({ posts: [OFFER({ resource: '/show/s1/whep/old' }), OFFER({ resource: '/show/s1/whep/new' })] });
  const inner = fetchImpl;
  let n = 0;
  // The first POST gets its answer (resource "old") but delivers it only after the restart.
  player.fetchImpl = async (url, init) => { const first = init.method === 'POST' && n++ === 0; const r = await inner(url, init); if (first) await gate; return r; };
  player.start(); await flush();
  player.restart(); await flush();
  release(); await flush();
  assert.ok(fetchImpl.of('DELETE').some(c => c.url === '/show/s1/whep/old'));
  assert.equal(player.resource, '/show/s1/whep/new');
});

test('evicted: the current session stops without retrying or deleting; another resource is ignored', async () => {
  const { player, fetchImpl, timers, pc } = setup();
  player.start(); await flush();
  pc().set('connected');
  assert.equal(player.evicted('/show/s1/whep/other'), false);
  assert.equal(player.state, 'playing');
  assert.equal(player.evicted('/show/s1/whep/r1'), true);
  assert.equal(player.state, 'evicted');
  assert.ok(pc().closed);
  timers.advance(60000); await flush();
  assert.equal(fetchImpl.of('POST').length, 1, 'no retry: two sessions can never keep evicting each other');
  assert.equal(fetchImpl.of('DELETE').length, 0, 'already gone on the gateway');
  player.start(); await flush();
  assert.equal(fetchImpl.of('POST').length, 2, 'an explicit start (new epoch, reload) plays again');
});

test('happy path: POST with the invite, answer the SFU offer by PATCH, playing on connected, tracks mapped by mid', async () => {
  const { player, fetchImpl, states, tracks, pc } = setup();
  player.start();
  await flush();
  const post = fetchImpl.of('POST')[0];
  assert.equal(post.url, '/show/s1/whep?tracks=multiview,monitor-audio');
  assert.equal(post.headers.Authorization, 'Bearer inv-123');
  assert.equal(post.credentials, 'same-origin');
  assert.deepEqual(pc().cfg.iceServers, [{ urls: 'stun:stun.cloudflare.com:3478' }]);
  assert.deepEqual(pc().remote, { type: 'offer', sdp: 'v=0\r\ns=sfu-offer\r\n' });
  const patch = fetchImpl.of('PATCH')[0];
  assert.equal(patch.url, '/show/s1/whep/r1');
  assert.equal(patch.headers['content-type'], 'application/sdp');
  assert.equal(patch.body, 'v=0\r\ns=browser-answer\r\n');
  assert.equal(player.state, 'connecting');
  pc().track('0', 'video'); pc().track('1', 'audio'); pc().track('9', 'audio');
  assert.deepEqual(tracks, [['multiview', 't0'], ['monitor-audio', 't1']]);
  pc().set('connected');
  assert.equal(player.state, 'playing');
  assert.deepEqual(states.map(s => s[0]), ['connecting', 'playing']);
});

test('a signed-in page sends no Authorization (its cookie authenticates)', async () => {
  const { player, fetchImpl } = setup({ invite: null, player: { invite: null } });
  player.start(); await flush();
  assert.equal(fetchImpl.of('POST')[0].headers.Authorization, undefined);
});

test('the endpoint may be a function, resolved at each connect (role known after hello)', async () => {
  const { fetchImpl, timers } = setup();
  let role = null;
  const p = new WhepPlayer({ endpoint: () => `/w?tracks=${role === 'a1' ? 'multiview,monitor-audio' : 'multiview'}`, fetchImpl, PeerConnection: FakePC, timers, random: () => 0.5 });
  p.start(); await flush();
  role = 'a1'; p.restart(); await flush();
  assert.deepEqual(fetchImpl.of('POST').map(c => c.url), ['/w?tracks=multiview', '/w?tracks=multiview,monitor-audio']);
});

test('409 not-live waits with backoff and tries again', async () => {
  const { player, fetchImpl, timers } = setup({ posts: [{ status: 409, body: { error: 'not-live', state: 'starting' } }, OFFER()] });
  player.start(); await flush();
  assert.equal(player.state, 'waiting');
  assert.equal(player.detail.reason, 'not-live');
  assert.equal(player.detail.retryInMs, 1000);
  assert.equal(fetchImpl.of('POST').length, 1);
  timers.advance(999); await flush();
  assert.equal(fetchImpl.of('POST').length, 1);
  timers.advance(1); await flush();
  assert.equal(fetchImpl.of('POST').length, 2);
  assert.equal(player.state, 'connecting');
});

test('401 and 403 are fatal: failed, never retried', async () => {
  for (const status of [401, 403]) {
    const { player, fetchImpl, timers } = setup({ posts: [{ status, body: { error: 'track-not-allowed' } }] });
    player.start(); await flush();
    assert.equal(player.state, 'failed');
    assert.equal(player.detail.reason, 'track-not-allowed');
    timers.advance(60000); await flush();
    assert.equal(fetchImpl.of('POST').length, 1, `status ${status}`);
  }
});

test('503 video-not-configured is "unavailable", not retried; other 5xx retry', async () => {
  const a = setup({ posts: [{ status: 503, body: { error: 'video-not-configured' } }] });
  a.player.start(); await flush();
  assert.equal(a.player.state, 'unavailable');
  a.timers.advance(60000); await flush();
  assert.equal(a.fetchImpl.of('POST').length, 1);

  const b = setup({ posts: [{ status: 502, body: { error: 'sfu-unavailable' } }, OFFER()] });
  b.player.start(); await flush();
  assert.equal(b.player.state, 'retrying');
  assert.equal(b.player.detail.reason, 'sfu-unavailable');
  b.timers.advance(1000); await flush();
  assert.equal(b.fetchImpl.of('POST').length, 2);
});

test('a network error retries; backoff doubles to the cap and resets once playing', async () => {
  const { player, fetchImpl, timers, pc } = setup({ posts: [new Error('offline'), new Error('offline'), new Error('offline'), new Error('offline'), new Error('offline'), OFFER()] });
  player.start(); await flush();
  const delays = [];
  for (let i = 0; i < 5; i++) { delays.push(player.detail.retryInMs); timers.advance(player.detail.retryInMs); await flush(); }
  assert.deepEqual(delays, [1000, 2000, 4000, 8000, 15000]);
  assert.equal(fetchImpl.of('POST').length, 6);
  pc().set('connected');
  assert.equal(player.state, 'playing');
  timers.advance(1000); await flush();   // the watchdog sees frames advance
  pc().set('failed');
  assert.equal(player.detail.retryInMs, 1000, 'attempts reset once frames are decoded');
});

test('stall watchdog: connected but no new frame for 3 reads -> stalled, rebuilt with backoff', async () => {
  const { player, fetchImpl, timers, pc } = setup();
  player.start(); await flush();
  pc().set('connected');
  for (let i = 0; i < 5; i++) { timers.advance(1000); await flush(); }
  assert.equal(player.state, 'playing', 'frames advancing: still playing');
  pc().frozen = true;
  for (let i = 0; i < 3; i++) { timers.advance(1000); await flush(); }
  assert.equal(player.state, 'stalled');
  assert.equal(player.detail.reason, 'stalled');
  assert.equal(player.detail.retryInMs, 1000);
  assert.ok(pc().closed);
  assert.equal(fetchImpl.of('DELETE').length, 1);
  timers.advance(1000); await flush();
  assert.equal(fetchImpl.of('POST').length, 2);
});

test('a session that connects but never decodes keeps backing off (no 1 s spin)', async () => {
  const { player, timers, pc } = setup();
  player.start(); await flush();
  const delays = [];
  for (let round = 0; round < 3; round++) {
    pc().frozen = true;
    pc().set('connected');
    for (let i = 0; i < 4; i++) { timers.advance(1000); await flush(); }
    assert.equal(player.state, 'stalled');
    delays.push(player.detail.retryInMs);
    timers.advance(player.detail.retryInMs); await flush();
  }
  assert.deepEqual(delays, [1000, 2000, 4000]);
});

test('syncVideoState: only live plays; non-live stops a running player; parked players ignore new epochs', () => {
  const p = (state, running = true) => ({ state, running });
  assert.deepEqual(syncVideoState(p('playing'), { state: 'starting', epoch: 1 }, 1), { action: 'stop', lastEpoch: 1 });
  assert.deepEqual(syncVideoState(p('playing'), { state: 'off', epoch: 1 }, 1), { action: 'stop', lastEpoch: 1 });
  assert.deepEqual(syncVideoState(p('stopped', false), { state: 'starting', epoch: 1 }, 1), { action: 'none', lastEpoch: 1 });
  assert.deepEqual(syncVideoState(p('stopped', false), { state: 'live', epoch: 2 }, 1), { action: 'restart', lastEpoch: 2 });
  assert.deepEqual(syncVideoState(p('stopped', false), { state: 'live', epoch: 1 }, 1), { action: 'start', lastEpoch: 1 });
  assert.deepEqual(syncVideoState(p('playing'), { state: 'live', epoch: 1 }, 1), { action: 'none', lastEpoch: 1 });
  for (const parked of ['failed', 'evicted', 'unavailable']) {
    assert.deepEqual(syncVideoState(p(parked, false), { state: 'live', epoch: 5 }, 1), { action: 'none', lastEpoch: 5 }, parked);
  }
});

test('allowedTracks follows the hello (monitor-audio only when the gateway lists it)', () => {
  assert.deepEqual(allowedTracks(['multiview', 'monitor-audio'], ['multiview', 'pgm-audio', 'monitor-audio']), ['multiview', 'monitor-audio']);
  assert.deepEqual(allowedTracks(['multiview', 'monitor-audio'], ['multiview', 'pgm-audio']), ['multiview']);
  assert.deepEqual(allowedTracks(['multiview', 'monitor-audio'], null), ['multiview']);
});

test('ICE failure while playing: DELETE the old resource, close the peer, reconnect after the delay', async () => {
  const { player, fetchImpl, timers, pc } = setup();
  player.start(); await flush();
  const first = pc(); first.set('connected');
  first.set('failed');
  await flush();
  assert.equal(player.state, 'retrying');
  assert.equal(player.detail.reason, 'ice-failed');
  assert.ok(first.closed);
  assert.deepEqual(fetchImpl.of('DELETE').map(c => c.url), ['/show/s1/whep/r1']);
  timers.advance(1000); await flush();
  assert.equal(FakePC.all.length, 2);
});

test('a brief disconnect that recovers keeps playing; one that does not is rebuilt', async () => {
  const { player, timers, pc } = setup();
  player.start(); await flush();
  pc().set('connected');
  pc().set('disconnected');
  timers.advance(2000);
  pc().set('connected');
  timers.advance(5000); await flush();
  assert.equal(player.state, 'playing');
  pc().set('disconnected');
  timers.advance(4000); await flush();
  assert.equal(player.state, 'retrying');
  assert.equal(player.detail.reason, 'ice-disconnected');
});

test('a connection that never comes up times out and retries', async () => {
  const { player, timers } = setup();
  player.start(); await flush();
  assert.equal(player.state, 'connecting');
  timers.advance(12000); await flush();
  assert.equal(player.state, 'retrying');
  assert.equal(player.detail.reason, 'connect-timeout');
});

test('a refused answer retries; a bad offer retries', async () => {
  const a = setup({ patch: { status: 502 } });
  a.player.start(); await flush();
  assert.equal(a.player.state, 'retrying');
  assert.equal(a.player.detail.reason, 'answer-http-502');
  const b = setup();
  FakePC.failRemote = true;
  b.player.start(); await flush();
  assert.equal(b.player.state, 'retrying');
  assert.equal(b.player.detail.reason, 'negotiation-failed');
});

test('restart (new epoch) drops the old session at once; late results of the old attempt are ignored', async () => {
  let release;
  const gate = new Promise(r => { release = r; });
  const { player, fetchImpl, timers, pc } = setup();
  // First POST hangs until released; second answers at once.
  const slow = fetchImpl;
  let n = 0;
  player.fetchImpl = async (url, init) => { if (init.method === 'POST' && n++ === 0) { await gate; } return slow(url, init); };
  player.start(); await flush();
  player.restart(); await flush();
  assert.equal(FakePC.all.length, 1);
  pc().set('connected');
  assert.equal(player.state, 'playing');
  release(); await flush();
  assert.equal(FakePC.all.length, 1, 'the stale offer never built a peer');
  assert.equal(player.state, 'playing');
  timers.advance(60000); await flush();
  assert.equal(player.state, 'playing');
});

test('stop() deletes the resource, closes the peer and leaves no timers', async () => {
  const { player, fetchImpl, timers, pc } = setup();
  player.start(); await flush();
  pc().set('connected');
  player.stop(); await flush();
  assert.equal(player.state, 'stopped');
  assert.ok(pc().closed);
  assert.equal(fetchImpl.of('DELETE').length, 1);
  assert.equal(timers.pending(), 0);
  pc().set('failed');
  assert.equal(player.state, 'stopped', 'events of a closed peer are ignored');
});

// ---- the client side of the contract: demand frames and video frames ----
const sockets = [];
class FakeWS {
  constructor(url) { this.url = url; this.readyState = 0; this.sent = []; sockets.push(this); }
  send(s) { this.sent.push(JSON.parse(s)); }
  close(code = 1000) { this.readyState = 3; this.onclose?.({ code }); }
  open() { this.readyState = 1; this.onopen?.(); }
  push(m) { this.onmessage?.({ data: JSON.stringify(m) }); }
  drop(code = 1006) { this.readyState = 3; this.onclose?.({ code }); }
}

test('a page that wants video says so on every (re)connect; video frames reach subscribers', async () => {
  sockets.length = 0;
  const timers = fakeTimers();
  const transport = new GatewayTransport({ url: 'wss://gw.test/show/s1/client?invite=abc', WebSocketImpl: FakeWS, timers, random: () => 0.5 });
  const client = new RemoteClient({ transport, timers, now: timers.now });
  const evts = []; client.subscribe((v, e) => evts.push(e));
  client.setWantVideo(true);   // before the socket is open: remembered
  client.start();
  sockets[0].open();
  assert.deepEqual(sockets[0].sent.filter(m => m.type === 'video'), [{ type: 'video', want: true }]);
  sockets[0].push({ type: 'video', state: 'live', epoch: 3 });
  assert.deepEqual(client.video, { state: 'live', epoch: 3 });
  assert.deepEqual(evts.filter(e => e.kind === 'video').at(-1).video, { state: 'live', epoch: 3 });
  sockets[0].drop();
  timers.advance(1000);
  sockets[1].open();
  assert.deepEqual(sockets[1].sent.filter(m => m.type === 'video'), [{ type: 'video', want: true }]);
  client.setWantVideo(false);
  assert.deepEqual(sockets[1].sent.filter(m => m.type === 'video').at(-1), { type: 'video', want: false });
});

test('the hello names the socket; video-evicted frames reach subscribers', () => {
  sockets.length = 0;
  const timers = fakeTimers();
  const transport = new GatewayTransport({ url: 'wss://gw.test/x', WebSocketImpl: FakeWS, timers, random: () => 0.5 });
  const client = new RemoteClient({ transport, timers, now: timers.now });
  const evts = []; client.subscribe((v, e) => evts.push(e));
  client.start();
  sockets[0].open();
  sockets[0].push({ type: 'hello', client: { id: 'i1', name: 'A', role: 'a1' }, cvp: 'up', connId: 'conn-1', videoTracks: ['multiview', 'pgm-audio', 'monitor-audio'] });
  assert.equal(client.connId, 'conn-1');
  assert.deepEqual(client.videoTracks, ['multiview', 'pgm-audio', 'monitor-audio']);
  sockets[0].push({ type: 'video-evicted', resource: '/show/s1/whep/r1' });
  assert.deepEqual(evts.filter(e => e.kind === 'video-evicted').map(e => e.resource), ['/show/s1/whep/r1']);
});

test('a page that never mounts video sends no video frame', () => {
  sockets.length = 0;
  const timers = fakeTimers();
  const transport = new GatewayTransport({ url: 'wss://gw.test/x', WebSocketImpl: FakeWS, timers, random: () => 0.5 });
  new RemoteClient({ transport, timers, now: timers.now }).start();
  sockets[0].open();
  assert.equal(sockets[0].sent.filter(m => m.type === 'video').length, 0);
});
