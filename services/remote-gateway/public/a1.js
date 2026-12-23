// A1 audio. Faders, mutes, pan, PFL and bus sends are commands to CVP; meters come only from
// the meters channel ({type:'meters'}), never computed here. A missing value shows "—".
import { getState, subscribe, send, renderSource, airLabel, mountChrome, mountVideo, getMeters, caps, me, allowed, LOUDNESS_TARGETS, BUS_LABEL } from './engine.js';
import { Redraw } from './redraw.js';
import { stripSig } from './sigs.js';
import { monitorPickerEnabled, listenGain, returnMeters } from './map.js';
const $ = (s, r = document) => r.querySelector(s);
// Strips are rebuilt only when what they show changes: a rebuild on every state frame (~2/s) replaced
// the button under the pointer and lost clicks (rehearsal 2026-12-20).
const sections = new Redraw();
const esc = (t) => String(t ?? '').replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
const pending = new Set();
const peakHold = {};   // display ballistics only: decaying hold of the peaks CVP reported
let dragging = null, dirty = false;

// dB <-> fader position (0..1), broadcast-style taper: +10 top, -inf bottom
const DB_MARKS = [10, 5, 0, -5, -10, -20, -30, -40, -60];
function dbToPos(db) { if (db <= -60) return 0; if (db >= 0) return 0.75 + db / 10 * 0.25; if (db >= -10) return 0.5 + (db + 10) / 10 * 0.25; if (db >= -30) return 0.2 + (db + 30) / 20 * 0.3; return (db + 60) / 30 * 0.2; }
function posToDb(p) { if (p <= 0.005) return -60; if (p >= 0.75) return (p - 0.75) / 0.25 * 10; if (p >= 0.5) return (p - 0.5) / 0.25 * 10 - 10; if (p >= 0.2) return (p - 0.2) / 0.3 * 20 - 30; return p / 0.2 * 30 - 60; }
const fmt = (db) => db <= -60 ? '−∞' : (db > 0 ? '+' : db < 0 ? '−' : '') + Math.abs(db).toFixed(1);
const dash = (v, unit = '') => (v == null || !Number.isFinite(v) ? '—' : String(v.toFixed(1)).replace('-', '−') + unit);
const SENDS = Object.entries(BUS_LABEL);

function drawStrips() {
  if (dragging) { dirty = true; return; }   // never yank a fader out from under the hand
  const s = getState();
  sections.when('strips', stripSig(s, caps, [...pending].sort()), () => buildStrips(s));
}
function buildStrips(s) {
  const wrap = $('#strips'); wrap.innerHTML = '';
  if (!s.audio.strips.length) { wrap.innerHTML = '<div class="hint" style="color:var(--mut);padding:20px">CVP has not reported any audio strips.</div>'; return; }
  for (const st of s.audio.strips) {
    const id = st.id, src = s.sources[id];
    const el = document.createElement('div'); el.className = 'strip' + (st.pfl ? ' pfl' : ''); el.dataset.id = id;
    const tally = src?.tally === 'pgm' ? '<span class="tally pg">PGM</span>' : src?.tally === 'pvw' ? '<span class="tally pv">PVW</span>' : '';
    el.innerHTML = `<div class="th"></div><div class="nm">${esc(st.short)}${tally}<small>${esc(st.n)}</small></div>
      <div class="sends" role="group" aria-label="Bus sends"></div>
      <div class="pan"><span>PAN</span><input type="range" min="-100" max="100" value="${Math.round(st.pan * 100)}" aria-label="Pan"></div>
      <div class="fm"><div class="fader${pending.has('f:' + id) ? ' pending' : ''}" role="slider" tabindex="0" aria-label="${esc(st.short)} fader" aria-valuemin="-60" aria-valuemax="10" aria-valuenow="${st.faderDb}"><div class="scale">${DB_MARKS.map(d => `<span style="top:${(1 - dbToPos(d)) * 100}%">${d > 0 ? '+' + d : d}</span>`).join('')}</div><div class="track"></div><div class="cap" style="bottom:calc(8px + ${dbToPos(st.faderDb)} * (100% - 16px))"></div></div><div class="meter"><div class="lvl"></div><div class="pk"></div></div></div>
      <div class="db">${fmt(st.faderDb)} dB</div>
      <div class="btns"><button class="b mute" aria-pressed="${st.mute}" ${st.locked ? 'disabled title="Screen-share audio is always in the mix"' : ''}>Mute</button><button class="b pflb" aria-pressed="${st.pfl}">PFL</button></div>
      ${st.locked ? '<div class="lock">Always in mix</div>' : ''}`;
    const th = $('.th', el);
    if (src) renderSource(th, id); else th.innerHTML = `<div class="ttl">${esc(st.name.toUpperCase())}</div>`;
    const sends = $('.sends', el);
    for (const [bus, lab] of SENDS) {
      const b = document.createElement('button'); b.textContent = lab; b.setAttribute('aria-pressed', st.sends[bus]);
      b.title = bus === 'zoom-mm' ? 'Mix-minus back to the Zoom room' : bus === 'pgm' ? 'Program mix' : lab;
      if (bus === 'zoom-mm' && !caps.mixMinus) { b.disabled = true; b.title = 'CVP has no Zoom mix-minus bus yet'; }
      if (pending.has('s:' + id + bus)) b.classList.add('pending');
      b.onclick = () => {
        const a = getState().audio;
        cmd('s:' + id + bus, 'audio.route.set', { sourceId: id, busId: bus, enabled: !st.sends[bus], gainDb: st.gain[bus] ?? 0, authorityEpoch: a.routeEpoch, expectedRevision: a.routeRevision, operationId: `${id}:${bus}:${Date.now()}` });
      };
      sends.append(b);
    }
    $('.pan input', el).onchange = (e) => cmd('p:' + id, 'audio.strip.set', { sourceId: id, pan: +e.target.value / 100 });
    $('.mute', el).onclick = () => cmd('m:' + id, 'audio.strip.set', { sourceId: id, mute: !st.mute });
    // PFL is available when CVP reports its remote monitor bus (rmon, #1475).
    if (!caps.pfl && !s.audio.pfl) { $('.pflb', el).disabled = true; $('.pflb', el).title = 'This CoreVideo Pro has no remote pre-fader listen'; }
    $('.pflb', el).onclick = () => cmd('pfl', 'audio.monitor.source.set', { source: st.pfl ? 'pgm' : 'pfl:' + id });
    bindFader($('.fader', el), id);
    wrap.append(el);
  }
}

// Fader: the cap follows the hand; CVP gets the level at most every 100 ms while moving (it ramps
// the gain over ~20 ms), plus the final value on release. The strip shows pending until acked.
function bindFader(f, id) {
  const cap = $('.cap', f), db = f.closest('.strip').querySelector('.db');
  let last = 0, sentAt = 0, trail = null;
  const setFrom = (y) => { const r = f.getBoundingClientRect(); const p = Math.max(0, Math.min(1, (r.bottom - 8 - y) / (r.height - 16))); const v = Math.round(posToDb(p) * 2) / 2; cap.style.bottom = `calc(8px + ${dbToPos(v)} * (100% - 16px))`; db.textContent = fmt(v) + ' dB'; return v; };
  const push = (final) => { clearTimeout(trail); const go = () => { sentAt = performance.now(); fader(id, last); }; if (final || performance.now() - sentAt > 100) go(); else trail = setTimeout(go, 100); };
  f.addEventListener('pointerdown', e => { dragging = id; f.setPointerCapture(e.pointerId); last = setFrom(e.clientY); push(false); });
  f.addEventListener('pointermove', e => { if (dragging !== id) return; last = setFrom(e.clientY); push(false); });
  const end = () => { if (dragging !== id) return; dragging = null; push(true); if (dirty) { dirty = false; drawStrips(); } };
  f.addEventListener('pointerup', end); f.addEventListener('pointercancel', end);
  f.addEventListener('dblclick', () => fader(id, 0));
  f.addEventListener('keydown', e => { const st = getState().audio.strips.find(x => x.id === id); const d = e.key === 'ArrowUp' ? 1 : e.key === 'ArrowDown' ? -1 : 0; if (d && st) { e.preventDefault(); fader(id, Math.max(-60, Math.min(10, st.faderDb + d * (e.shiftKey ? 5 : 0.5)))); } });
}
const fader = (id, faderDb) => cmd('f:' + id, 'audio.strip.set', { sourceId: id, faderDb });

function drawSide() {
  const s = getState(), m = s.audio.monitor;
  const src = m?.source || 'pgm';
  const pflId = src.startsWith('pfl:') ? src.slice(4) : null;
  const strip = (id) => s.audio.strips.find(x => x.id === id);
  const L = $('#listening');
  L.className = 'listening' + (src === 'pgm' ? ' pgm' : '');
  L.textContent = !m ? 'Remote monitor not reported by CVP' : pflId ? `PFL · ${strip(pflId)?.short || pflId} (pre-fader)` : ({ pgm: 'Program mix', 'aux-1': 'Aux 1 · talent IFB', 'aux-2': 'Aux 2', 'mm:dev': 'Mix-minus · what Dev hears', 'mm:maya': 'Mix-minus · what Maya hears' }[src] || src);
  const mon = $('#mon');
  const picker = monitorPickerEnabled(s, caps);
  sections.when('mon', [src, picker, pending.has('pfl'), pending.has('mon'), caps.mixMinus], () => buildMon(mon, src, picker));
  sideRest(s);
}
// The monitor source buttons drive CVP's remote monitor bus (rmon); without it (an older CVP) the same
// action would move the desk's local monitor, so they stay off, like PFL.
function buildMon(mon, src, picker) {
  mon.innerHTML = '';
  const opts = [['pgm', 'Program'], ['aux-1', 'Aux 1'], ['aux-2', 'Aux 2'], ...(caps.mixMinus ? [['mm:dev', 'Dev MM'], ['mm:maya', 'Maya MM']] : []), ['clear', 'Clear PFL']];
  for (const [k, lab] of opts) {
    const b = document.createElement('button'); b.className = 'b' + (pending.has(k === 'clear' ? 'pfl' : 'mon') ? ' pending' : ''); b.textContent = lab;
    if (k !== 'clear') b.setAttribute('aria-pressed', src === k);
    if (!picker) { b.disabled = true; b.title = 'This CoreVideo Pro has no remote monitor'; }
    b.onclick = () => k === 'clear' ? cmd('pfl', 'audio.monitor.source.set', { source: 'pgm' }) : cmd('mon', 'audio.monitor.source.set', { source: k });
    mon.append(b);
  }
}
function sideRest(s) {
  const m = s.audio.monitor;
  const t = LOUDNESS_TARGETS.find(x => x.index === s.audio.master.targetIndex);
  $('#tgt').textContent = t ? String(t.lufs).replace('-', '−') : '—';
  const mayMaster = allowed('audio.mastering.target');
  document.querySelectorAll('[data-t]').forEach(b => {
    b.setAttribute('aria-pressed', +b.dataset.t === s.audio.master.targetIndex);
    b.disabled = !mayMaster; b.title = mayMaster ? '' : 'Only the A1 owns output loudness';
    b.classList.toggle('pending', pending.has('t'));
    b.onclick = () => cmd('t', 'audio.mastering.target', { index: +b.dataset.t });
  });
  const role = me()?.role;
  $('#rolePill').innerHTML = role === 'a2' ? '<b>A2</b> · no loudness control' : role === 'a1' || role === 'eic' ? `<b>${role === 'eic' ? 'EIC' : 'A1'}</b> · owns output loudness` : role ? `<b>${esc(role.toUpperCase())}</b> · view only` : '<b>A1</b>';
}

function cmd(key, action, args) { pending.add(key); drawStrips(); drawSide(); return send(action, args).then(() => { pending.delete(key); drawStrips(); drawSide(); }); }

// ---------- meters: rendered from the latest meters frame; stale or missing = "—" ----------
function setBar(el, db) {
  const pos = db == null ? 0 : Math.max(0, Math.min(1, (db + 60) / 60));
  el.querySelector('.lvl').style.setProperty('--clip', ((1 - pos) * 100) + '%');
  return pos;
}
function tick() {
  const m = getMeters(), fresh = m && Date.now() - m.receivedAt < 1000 ? m : null;
  const byId = Object.fromEntries((fresh?.strips || []).map(x => [x.sourceId, x]));
  for (const el of document.querySelectorAll('.strip')) {
    const id = el.dataset.id, x = byId[id], meter = el.querySelector('.meter');
    const pk = x?.peakDbfs ?? null;
    setBar(meter, pk);
    peakHold[id] = pk == null ? null : Math.max(pk, (peakHold[id] ?? -90) - 0.4);
    meter.querySelector('.pk').style.bottom = (peakHold[id] == null ? 0 : Math.max(0, Math.min(1, (peakHold[id] + 60) / 60)) * 100) + '%';
    const st = getState().audio.strips.find(s => s.id === id);
    el.querySelector('.th').classList.toggle('talk', !!x && x.rmsDbfs != null && x.rmsDbfs > -40 && !st?.mute);
  }
  const bus = fresh?.buses?.find(b => b.busId === 'pgm') || fresh?.buses?.find(b => b.busId === 'master') || null;
  for (const [sel, v] of [['#mL', bus?.peakDbfs ?? null], ['#mR', bus?.rmsDbfs ?? null]]) {
    const pos = setBar($(sel), v); $(sel + ' .pk').style.bottom = (pos * 100) + '%';
  }
  const target = getState().audio.master.targetLufs;
  const S = $('#lufsS'), sv = bus?.lufsS ?? null;
  S.textContent = dash(sv); S.className = 'big ' + (sv != null && target != null && Math.abs(sv - target) > 2 ? 'hot' : 'ok');
  $('#lufsM').textContent = dash(bus?.lufsM ?? null, ' LUFS');
  $('#lufsI').textContent = dash(bus?.lufsI ?? null);
  $('#tp').textContent = dash(bus?.truePeakDbfs ?? null, ' dBTP');
  $('#gr').textContent = '—';   // limiter gain reduction is not on the meters channel
  drawReturns(fresh);
  requestAnimationFrame(tick);
}

// Returns (#1538): read-only meters of CVP's return buses; editing them stays on CVP for now.
function drawReturns(fresh) {
  const rows = returnMeters(getState().audio.returns, fresh);
  const box = $('#returns');
  if (!box) return;
  box.closest('section').hidden = rows.length === 0;
  sections.when('returns', rows.map(r => [r.id, r.mode, r.muted, r.levelDb, r.excluded].join(':')), () => {
    box.innerHTML = rows.map(r => `<div class="ret" data-ret="${esc(r.id)}"><b>${esc(r.label)}</b><small>${esc(r.mode)}${r.excluded ? ' · −' + r.excluded : ''}</small>
      <div class="meter" title="${esc(r.label)} peak"><div class="lvl"></div><div class="pk"></div></div>
      <span class="mono v-s">—</span><span class="mono v-tp">—</span><span class="mono">${r.muted ? 'MUTED' : fmt(r.levelDb) + ' dB'}</span></div>`).join('');
  });
  for (const r of rows) {
    const el = box.querySelector(`[data-ret="${r.id}"]`);
    if (!el) continue;
    setBar(el.querySelector('.meter'), r.peakDbfs);
    el.querySelector('.v-s').textContent = dash(r.lufsS, ' LUFS');
    el.querySelector('.v-tp').textContent = dash(r.truePeakDbfs, ' dBTP');
  }
}

// Talkback: not remoted yet (comms-* stays on CVP's internal pipe). The demo keeps the press feel.
document.querySelectorAll('[data-tb]').forEach(b => {
  if (!caps.talkback) { b.disabled = true; b.title = 'Talkback is not available remotely yet'; return; }
  const on = () => b.classList.add('talking'), off = () => b.classList.remove('talking');
  b.addEventListener('pointerdown', on); b.addEventListener('pointerup', off); b.addEventListener('pointerleave', off);
});
if (!caps.talkback) $('#tbNote').textContent = ' Not available remotely yet.';
$('#midi').title = 'Connect an X-Touch or Mackie Control surface to drive these faders (WebMIDI)';
$('#midi').onclick = async () => { try { const a = await navigator.requestMIDIAccess?.(); const n = a ? [...a.inputs.values()].length : 0; $('#midi').innerHTML = `MIDI <b>${n ? n + ' device' + (n > 1 ? 's' : '') : 'none found'}</b>`; } catch { $('#midi').innerHTML = 'MIDI <b>blocked</b>'; } };

subscribe((s, e) => { if (['init', 'state', 'link', 'me'].includes(e.kind)) { drawStrips(); drawSide(); } });
requestAnimationFrame(tick);
setInterval(() => { $('#clock').textContent = airLabel(); }, 1000);
// Small live picture plus the A1 monitor bus (rmon) as audio. syncPicture: the picture and the monitor play as
// one lip-synced stream, so the picture waits for the monitor (owner ruling 2026-12-20; TD and Framing keep the
// fastest picture). The monitor starts muted until the operator clicks (autoplay rules).
const monView = mountVideo({ host: $('#pgmLive'), note: $('#pgmNote'), pill: $('#vidPill'), tracks: ['multiview', 'monitor-audio'], monitorButton: $('#monAudio'), syncPicture: true });
// Listen level: this computer's playback volume of the monitor audio (CVP's remote monitor has no level).
const applyListen = () => { const db = +$('#monvol').value; $('#monv').textContent = (db <= -60 ? '−∞' : String(db).replace('-', '−')) + ' dB'; monView?.setListenLevel?.(listenGain(db)); };
$('#monvol').oninput = applyListen;
applyListen();
mountChrome();
