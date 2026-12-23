// CVP Remote — page-facing store. Picks a transport, owns the one RemoteClient, and draws the
// shared chrome (link pill, "show is holding" banner, switcher lease, error toasts).
//
//   ?show=<id>&invite=<token>   -> GatewayTransport (wss://<this host>/show/<id>/client?invite=...)
//   ?show=<id>&session=1        -> GatewayTransport authenticated by the Google sign-in cookie
//                                  (wss://<this host>/show/<id>/client; opened from the landing page)
//   ?demo=1, or neither         -> DemoTransport (fake CVP, synthetic show content)
//
// Pages call send(action, args) with contract action names (docs/remote-protocol.md) and render
// getState(), which is mapped from ControlState in map.js. Nothing on air is ever changed here
// on the page's behalf: every on-air change is a command the operator sent.

import { RemoteClient, roleAllows, leaseNote, leaseButtons, runLeaseAction } from './client.js';
import { Redraw } from './redraw.js';
import { GatewayTransport, gatewayUrl } from './transport-gateway.js';
import { DemoTransport } from './transport-demo.js';
import { WhepPlayer, whepEndpoint, syncVideoState, allowedTracks } from './video.js';
import { boxGeom, fromWire, toWire as wire, clampDraft as clampTo } from './framing.js';
import { cropStyle, cropAspect } from './previewcrop.js';
export { LOUDNESS_TARGETS, BUS_LABEL } from './map.js';

const params = new URLSearchParams(location.search);
// An invite link locks to the first device that opens it (owner ruling 2026-12-23): socket close 4009, playback 403.
const IN_USE = 'In use on another device';
const PAGE = (location.pathname.split('/').pop() || 'td.html').replace('.html', '') || 'td';
const showId = params.get('show'), invite = params.get('invite');
const signedIn = !invite && params.get('session') === '1';
export const mode = params.get('demo') === '1' || !showId || (!invite && !signedIn) ? 'demo' : 'gateway';

const transport = mode === 'demo'
  ? new DemoTransport({ role: params.get('role') || (PAGE === 'a1' ? 'a1' : 'td') })
  : new GatewayTransport({ url: gatewayUrl(location, showId, invite) });
export const demo = mode === 'demo' ? transport : null;
export const client = new RemoteClient({ transport });
client.wantScenes = PAGE === 'td' || PAGE === 'frame';

// What this connection can honestly show. The real show has no Zoom mix-minus bus, no remoted
// talkback, and no face position for auto-centre. caps.video becomes 'webrtc' while CVP's
// multiview is actually playing on this page (mountVideo), else null: pages draw placeholders.
// Demo `?novideo=1` shows what a page looks like before CVP's video arrives (design review): no stand-in pictures.
export const caps = mode === 'demo'
  ? { video: params.get('novideo') === '1' ? null : 'synthetic', mixMinus: true, talkback: true, autoCentre: true, pfl: true }
  : { video: null, mixMinus: false, talkback: false, autoCentre: false, pfl: false };

export const getState = () => client.view;
export const subscribe = (fn) => client.subscribe(fn);
export const onMeters = (fn) => client.onMeters(fn);
export const getMeters = () => client.meters;
export const me = () => client.me;
export const canSwitch = () => client.canSwitch();
export const allowed = (action, args) => roleAllows(client.me?.role, action, args);
export const events = () => client.events;
export const ackEvent = (id) => client.ackEvent(id);

// send(): resolves once CVP replied ok AND a state frame at or after reply.seq has arrived.
// Never rejects: a failure resolves {ok:false, error} after showing the operator why.
export function send(action, args = {}) {
  return client.send(action, args).then(
    (r) => ({ ok: true, ...r }),
    (err) => { notify(err.message, 'err', err.code); return { ok: false, error: err.code || 'failed' }; },
  );
}

// ---------- video (gateway mode): CVP's multiview over WebRTC ----------
// One player per page. The gateway enables CVP's WHIP output while any page wants video and tells
// pages {type:'video', state, epoch}; a new epoch (CVP published again) restarts playback.
let player = null, lastEpoch = null, lastConn = null;
const videoViews = [];
// The multiview track as one MediaStream, shared by every crop view (mountCrop) on the page.
let mvStream = null;
const crops = new Set();
export const videoPlaying = () => player?.state === 'playing';
function videoMessage() {
  const g = client.video, st = player?.state, d = player?.detail || {};
  if (g?.state === 'unavailable' || st === 'unavailable') return 'Video is not set up on this gateway yet. Controls still work.';
  if (st === 'failed' && d.reason === 'invite-in-use') return IN_USE;
  if (st === 'failed') return 'Video was refused for this invite or sign-in. Controls still work.';
  if (st === 'evicted') return 'Video stopped: the gateway closed this page\'s video session for a newer one. Reload the page to watch again.';
  if (client.link.status === 'cvp-down') return 'No video — CoreVideo Pro is offline.';
  if (st === 'retrying') return `Video lost — reconnecting${d.retryInMs ? ` in ${Math.max(1, Math.round(d.retryInMs / 1000))} s` : ''}…`;
  if (st === 'stalled') return `Video stalled — no new picture. Reconnecting${d.retryInMs ? ` in ${Math.max(1, Math.round(d.retryInMs / 1000))} s` : ''}…`;
  if (st === 'connecting' && g?.state === 'live') return 'Connecting video…';
  return 'No video yet — waiting for CoreVideo Pro.';
}
function paintVideo() {
  const playing = videoPlaying();
  caps.video = playing ? 'webrtc' : null;
  document.body.classList.toggle('video-playing', playing);
  const msg = videoMessage();
  for (const c of crops) c.paint();
  for (const v of videoViews) {
    if (v.host) v.host.hidden = !playing;
    if (v.note) { v.note.hidden = playing; v.note.textContent = msg + (v.suffix ? ' ' + v.suffix : ''); }
    if (v.pill) {
      const label = playing ? 'LIVE' : player?.state === 'retrying' ? 'LOST' : player?.state === 'stalled' ? 'STALLED' : player?.state === 'failed' ? 'REFUSED' : player?.state === 'evicted' ? 'STOPPED' : client.video?.state === 'unavailable' ? 'NOT SET UP' : 'WAITING';
      v.pill.innerHTML = `VIDEO <b>${label}</b>`; v.pill.classList.toggle('bad', !playing); v.pill.title = msg;
    }
    v.paintMonitor?.();
  }
}
function syncVideo() {
  if (!player) return;
  const r = syncVideoState(player, client.video, lastEpoch);
  lastEpoch = r.lastEpoch;
  if (r.action === 'stop') player.stop();
  else if (r.action === 'restart') player.restart();
  else if (r.action === 'start') player.start();
  paintVideo();
}

/**
 * Puts CVP's live multiview into `host` (shown only while playing) and an honest status into `note`
 * (shown otherwise, plus `suffix`) and `pill`. `tracks` adds 'monitor-audio' on A1 (the gateway refuses it for
 * other roles); `monitorButton` then toggles listening (browsers block audio until a click).
 * `syncPicture` (A1 only): play the picture and the monitor audio as one lip-synced stream (WhepPlayer
 * `syncTracks` rewrites the SFU offer, see video.js syncSdp), so the picture waits for the monitor. Off for TD and
 * Framing, which keep the fastest picture.
 * Demo mode has no video: returns null and hides note/pill.
 */
export function mountVideo({ host = null, note = null, pill = null, tracks = ['multiview'], monitorButton = null, suffix = '', syncPicture = false,
  listenTrack = 'monitor-audio', listenLabel = 'Monitor audio', compactListen = false } = {}) {
  if (mode !== 'gateway') {
    for (const el of [note, pill, monitorButton]) if (el) el.hidden = true;
    if (host) host.hidden = true;
    if (note && !caps.video) { note.hidden = false; note.textContent = "Demo · no video: this is the page before CoreVideo Pro's multiview arrives." + (suffix ? ' ' + suffix : ''); }
    return null;
  }
  if (!player) {
    // Resolved at each connect, from the hello: the socket it is bound to (connId) and the tracks
    // this role may have (videoTracks; the gateway owns that list). Null until the hello arrives.
    const endpoint = () => client.connId ? whepEndpoint(showId, allowedTracks(tracks, client.videoTracks), client.connId) : null;
    // syncPicture (A1 only, owner ruling 2026-12-20): the picture waits for the monitor audio, one sync group.
    // TD and Framing keep the fastest picture.
    player = new WhepPlayer({ endpoint, invite, syncTracks: syncPicture ? ['multiview', 'monitor-audio'] : null });
    player.onChange(() => paintVideo());
    client.subscribe((v, e) => {
      if (e.kind === 'video' || e.kind === 'init') syncVideo();
      else if (e.kind === 'video-evicted') { if (player.evicted(e.resource)) paintVideo(); }
      else if (e.kind === 'me') {
        // A new socket: the gateway ended the old one's sessions, so play again on this one.
        if (lastConn && client.connId !== lastConn && player.running) player.restart();
        lastConn = client.connId;
      } else if (e.kind === 'link') paintVideo();
    });
    client.setWantVideo(true);
    addEventListener('pagehide', () => player.stop());
  }
  const view = { host, note, pill, suffix, paintMonitor: null };
  let video = null;
  if (host) {
    video = document.createElement('video');
    Object.assign(video, { autoplay: true, muted: true, playsInline: true });
    video.setAttribute('aria-label', 'Live multiview from CoreVideo Pro');
    host.append(video);
  }
  let audio = null;
  if (monitorButton) {
    audio = document.createElement('audio');
    Object.assign(audio, { autoplay: true, muted: true });
    document.body.append(audio);
    // The A1's listen level: this browser's playback volume of the monitor (rmon has no level in CVP).
    view.setListenLevel = (gain) => { audio.volume = Math.max(0, Math.min(1, gain)); };
    view.paintMonitor = () => {
      const has = !!audio.srcObject && player.state === 'playing';
      monitorButton.disabled = !has;
      monitorButton.setAttribute('aria-pressed', String(has && !audio.muted));
      monitorButton.textContent = compactListen
        ? `${listenLabel} · ${!has ? '—' : audio.muted ? 'off' : 'on'}`
        : !has ? `${listenLabel} · not playing yet` : audio.muted ? `${listenLabel} · off — click to listen` : `${listenLabel} · on — click to mute`;
    };
    monitorButton.onclick = () => {
      if (!audio.srcObject) return;
      audio.muted = !audio.muted;
      if (!audio.muted) audio.play().catch(() => { audio.muted = true; notify(`The browser blocked ${listenLabel.toLowerCase()}. Click again to listen.`, 'err'); view.paintMonitor(); });
      view.paintMonitor();
    };
  }
  player.onTrack((name, track) => {
    if (name === 'multiview') {
      if (!mvStream || mvStream.getVideoTracks()[0] !== track) { mvStream = new MediaStream([track]); for (const c of crops) c.attach(); }
      if (video) { video.srcObject = mvStream; video.play().catch(() => {}); }
    }
    if (name === listenTrack && audio) { audio.srcObject = new MediaStream([track]); }
    paintVideo();
  });
  videoViews.push(view);
  paintVideo();
  return view;
}

/**
 * A live crop of CVP's multiview: `host` shows only `region` (multiview units 0..1, previewcrop.js cropRegion), from the
 * same stream the page already plays (no second session). set(region) moves it; null hides it. The host is shown only
 * while the multiview plays; `fitAspect` sets the host's aspect-ratio to the region's.
 */
export function mountCrop(host, { fitAspect = false } = {}) {
  host.classList.add('crop');
  const video = document.createElement('video');
  Object.assign(video, { autoplay: true, muted: true, playsInline: true });
  video.setAttribute('aria-hidden', 'true');
  host.append(video);
  let region = null, key = '';
  const c = {
    attach() { if (mvStream && video.srcObject !== mvStream) { video.srcObject = mvStream; video.play().catch(() => {}); } },
    paint() {
      const st = videoPlaying() && mvStream ? cropStyle(region) : null;
      host.hidden = !st;
      if (!st) return;
      const k = JSON.stringify(st);
      if (k === key) return;
      key = k;
      Object.assign(video.style, st);
      if (fitAspect) { const mv = client.view.mv; host.style.aspectRatio = String(cropAspect(region, mv?.width, mv?.height)); }
    },
    set(r) { region = r; c.paint(); },
  };
  crops.add(c);
  c.attach();
  c.paint();
  return c;
}

// ---------- scenes + framing ----------
export const sceneDef = (id) => client.view.sceneById[id] || null;
export const railScenes = () => client.view.scenes.filter(s => !s.hidden);
export const sourceOf = (id) => client.view.sources[id] || null;
export function geomFor(sceneId, i) { const b = sceneDef(sceneId)?.boxes?.[i]; return b ? boxGeom(b) : null; }
export function framingFor(sceneId, i) {
  const b = sceneDef(sceneId)?.boxes?.[i];
  return b ? fromWire(b.framing, boxGeom(b)) : { x: 0, y: 0, z: 1 };
}
export const clampDraft = (f, sceneId, i) => { const g = geomFor(sceneId, i); return g ? clampTo(f, g) : f; };
export const toWire = (f, sceneId, i) => wire(f, geomFor(sceneId, i));

// ---------- feeds ----------
// Demo sources carry a synthetic "look". Real sources have no video in v0: a labelled box.
export function feedEl(srcId) {
  const s = sourceOf(srcId), look = s?.look;
  const f = document.createElement('div');
  const absent = s && s.online === false;
  f.className = 'feed ' + (absent ? 'none' : look ? (look.kind || '') : 'none');
  if (look) {
    f.style.setProperty('--room', look.room || ''); f.style.setProperty('--skin', look.skin || ''); f.style.setProperty('--cloth', look.cloth || '');
    f.style.setProperty('--sx', look.sx || 0); f.style.setProperty('--sy', look.sy || 0);
  }
  f.innerHTML = '<div class="room"></div><div class="who"><b></b><i></i></div>';
  if (!look || absent) { const l = document.createElement('div'); l.className = 'lbl'; l.textContent = (s?.short || s?.name || srcId || '') + (absent ? ' · offline' : ''); f.append(l); }
  return f;
}
export function renderSource(el, srcId) {
  el.innerHTML = '';
  const wrap = document.createElement('div'); wrap.className = 'scene';
  const box = document.createElement('div'); box.className = 'box'; Object.assign(box.style, { left: 0, top: 0, width: '100%', height: '100%' });
  box.append(feedEl(srcId)); wrap.append(box); el.append(wrap);
}

// Draws a scene into el (position:relative). Returns the box elements ([] when CVP has not
// reported the scene's layout: then only its name is drawn).
export function renderScene(el, sceneId, { overlays = false } = {}) {
  const v = client.view, def = sceneDef(sceneId);
  el.innerHTML = '';
  const wrap = document.createElement('div');
  wrap.className = 'scene'; wrap.dataset.scene = sceneId || '';
  let boxes = [];
  if (def?.boxes) {
    boxes = def.boxes.map((b, i) => {
      const box = document.createElement('div');
      box.className = 'box';
      Object.assign(box.style, { left: b.x + '%', top: b.y + '%', width: b.w + '%', height: b.h + '%' });
      const f = feedEl(b.src), fr = fromWire(b.framing, boxGeom(b));
      f.style.setProperty('--x', fr.x); f.style.setProperty('--y', fr.y); f.style.setProperty('--z', fr.z);
      box.append(f);
      box.dataset.src = b.src; box.dataset.i = i;
      if (v.tileNames && def.boxes.length > 1) {
        const n = document.createElement('div');
        n.style.cssText = 'position:absolute;left:0;bottom:0;padding:.3em .6em;background:rgba(0,0,0,.7);font:600 clamp(6px,1.6cqw,14px) var(--ui)';
        n.textContent = sourceOf(b.src)?.short || b.src;
        box.append(n);
      }
      wrap.append(box);
      return box;
    });
  } else {
    const n = document.createElement('div'); n.className = 'nogeo'; n.textContent = def?.name || sceneId || '—';
    n.title = 'CVP does not report this scene\'s layout';
    wrap.append(n);
  }
  if (overlays) {
    const on = v.l3.rows.find(r => r.on);
    const l3 = document.createElement('div');
    l3.className = 'gfx-l3' + (on ? ' on' : '');
    if (on) { l3.textContent = on.name; if (on.title) { const s = document.createElement('small'); s.textContent = on.title; l3.append(s); } }
    const q = v.qa?.items.find(x => x.id === v.qa.currentId);
    const qa = document.createElement('div');
    qa.className = 'gfx-q' + (q ? ' on' : '');
    if (q) { qa.textContent = `“${q.text}”`; const s = document.createElement('small'); s.textContent = q.who || ''; qa.append(s); }
    const ftb = document.createElement('div');
    ftb.className = 'ftb' + (v.ftb ? ' on' : '');
    wrap.append(l3, qa, ftb);
  }
  el.append(wrap);
  return boxes;
}

// ---------- clocks + labels ----------
const showT0 = Date.now() - (23 * 60 + 41) * 1000;
const p2 = (n) => String(n).padStart(2, '0');
export function clock() {
  if (mode === 'demo') { const s = Math.floor((Date.now() - showT0) / 1000); return `${p2(Math.floor(s / 3600))}:${p2(Math.floor(s / 60) % 60)}:${p2(s % 60)}`; }
  const d = new Date(); return `${p2(d.getHours())}:${p2(d.getMinutes())}:${p2(d.getSeconds())}`;   // time of day: CVP sends no show clock
}
export function airLabel() {
  if (mode === 'demo') return 'ON AIR ' + clock();
  const o = client.view.outputs;
  return (o.streaming ? 'ON AIR ' : o.recording ? 'REC ' : 'OFF AIR ') + clock();
}
export function linkLabel() {
  const l = client.link;
  switch (l.status) {
    case 'up': return `LINK <b>${l.rttMs != null ? l.rttMs + ' ms' : '— ms'}</b>`;
    case 'cvp-down': return 'CVP <b>DOWN</b>';
    case 'reconnecting': return 'LINK <b>LOST</b>';
    case 'rejected': return signedIn ? 'ACCESS <b>ENDED</b>' : l.reason === 'invite-in-use' ? 'INVITE <b>IN USE</b>' : 'INVITE <b>REFUSED</b>';
    default: return 'LINK <b>…</b>';
  }
}
export const showTitle = () => client.view.showName || (mode === 'gateway' ? `Show ${showId}` : '');

// Keep ?show/&invite/&session/&demo/&role when moving between surfaces. The gateway serves pages without
// .html (/td.html -> 307 -> /td, contract §6); a plain static server needs it. Follow this page's own URL.
const SUFFIX = location.pathname.endsWith('.html') ? '.html' : '';
export function withParams(href) {
  const u = new URL(href, location.href), keep = ['show', 'invite', 'session', 'demo', 'role'];
  for (const k of keep) if (params.has(k) && !u.searchParams.has(k)) u.searchParams.set(k, params.get(k));
  const page = u.pathname.split('/').pop().replace(/\.html$/, '');
  return page + SUFFIX + u.search;
}
export const pageHref = (page, query = {}) => withParams(page + '.html?' + new URLSearchParams(query));

// ---------- toasts ----------
let notes;
export function notify(text, kind = 'info', code = '') {
  if (!notes) { notes = document.createElement('div'); notes.className = 'notes'; notes.setAttribute('role', 'status'); notes.setAttribute('aria-live', 'polite'); document.body.append(notes); }
  const t = document.createElement('div'); t.className = 'toast ' + kind; if (code) t.dataset.code = code;
  t.textContent = text; notes.append(t);
  setTimeout(() => t.remove(), kind === 'err' ? 7000 : 4000);
}

// ---------- chrome: hold banner, link pill, lease pill ----------
let confirmTimer = null, confirming = false;
export function mountChrome({ onDemoReset } = {}) {
  document.body.classList.toggle('demo', mode === 'demo');
  document.querySelectorAll('.nav a').forEach(a => { a.href = withParams(a.getAttribute('href')); });
  let hold = document.querySelector('.hold');
  if (!hold) { hold = document.createElement('div'); hold.className = 'hold'; hold.setAttribute('role', 'alert'); document.body.append(hold); }
  hold.innerHTML = '<span class="msg"></span><span class="sp"></span>';
  if (demo) {
    const b = document.createElement('button'); b.className = 'b'; b.id = 'relink'; b.textContent = 'Simulate reconnect';
    b.style.cssText = 'background:#201500;color:var(--amb-tx);border-color:#201500'; b.onclick = () => demo.relink(); hold.append(b);
  }
  let lock = document.querySelector('.locknote');
  if (!lock && document.querySelector('.pill.lease')) { lock = document.createElement('div'); lock.className = 'locknote'; lock.setAttribute('role', 'status'); document.body.append(lock); }

  const paint = () => {
    const l = client.link, up = l.status === 'up';
    document.body.classList.toggle('down', !up);
    const secs = l.retryInMs != null ? Math.max(1, Math.round(l.retryInMs / 1000)) : null;
    hold.querySelector('.msg').textContent = {
      'cvp-down': 'Link to CVP lost — the show is holding on its current shot. Controls resume when CVP reconnects.',
      reconnecting: `Link to the gateway lost — the show is holding on its current shot. Reconnecting${secs ? ` (attempt ${l.attempt}, next in ${secs} s)` : ''}…`,
      rejected: signedIn
        ? 'Your sign-in ended or you no longer have access to this show. Open remote.corevideo.io and sign in again.'
        : l.reason === 'invite-in-use' ? IN_USE : 'This invite was refused by the gateway. Ask the producer for a new link.',
      waiting: 'Connected — waiting for CVP to send the show state.',
      connecting: 'Connecting to the show…',
    }[l.status] || '';
    document.querySelectorAll('#link').forEach(el => { el.innerHTML = linkLabel(); el.classList.toggle('bad', !up); });
    paintLease(lock);
  };
  // A painting bug must never stop the page from connecting: report it and carry on.
  const safePaint = () => { try { paint(); } catch (err) { console.error('[remote] chrome paint failed', err); } };
  client.subscribe((v, e) => { if (['init', 'link', 'state', 'me'].includes(e.kind)) safePaint(); });
  setInterval(() => { document.querySelectorAll('#link').forEach(el => { el.innerHTML = linkLabel(); }); }, 1000);
  if (demo && onDemoReset) onDemoReset(() => demo.reset());
  client.start();
}

const chrome = new Redraw();
let leaseBusy = false;   // a lease action is in flight: the pill shows pending until it settles, success or not
function paintLease(lock) {
  // Watch-only (producer) is the role's, on every page (A1 has no switcher pill).
  document.body.classList.toggle('view-only', client.viewOnly());
  const pill = document.querySelector('.pill.lease');
  if (!pill) return;
  const v = client.view, l = v.lease, mine = client.holdsLease();
  const roleOk = allowed('transport.cut');
  const locked = !client.canSwitch() || !roleOk;
  document.body.classList.toggle('locked', locked);
  const buttons = leaseButtons({ mine, lease: l, mayTake: allowed('control.lease.takeover'), mayRelease: allowed('control.lease.release') });
  // Rebuilt only when it changes: a state frame between press and release must not eat the click.
  chrome.when('pill', [mine, client.viewOnly(), l?.holderId ?? null, l?.holderName ?? null, !!l?.local, buttons, confirming, leaseBusy], () => {
    pill.className = 'pill lease ' + (mine ? 'held' : l ? 'other' : 'free');
    pill.innerHTML = '';
    const dot = document.createElement('span'); dot.className = 'dot'; dot.style.background = mine ? 'var(--pvw)' : l ? 'var(--amb)' : 'var(--mut)';
    const t = document.createElement('span');
    const holder = l ? `${l.holderName}${l.local ? ' at the CVP desk' : ''} has the switcher` : 'Switcher free';
    t.textContent = mine ? 'You have the switcher' : client.viewOnly() ? `Watch only · ${holder}` : holder;
    pill.append(dot, t);
    for (const kind of buttons) {
      const b = document.createElement('button'); b.className = 'b' + (confirming && kind === 'takeover' ? ' go' : '') + (leaseBusy ? ' pending' : ''); b.disabled = leaseBusy;
      b.textContent = kind === 'release' ? 'Release' : kind === 'takeover' && confirming ? `Confirm: take from ${l.holderName}` : 'Take the switcher';
      if (kind === 'release') b.title = 'Hand the switcher back so another TD can take it';
      // The busy flag clears however the action ends (refused, link lost, done), so pending never sticks.
      const act = (action) => runLeaseAction(() => send(action, {}), (busy) => { leaseBusy = busy; paintLease(lock); });
      b.onclick = async () => {
        if (kind === 'release') { await act('control.lease.release'); return; }
        if (kind === 'acquire') { await act('control.lease.acquire'); return; }
        if (!confirming) { confirming = true; paintLease(lock); clearTimeout(confirmTimer); confirmTimer = setTimeout(() => { confirming = false; paintLease(lock); }, 4000); return; }
        confirming = false; clearTimeout(confirmTimer);
        await act('control.lease.takeover');
      };
      pill.append(b);
    }
  });
  if (lock) {
    lock.style.display = locked && client.link.status === 'up' ? '' : 'none';
    lock.textContent = leaseNote({ roleOk, locked, lease: l, role: client.me?.role, rules: client.leaseRules });
  }
}
