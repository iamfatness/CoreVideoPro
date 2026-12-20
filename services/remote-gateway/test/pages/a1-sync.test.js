// node --test test/pages/a1-sync.test.js — owner ruling 2026-12-20: on the A1 page only, the small picture plays
// in sync with the monitor audio. The SFU offers every track in its own stream (msid), so the browser never
// lip-syncs them; the A1's WhepPlayer rewrites the offer so the picture and the monitor share one stream.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { WhepPlayer, syncSdp } from '../../public/video.js';

// The shape Cloudflare's SFU offers (rehearsal capture, trimmed).
const OFFER = [
  'v=0', 'a=msid-semantic:WMS *', 'a=group:BUNDLE 0 1',
  'm=video 9 UDP/TLS/RTP/SAVPF 125', 'a=mid:0',
  'a=ssrc:2099796960 cname:GQhVIKWp', 'a=ssrc:2099796960 msid:GQhVIKWp XowudyYDqgjxhRvT', 'a=ssrc:2099796960 mslabel:GQhVIKWp',
  'a=msid:GQhVIKWp XowudyYDqgjxhRvT',
  'm=audio 9 UDP/TLS/RTP/SAVPF 111', 'a=mid:1',
  'a=ssrc:3181766314 cname:cICcbUyN', 'a=ssrc:3181766314 msid:cICcbUyN eJgeFdtrMDHfSANc', 'a=ssrc:3181766314 mslabel:cICcbUyN',
  'a=msid:cICcbUyN eJgeFdtrMDHfSANc', '',
].join('\r\n');

test('syncSdp puts the listed mids in the first one\'s stream (msid and ssrc msid/mslabel), nothing else changes', () => {
  const out = syncSdp(OFFER, ['0', '1']);
  assert.match(out, /a=mid:1\r\n[\s\S]*a=msid:GQhVIKWp eJgeFdtrMDHfSANc/);
  assert.match(out, /a=ssrc:3181766314 msid:GQhVIKWp eJgeFdtrMDHfSANc/);
  assert.match(out, /a=ssrc:3181766314 mslabel:GQhVIKWp/);
  assert.match(out, /a=ssrc:3181766314 cname:cICcbUyN/, 'the CNAME is the SFU\'s business: untouched');
  assert.equal(out.split('\r\n').length, OFFER.split('\r\n').length);
  assert.equal(syncSdp(OFFER, ['0']), OFFER, 'one track: nothing to sync');
  assert.equal(syncSdp(OFFER, ['0', '7']), OFFER, 'an absent mid changes nothing');
});

test('a section without an msid gets one in the shared stream', () => {
  const bare = OFFER.replace('a=msid:cICcbUyN eJgeFdtrMDHfSANc\r\n', '').replace(/a=ssrc:3181766314 (msid|mslabel)[^\r]*\r\n/g, '');
  const out = syncSdp(bare, ['0', '1']);
  assert.match(out, /a=mid:1\r\n[\s\S]*a=msid:GQhVIKWp \S+/);
});

class PC {
  constructor() { PC.last = this; }
  async setRemoteDescription(d) { this.remote = d; }
  async createAnswer() { return { type: 'answer', sdp: 'v=0\r\n' }; }
  async setLocalDescription(d) { this.localDescription = d; }
  get iceGatheringState() { return 'complete'; }
  close() {}
}
const fetchImpl = async (url, init) => init.method === 'POST'
  ? { status: 201, ok: true, json: async () => ({ type: 'offer', sdp: OFFER, resource: '/r1', tracks: [{ trackName: 'multiview', mid: '0' }, { trackName: 'monitor-audio', mid: '1' }] }) }
  : { status: 204, ok: true, json: async () => ({}) };
const timers = { setTimeout: () => 0, clearTimeout() {}, setInterval: () => 0, clearInterval() {} };
const flush = async () => { for (let i = 0; i < 10; i++) await new Promise(r => setImmediate(r)); };

test('the A1 player (syncTracks) answers the offer with picture and monitor in one stream; others leave the offer alone', async () => {
  const a1 = new WhepPlayer({ endpoint: '/w', fetchImpl, PeerConnection: PC, timers, syncTracks: ['multiview', 'monitor-audio'] });
  a1.start(); await flush();
  assert.match(PC.last.remote.sdp, /a=msid:GQhVIKWp eJgeFdtrMDHfSANc/);
  a1.stop();
  const td = new WhepPlayer({ endpoint: '/w', fetchImpl, PeerConnection: PC, timers });
  td.start(); await flush();
  assert.equal(PC.last.remote.sdp, OFFER, 'TD and Framing keep the fastest picture (no sync group)');
  td.stop();
});
