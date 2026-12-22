// DemoTransport: a fake CVP + gateway for demos and design review. It speaks exactly the
// gateway's messages (state frames with seq, results with seq, meters, link) and accepts the
// contract's actions, so the pages run the same code path as against a real show.
// All show content is synthetic. Open tabs share one fake show through BroadcastChannel.

import { decodeArgs, roleAllows, isSwitcherAction } from './client.js';
import { READ_ONLY_ACTIONS } from './access-rules.js';

const LOOKS = {
  maya:   { n: 1, short: 'Maya',   title: 'Host, Office Hours',  room: 'linear-gradient(#1d2433,#121621)', skin: '#56627c', cloth: '#36405a', sx: 0,   sy: 0 },
  dev:    { n: 2, short: 'Dev',    title: 'Founder, Relay Labs', room: 'linear-gradient(#263039,#151b20)', skin: '#6b5446', cloth: '#2d4a5c', sx: -24, sy: 9 },
  lena:   { n: 3, short: 'Lena',   title: 'Audio engineer',      room: 'linear-gradient(#2c2620,#171310)', skin: '#7a6250', cloth: '#5a3d4a', sx: 16,  sy: -6 },
  wide:   { n: 4, short: 'Wide',   title: '',                    room: 'linear-gradient(#2a2418,#17140e)', skin: '#5b4c36', cloth: '#4a3f2c', sx: 0,   sy: 4 },
  screen: { n: 5, short: 'Screen', title: '', kind: 'screen' },
  promo:  { n: 6, short: 'Promo',  title: '', room: 'linear-gradient(135deg,#3a1d2e,#1b2a3f)', skin: '#8a6d8f', cloth: '#5b3f66', sx: 0, sy: 0, clip: true },
  bars:   { n: 7, short: 'Bars',   title: '', kind: 'bars' },
  field:  { n: 8, short: 'Field',  title: '', kind: 'none' },
  bed:    { n: 'M1', short: 'Bed',  title: '' },
};
const INPUTS = [
  [1, 'maya', 'Maya Rhodes', 'zoom'], [2, 'dev', 'Dev Patel', 'zoom'], [3, 'lena', 'Lena Ortiz', 'zoom'], [4, 'wide', 'Studio wide', 'capture'],
  [5, 'screen', 'Screen · Dev', 'screenShare'], [6, 'promo', 'Clip · Promo', 'media'], [7, 'bars', 'Bars', 'bars'], [8, 'field', 'Edge · Field', 'edge'],
];
const r = (sourceId, x, y, w, h) => ({ sourceId, x: x / 100, y: y / 100, w: w / 100, h: h / 100, scale: 1, offsetX: 0, offsetY: 0 });
const SCENES = [
  { id: 'cold', name: 'Cold open', key: 'q', layout: 'solo', routes: [r('wide', 0, 0, 100, 100)] },
  { id: 'solo', name: 'Solo host', key: 'w', layout: 'solo', routes: [r('maya', 0, 0, 100, 100)] },
  { id: 'two', name: 'Two-up', key: 'e', layout: 'split', routes: [r('maya', 1, 12, 48.6, 76), r('dev', 50.4, 12, 48.6, 76)] },
  { id: 'three', name: 'Three-up', key: 'r', layout: 'split', routes: [r('maya', 1, 18, 32, 64), r('dev', 34, 18, 32, 64), r('lena', 67, 18, 32, 64)] },
  { id: 'tiles', name: 'Speaker + tiles', key: 't', layout: 'pip', routes: [r('maya', 0, 0, 74.6, 100), r('dev', 75.2, 0, 24.8, 33), r('lena', 75.2, 33.5, 24.8, 33), r('wide', 75.2, 67, 24.8, 33)] },
  { id: 'slides', name: 'Speaker + slides', key: 'y', layout: 'pip', routes: [r('screen', 0, 0, 70, 100), r('dev', 70.6, 30, 29.4, 40)] },
  // Full-frame input shots: hidden, like CVP's internal multiview-solo scenes.
  ...INPUTS.map(([, id, name]) => ({ id: 'in:' + id, name: LOOKS[id].short + ' full', hidden: true, soloSourceId: id, layout: 'solo', routes: [r(id, 0, 0, 100, 100)] })),
];
SCENES.forEach(s => s.routes.forEach((x, i) => { x.routeIndex = i; }));
const QUESTIONS = [
  { id: 7, text: 'How do you keep remote guests in sync when one of them has a bad connection?', who: 'Priya S. · Austin, TX', approved: true },
  { id: 8, text: 'Is there a way to record each guest separately for editing later?', who: 'Marcus T. · Leeds', approved: true },
  { id: 9, text: "What's the minimum upload speed you recommend for a guest?", who: 'Aiko N. · Osaka', approved: false },
  { id: 10, text: 'Can the host see audience chat while they are live?', who: 'Sam R. · Toronto', approved: false },
];
export const DEMO_ME = { id: 'demo-you', name: 'You' };
const OTHER = { holderId: 'demo-other', holderName: 'Sam (remote TD)', role: 'td', local: false };

function strip(sourceId, name, faderDb, extra = {}) { return { sourceId, name, faderDb, mute: false, solo: false, pan: 0, trimDb: 0, locked: false, ...extra }; }
function initial() {
  const routes = [];
  const send = (sourceId, ...buses) => buses.forEach(busId => routes.push({ sourceId, busId, gainDb: 0 }));
  send('maya', 'master', 'aux-1', 'zoom-mm'); send('dev', 'master', 'zoom-mm'); send('lena', 'master', 'zoom-mm'); send('wide', 'master', 'zoom-mm');
  send('screen', 'master', 'zoom-mm'); send('promo', 'master', 'zoom-mm'); send('bed', 'master', 'zoom-mm');
  const now = Date.now();
  return {
    showName: 'Office Hours · Ep 212',
    activeSceneId: 'solo', previewSceneId: 'two',
    transition: { type: 'fade', durationMs: 500 },
    programBlackout: false, previewTilesNamesOn: false, recording: true, streaming: true, virtualCameraOn: true, ndiOutputOn: false,
    multiviewLayoutMode: 'pgmPvwTop', multiviewTileCount: 16, programLoudnessLufs: -16.2, programTruePeakDbfs: -2.1,
    inputs: INPUTS.map(([slot, sourceId, name, kind]) => ({ slot, inShow: true, kind, sourceId, name, online: sourceId !== 'lena', tally: 'none' })),
    scenes: JSON.parse(JSON.stringify(SCENES)),
    graphicsPlaylist: [{ id: 'guest', kind: 'guest', name: 'Guest', hotkey: 'F1', playOutAfterMs: 8000, sourceIds: ['maya', 'dev', 'lena'] },
      { id: 'logo', kind: 'logo', name: 'Logo', hotkey: 'F2', playOutAfterMs: 0 }, { id: 'livebug', kind: 'liveBug', name: 'LIVE bug', hotkey: 'F3', playOutAfterMs: 0 }],
    graphicsStrip: { onProgram: [{ instanceId: 'gi-1', rowId: 'guest', sourceId: 'maya', label: 'Maya Rhodes', owner: 'playlist', visibility: 'visible', shownAt: now }], onPreview: [], auto: [] },
    qa: { items: QUESTIONS.map(q => ({ ...q })), currentId: null, nextId: 7 },
    lease: { holderId: DEMO_ME.id, holderName: DEMO_ME.name, role: 'td', since: now, local: false },
    leaseRules: 2,  // the demo CVP applies the 2026-12-20 lease rules
    audioStrips: [strip('maya', 'Maya Rhodes', 0), strip('dev', 'Dev Patel', -2), strip('lena', 'Lena Ortiz', -4, { mute: true }), strip('wide', 'Studio wide', -60, { mute: true }),
      strip('screen', 'Screen · Dev', -6, { locked: true }), strip('promo', 'Clip · Promo', -3), strip('bed', 'Music bed', -18)],
    audioMonitor: { source: 'pgm', volumeDb: -12 },
    // The remote monitor bus (rmon): what a remote A1 drives and hears. The desk monitor above never follows it.
    remoteMonitor: { busId: 'rmon', source: 'pgm', pflSourceId: null, pflLive: null },
    audioRoutes: routes, audioRouteAuthorityEpoch: 'demo', audioRouteRevision: 1,
    masteringTarget: 1, masterLimiterOn: true,
    demo: { looks: LOOKS, joinAfterMs: 7000, startedAt: now },
  };
}
function computeTally(s) {
  const on = (id) => new Set((s.scenes.find(x => x.id === id)?.routes || []).map(x => x.sourceId));
  const p = on(s.activeSceneId), v = on(s.previewSceneId);
  for (const i of s.inputs) i.tally = p.has(i.sourceId) ? 'pgm' : v.has(i.sourceId) ? 'pvw' : 'none';
}

const KEY = 'cvp-remote-demo-v3';
const ls = { get() { try { const v = localStorage.getItem(KEY); return v ? JSON.parse(v) : null; } catch { return null; } }, set(v) { try { localStorage.setItem(KEY, JSON.stringify(v)); } catch { /* private mode */ } } };

export class DemoTransport {
  constructor({ role = 'td' } = {}) {
    this.mode = 'demo';
    this.supportsPing = true;
    this.role = role;
    this.cvpUp = true;
    const saved = ls.get();
    this.state = saved?.state || initial();
    // Only a TD can hold the switcher: a GFX or producer demo opens with another TD holding it, as on a real show.
    if (role !== 'td' && this.state.lease?.holderId === DEMO_ME.id) this.state.lease = { ...OTHER, since: Date.now() };
    this.seq = saved?.seq || 1;
    computeTally(this.state);
    this.chan = typeof BroadcastChannel !== 'undefined' ? new BroadcastChannel('cvp-remote-demo') : null;
    if (this.chan) this.chan.onmessage = (e) => this._fromPeer(e.data);
    this.t0 = performance.now();
    this.level = {}; this.lufs = { m: -16, s: -16, i: -16.4 };
  }

  connect(h) {
    this.h = h;
    setTimeout(() => {
      h.onOpen();
      h.onMessage({ type: 'hello', client: { ...DEMO_ME, role: this.role } });
      h.onMessage({ type: 'link', cvp: this.cvpUp ? 'up' : 'down' });
      if (this.cvpUp) this._push();
      this._timers();
    }, 0);
    this.meterTimer = setInterval(() => this._meters(), 40);
  }

  // Latency like a remote link: the reply first, then the state frame that shows the effect.
  send(msg) {
    if (msg.type !== 'invoke') return true;
    const rtt = 150 + Math.random() * 70;
    setTimeout(() => {
      if (!this.cvpUp) { this.h.onMessage({ type: 'result', requestId: msg.requestId, ok: false, error: 'cvp-offline' }); return; }
      const out = this._invoke(msg.action, decodeArgs(msg.action, msg.args));
      if (!out.ok) { this.h.onMessage({ type: 'result', requestId: msg.requestId, ok: false, error: out.error }); return; }
      if (out.changed) this.seq += 1;
      this.h.onMessage({ type: 'result', requestId: msg.requestId, ok: true, data: out.data ?? null, seq: this.seq });
      if (out.changed) setTimeout(() => this._commit(), 25);
    }, rtt * 0.6);
    return true;
  }

  _commit() { computeTally(this.state); ls.set({ state: this.state, seq: this.seq }); this.chan?.postMessage({ type: 'state', state: this.state, seq: this.seq, cvpUp: this.cvpUp }); this._push(); this._timers(); }
  _push() { if (this.cvpUp) this.h?.onMessage({ type: 'state', seq: this.seq, state: JSON.parse(JSON.stringify(this.state)) }); }
  _fromPeer(m) {
    if (m?.type === 'state') { this.state = m.state; this.seq = m.seq; if (m.cvpUp !== this.cvpUp) this._setLink(m.cvpUp, false); this._push(); this._timers(); }
    if (m?.type === 'link') this._setLink(m.up, false);
  }
  _setLink(up, broadcast = true) {
    this.cvpUp = up;
    if (broadcast) this.chan?.postMessage({ type: 'link', up });
    this.h?.onMessage({ type: 'link', cvp: up ? 'up' : 'down' });
    if (up) this._push();
  }
  _change(fn) { fn(this.state); this.seq += 1; this._commit(); }

  // ---- demo-only controls (design review) ----
  dropLink() { this._setLink(false); }
  relink() { this._setLink(true); }
  reset() { this.state = initial(); this._change(() => {}); }
  otherTakesSwitcher() { this._change(s => { s.lease = { ...OTHER, since: Date.now() }; }); }

  // Engine-side timers: the late guest joining, and lower thirds playing out after playOutAfterMs.
  _timers() {
    const s = this.state;
    clearTimeout(this.joinTimer);
    const lena = s.inputs.find(i => i.sourceId === 'lena');
    if (lena && !lena.online) this.joinTimer = setTimeout(() => this._change(st => { st.inputs.find(i => i.sourceId === 'lena').online = true; }), Math.max(0, s.demo.startedAt + s.demo.joinAfterMs - Date.now()));
    clearTimeout(this.l3Timer);
    const row = s.graphicsPlaylist.find(x => x.kind === 'guest');
    const items = s.graphicsStrip.onProgram.filter(i => i.rowId === row?.id);
    if (row?.playOutAfterMs && items.length) {
      const due = Math.min(...items.map(i => i.shownAt + row.playOutAfterMs));
      this.l3Timer = setTimeout(() => this._change(st => { st.graphicsStrip.onProgram = st.graphicsStrip.onProgram.filter(i => !(i.rowId === row.id && i.shownAt + row.playOutAfterMs <= Date.now() + 5)); }), Math.max(0, due - Date.now()));
    }
  }

  _invoke(action, a) {
    const s = this.state;
    if (!roleAllows(this.role, action, a)) return { ok: false, error: 'forbidden' };
    const readOnly = READ_ONLY_ACTIONS.has(action);
    if (!readOnly && isSwitcherAction(action, a, s.leaseRules) && s.lease && s.lease.holderId !== DEMO_ME.id) return { ok: false, error: 'lease-held' };
    const done = (data) => ({ ok: true, changed: true, data });
    const scene = (id) => s.scenes.find(x => x.id === id);
    const input = (slot) => s.inputs.find(i => i.slot === slot);
    switch (action) {
      case 'scene.list': return { ok: true, changed: false, data: { scenes: s.scenes.filter(x => !x.hidden).map(({ id, name, layout }) => ({ id, name, layout })), previewSceneId: s.previewSceneId, activeSceneId: s.activeSceneId } };
      case 'scene.select': if (!scene(a.sceneId)) return { ok: false, error: 'unknown-scene' }; s.previewSceneId = a.sceneId; return done({ previewSceneId: a.sceneId });
      case 'transport.cut': case 'transport.auto': [s.activeSceneId, s.previewSceneId] = [s.previewSceneId, s.activeSceneId]; return done();
      case 'transport.transition.set': s.transition = { type: a.type ?? s.transition.type, durationMs: Math.max(0, Math.min(5000, a.durationMs ?? s.transition.durationMs)) }; return done();
      case 'transport.ftb.set': s.programBlackout = !!a.enabled; return done();
      case 'input.preview': case 'input.program': { const i = input(a.slot); if (!i?.sourceId) return { ok: false, error: 'empty-input' }; s[action === 'input.preview' ? 'previewSceneId' : 'activeSceneId'] = 'in:' + i.sourceId; return done(); }
      case 'graphics.playIn': {
        const row = s.graphicsPlaylist.find(x => x.id === a.rowId); if (!row) return { ok: false, error: 'unknown-row' };
        const i = s.inputs.find(x => x.sourceId === a.sourceId);
        s.graphicsStrip.onProgram = s.graphicsStrip.onProgram.filter(x => x.rowId !== row.id);   // one Lower third slot: the new one replaces
        s.graphicsStrip.onProgram.push({ instanceId: 'gi-' + Date.now(), rowId: row.id, sourceId: a.sourceId, label: i?.name || '', owner: 'playlist', visibility: 'visible', shownAt: Date.now() });
        return done();
      }
      case 'graphics.playOut': {
        const before = s.graphicsStrip.onProgram.length;
        s.graphicsStrip.onProgram = s.graphicsStrip.onProgram.filter(x => !(a.instanceId ? x.instanceId === a.instanceId : x.rowId === a.rowId && (!a.sourceId || x.sourceId === a.sourceId)));
        return before === s.graphicsStrip.onProgram.length ? { ok: false, error: 'not-on-program' } : done();
      }
      case 'graphics.playOutAll': s.graphicsStrip.onProgram = []; return done();
      case 'transport.record.set': s.recording = !!a.on; return done();
      case 'transport.stream.set': s.streaming = !!a.on; return done();
      case 'transport.virtualcam.set': s.virtualCameraOn = !!a.on; return done();
      case 'transport.ndi.set': s.ndiOutputOn = !!a.on; return done();
      case 'scene.tiles.names.set': s.previewTilesNamesOn = !!a.enabled; return done();
      case 'qa.list': return { ok: true, changed: false, data: s.qa };
      case 'qa.approve': { const q = s.qa.items.find(x => x.id === a.id); if (!q) return { ok: false, error: 'unknown-question' }; q.approved = true; if (s.qa.nextId == null) s.qa.nextId = q.id; return done(); }
      case 'qa.in': case 'qa.next': {
        const id = a.id ?? s.qa.nextId; const q = s.qa.items.find(x => x.id === id && x.approved);
        if (!q) return { ok: false, error: 'no-approved-question' };
        if (s.qa.currentId != null) s.qa.items = s.qa.items.filter(x => x.id !== s.qa.currentId);   // asked: leaves the queue
        s.qa.currentId = q.id; s.qa.nextId = s.qa.items.find(x => x.approved && x.id !== q.id)?.id ?? null; return done();
      }
      case 'qa.out': if (s.qa.currentId == null) return { ok: false, error: 'nothing-on-air' }; s.qa.items = s.qa.items.filter(x => x.id !== s.qa.currentId); s.qa.currentId = null; return done();
      case 'control.lease.acquire': if (s.lease && s.lease.holderId !== DEMO_ME.id) return { ok: false, error: 'lease-held' }; s.lease = { holderId: DEMO_ME.id, holderName: DEMO_ME.name, role: this.role, since: Date.now(), local: false }; return done({ holderId: DEMO_ME.id });
      case 'control.lease.takeover': s.lease = { holderId: DEMO_ME.id, holderName: DEMO_ME.name, role: this.role, since: Date.now(), local: false }; return done({ holderId: DEMO_ME.id });
      case 'control.lease.release': if (s.lease?.holderId === DEMO_ME.id) s.lease = null; return done();
      case 'scene.route.framing.set': {
        const sc = scene(a.sceneId), rt = sc?.routes[a.routeIndex]; if (!rt) return { ok: false, error: 'unknown-route' };
        const w = { scale: a.scale, offsetX: a.offsetX, offsetY: a.offsetY, framingGlideMs: a.glideMs || 0 };
        const targets = a.scope === 'source' ? s.scenes.flatMap(x => x.routes.filter(y => y.sourceId === rt.sourceId)) : [rt];
        targets.forEach(t => Object.assign(t, w));
        return done();
      }
      case 'scene.tiles.crop.set': {
        if (a.sceneId !== s.previewSceneId) return { ok: false, error: 'not-preview' };
        const p = scene(a.sceneId)?.placed?.find(x => x.kind === 'tile' && x.sourceId === a.sourceId); if (!p) return { ok: false, error: 'unknown-member' };
        p.cropLeftPercent = a.cropLeft; p.cropRightPercent = a.cropRight;
        return done();
      }
      case 'audio.strip.set': { const st = s.audioStrips.find(x => x.sourceId === a.sourceId); if (!st) return { ok: false, error: 'unknown-source' }; for (const k of ['faderDb', 'mute', 'solo', 'pan', 'trimDb']) if (a[k] !== undefined) st[k] = a[k]; if (st.locked) st.mute = false; return done(); }
      case 'audio.route.set': {
        if (a.authorityEpoch !== s.audioRouteAuthorityEpoch || a.expectedRevision !== s.audioRouteRevision) return { ok: false, error: 'stale-revision' };
        s.audioRoutes = s.audioRoutes.filter(x => !(x.sourceId === a.sourceId && x.busId === a.busId));
        if (a.enabled) s.audioRoutes.push({ sourceId: a.sourceId, busId: a.busId, gainDb: a.gainDb ?? 0 });
        s.audioRouteRevision += 1; return done();
      }
      case 'audio.monitor.source.set': s.remoteMonitor = { busId: 'rmon', source: a.source, pflSourceId: a.source.startsWith('pfl:') ? a.source.slice(4) : null, pflLive: a.source.startsWith('pfl:') ? true : null }; return done();
      case 'audio.mastering.target': s.masteringTarget = a.index; return done();
      default: return { ok: false, error: 'unknown-action' };
    }
  }

  // Synthetic meters, delivered as the contract's meters frames: who is talking, rotating every 5 s.
  _meters() {
    if (!this.cvpUp || !this.h) return;
    const s = this.state, t = performance.now();
    const lenaOn = s.inputs.find(i => i.sourceId === 'lena')?.online;
    const who = ['maya', 'dev', 'maya', lenaOn ? 'lena' : 'dev'][Math.floor((t - this.t0) / 5000) % 4];
    const strips = []; let sum = 0;
    for (const st of s.audioStrips) {
      const id = st.sourceId;
      let target = -70;
      if (id === who) target = -24 + Math.sin(t / 90) * 5 + Math.random() * 5;
      else if (['maya', 'dev', 'lena'].includes(id)) target = -52 + Math.random() * 4;
      if (id === 'lena' && !lenaOn) target = -90;
      if (id === 'bed') target = -24 + Math.sin(t / 400) * 2;
      if (id === 'promo') target = -90;
      if (id === 'screen') target = -48 + Math.random() * 3;
      if (id === 'wide') target = -40 + Math.random() * 5;
      this.level[id] = (this.level[id] ?? -70) * 0.7 + target * 0.3;
      const post = st.mute ? -90 : this.level[id] + st.faderDb;
      strips.push({ sourceId: id, peakDbfs: r1(post + 3), rmsDbfs: r1(post), lufsM: null, lufsS: null, truePeakDbfs: null });
      if (s.audioRoutes.some(x => x.sourceId === id && x.busId === 'master') && !st.mute) sum += 10 ** (post / 10);
    }
    const mix = 10 * Math.log10(sum || 1e-9) + 4;
    const L = this.lufs; L.m = L.m * 0.85 + mix * 0.15; L.s = L.s * 0.985 + mix * 0.015; L.i = L.i * 0.9995 + mix * 0.0005;
    this.h.onMessage({ type: 'meters', seq: this.seq, t: Date.now(), strips, buses: [{ busId: 'master', peakDbfs: r1(Math.min(-1, mix + 3)), rmsDbfs: r1(Math.min(-1, mix)), lufsM: r1(L.m), lufsS: r1(L.s), lufsI: r1(L.i), truePeakDbfs: r1(Math.min(-1, L.m + 9)) }] });
  }

  ping() { setTimeout(() => this.h?.onMessage({ type: 'pong' }), 150 + Math.random() * 70); }
  close() { clearInterval(this.meterTimer); }
}
const r1 = (v) => Math.round(v * 10) / 10;
