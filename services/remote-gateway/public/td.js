// TD switcher. Renders engine truth (getState) and sends contract actions; a control shows
// pending until CVP's reply and the matching state frame have both arrived.
import { leaseFreeFor, qaMissingNote } from './client.js';
import { getState, subscribe, send, renderScene, clock, airLabel, demo, caps, sceneDef, railScenes, sourceOf, framingFor, clampDraft, toWire, mountChrome, renderSource, events, ackEvent, canSwitch, pageHref, showTitle, notify, mountVideo, me, client } from './engine.js';
import { joystick, rocker, driver, landing } from './joystick.js';
import { contentBox, placeCells, tileForInput, layoutKey } from './mvlayout.js';
import { Redraw } from './redraw.js';
import { sceneSig } from './sigs.js';
const $ = (s, r = document) => r.querySelector(s);
const params = new URLSearchParams(location.search);
if (params.get('view') === 'mv') document.body.classList.add('only-mv');
const pending = new Set();   // keys of things waiting for engine ack
// Sections are rebuilt only when what they show changes (CVP pushes ~2 state frames a second; a rebuild
// between press and release lost the click: rehearsal 2026-12-20, lower-third Out).
const sections = new Redraw();
const pend = (prefix) => [...pending].filter(k => k.startsWith(prefix)).sort();
const FPS = 30;              // frame counts are shown at 30 fps; CVP stores milliseconds
const toFrames = (ms) => Math.round(ms * FPS / 1000), toMs = (f) => Math.round(f * 1000 / FPS);
const esc = (t) => String(t ?? '').replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
const PEOPLE = (src) => { const s = sourceOf(src); return s && !/screen|bars|none/.test(s.look?.kind || '') && !/screen|share|media|bars|colou?r|slate/i.test(s.inputKind || ''); };

// ---------- multiview ----------
const mv = $('#mv');
function cell(cls, label) { const b = document.createElement('button'); b.className = 'cell ' + cls; b.innerHTML = `<div class="layer"></div><div class="note">SENT · WAITING FOR CVP</div><div class="meta"></div><div class="umd">${label}</div>`; return b; }
const pvwCell = cell('big', ''), pgmCell = cell('big', '');
mv.append(pvwCell, pgmCell);
let inputCells = [], inputSig = '';
function ensureInputCells(s) {
  const sig = s.inputs.map(i => i.slot + ':' + i.name).join('|');
  if (sig === inputSig) return;
  inputSig = sig; inputCells.forEach(c => c.remove()); lastKey = ''; measuredSlots = '';
  inputCells = s.inputs.map(i => { const c = cell('', `${i.slot} ${esc(sourceOf(i.sourceId)?.short || i.name)}<kbd>${i.slot <= 9 ? i.slot : ''}</kbd>`); c.dataset.slot = i.slot; c.onclick = () => pickInput(i.slot); mv.append(c); return c; });
}

let lastPgm = null, lastPgmFraming = null, fadeMs = 0;
function drawMV(s) {
  ensureInputCells(s);
  renderScene($('.layer', pvwCell), s.pvw);
  const pl = $('.layer', pgmCell);
  const old = [...pl.querySelectorAll('.box .feed')].map(f => ['--x', '--y', '--z'].map(k => f.style.getPropertyValue(k)));
  renderScene(pl, s.pgm, { overlays: true });
  // Program reframes glide over the time CVP reports for the route (Apply on air = 1 s eased).
  const pdef = sceneDef(s.pgm), sig = JSON.stringify(pdef?.boxes?.map(b => b.framing) || null);
  if (s.pgm === lastPgm && sig !== lastPgmFraming) {
    pl.querySelectorAll('.box').forEach((bx, i) => {
      const g = pdef.boxes[i]?.framing?.glideMs || 0, f = bx.querySelector('.feed'); if (!g || !old[i]) return;
      const nv = ['--x', '--y', '--z'].map(k => f.style.getPropertyValue(k));
      if (nv.join() === old[i].join()) return;
      ['--x', '--y', '--z'].forEach((k, j) => f.style.setProperty(k, old[i][j]));
      f.offsetWidth; f.style.setProperty('--move', g + 'ms');
      ['--x', '--y', '--z'].forEach((k, j) => f.style.setProperty(k, nv[j]));
    });
  }
  lastPgmFraming = sig;
  if (lastPgm && s.pgm !== lastPgm && fadeMs) { pl.style.transition = 'none'; pl.style.opacity = '0'; pl.offsetWidth; pl.style.transition = `opacity ${fadeMs}ms linear`; pl.style.opacity = '1'; }
  lastPgm = s.pgm;
  layoutCells(s);
  pvwCell.className = 'cell big tp' + (pending.has('pvw') ? ' pending' : '');
  pgmCell.className = 'cell big tg';
  $('.umd', pvwCell).textContent = 'PREVIEW · ' + (sceneDef(s.pvw)?.name || '—');
  $('.umd', pgmCell).textContent = 'PROGRAM · ' + (sceneDef(s.pgm)?.name || '—');
  const tr = s.trans ? `${(s.trans.type === 'fade' ? 'mix' : s.trans.type).toUpperCase()} ${toFrames(s.trans.durationMs)}f` : '—';
  $('.meta', pvwCell).innerHTML = `<span>${tr}</span><a href="${pageHref('frame', { scene: s.pvw || '' })}" data-qf title="Reframe people in this shot (F)">Frame</a>`;
  $('.meta', pgmCell).innerHTML = `<span id="pgmclock">${clock()}</span>`;
  const joinedNow = new Set(events().map(e => e.slot));
  inputCells.forEach(c => {
    const i = s.inputs.find(x => x.slot === +c.dataset.slot); if (!i) return;
    if (sceneDef('in:' + i.sourceId)?.boxes) renderScene($('.layer', c), 'in:' + i.sourceId); else renderSource($('.layer', c), i.sourceId);
    c.className = 'cell' + (i.tally === 'pgm' ? ' tg' : i.tally === 'pvw' ? ' tp' : '') + (pending.has('in:' + i.slot) ? ' pending' : '');
    c.querySelector('.flag')?.remove();
    const look = sourceOf(i.sourceId)?.look;
    const label = joinedNow.has(i.slot) ? 'JOINED' : i.online === false ? 'WAITING' : (look?.clip ? 'READY 0:12' : '');
    if (label) { const f = document.createElement('div'); f.className = 'flag'; f.textContent = label; if (label === 'WAITING') f.style.background = '#2a3238', f.style.color = 'var(--mut)'; c.append(f); }
  });
}

// While CVP's multiview video plays, the cells sit exactly over CVP's own tiles (state.multiview), inside the
// picture's real box (object-fit: contain), so tap targets, tally, labels and Quick-frame boxes line up with
// the picture. Inputs CVP draws no tile for go to a compact strip below the picture, so all of them stay
// reachable. Without video or geometry the page keeps its own layout.
// Cost: the cells are re-laid only when the layout key changes (geometry, picture size, container width, the
// page layout's natural height, the inputs); the natural height is re-measured only on resize or when the
// inputs change, never per state frame or video frame.
const stack = mv.parentElement, wrap = stack.parentElement;
const extra = document.createElement('div'); extra.className = 'mvextra'; extra.id = 'mvExtra'; wrap.append(extra);
const EXTRA_ROW = 64 + 3;           // px: the untiled-input strip's height (cell + gap)
let naturalH = 0, wrapW = 0, measuredSlots = '', lastKey = '';
function exitGeometry() {
  document.body.classList.remove('mv-geom');
  stack.style.aspectRatio = ''; stack.style.width = '';
  for (const el of [pvwCell, pgmCell, ...inputCells]) { el.hidden = false; for (const k of ['left', 'top', 'width', 'height']) el.style[k] = ''; }
  for (const el of inputCells) if (el.parentElement !== mv) mv.append(el);
}
// The height the page's own layout takes at this width: measured with the geometry layout off (one reflow).
function measureNatural(s) {
  const was = document.body.classList.contains('mv-geom');
  exitGeometry();
  naturalH = stack.getBoundingClientRect().height || naturalH;
  measuredSlots = s.inputs.map(i => i.slot).join(',');
  lastKey = '';
  return was;
}
function layoutCells(s = getState()) {
  const video = document.querySelector('#mvLive video');
  const playing = document.body.classList.contains('video-playing') && video?.videoWidth > 0;
  const geom = playing && s.mv ? s.mv : null;
  const slots = s.inputs.map(i => i.slot);
  if (!naturalH || slots.join(',') !== measuredSlots) measureNatural(s);
  const key = layoutKey({ mv: geom, videoW: video?.videoWidth, videoH: video?.videoHeight, wrapW, naturalH, slots });
  if (key === lastKey) return;
  lastKey = key;
  if (!geom) { exitGeometry(); return; }
  // Which inputs have a CVP tile (by slot first), and how much height the untiled strip needs.
  const probe = placeCells(geom, { x: 0, y: 0, w: 1, h: 1 }, { w: 1, h: 1 });
  if (!probe) { exitGeometry(); return; }
  const untiled = s.inputs.filter(i => !tileForInput(probe, i));
  const avail = Math.max(0, naturalH - (untiled.length ? EXTRA_ROW : 0));
  const width = Math.min(wrapW || stack.parentElement.clientWidth, Math.floor(avail * geom.width / geom.height));
  const height = width * geom.height / geom.width;
  stack.style.aspectRatio = `${geom.width} / ${geom.height}`;
  stack.style.width = `${width}px`;
  const cells = placeCells(geom, contentBox(width, height, video.videoWidth, video.videoHeight), { w: width, h: height });
  document.body.classList.add('mv-geom');
  const place = (el, c) => { el.hidden = !c; if (c) Object.assign(el.style, { left: c.left + '%', top: c.top + '%', width: c.width + '%', height: c.height + '%' }); };
  place(pvwCell, cells.find(c => c.kind === 'pvw'));
  place(pgmCell, cells.find(c => c.kind === 'pgm'));
  extra.style.width = `${width}px`;
  for (const el of inputCells) {
    const i = s.inputs.find(x => x.slot === +el.dataset.slot);
    const c = tileForInput(cells, i);
    if (c) { if (el.parentElement !== mv) mv.append(el); place(el, c); }
    else { el.hidden = false; for (const k of ['left', 'top', 'width', 'height']) el.style[k] = ''; if (el.parentElement !== extra) extra.append(el); }
  }
}
new ResizeObserver((entries) => {
  const w = Math.round(entries[0].contentRect.width);
  if (w === wrapW) return;
  wrapW = w; measureNatural(getState()); layoutCells();
}).observe(wrap);
new MutationObserver(() => layoutCells()).observe(document.body, { attributes: true, attributeFilter: ['class'] });
$('#mvLive').addEventListener('resize', () => layoutCells(), true);
$('#mvLive').addEventListener('loadedmetadata', () => layoutCells(), true);

// ---------- scenes ----------
function drawScenes(s) {
  const list = railScenes();
  sections.when('scenes', sceneSig(s, list, pend('sc:')), () => buildScenes(s, list));
}
function buildScenes(s, list) {
  const wrap = $('#scenes'); wrap.innerHTML = '';
  if (!list.length) { wrap.innerHTML = '<div class="hint" style="color:var(--mut)">No scenes reported by CVP yet.</div>'; return; }
  for (const sc of list) {
    const id = sc.id, b = document.createElement('button');
    const st = s.pgm === id ? 'pg' : s.pvw === id ? 'pv' : '';
    b.className = 'sc ' + st + (pending.has('sc:' + id) ? ' pending' : '');
    b.innerHTML = `<div class="th">${st ? `<span class="badge">${st === 'pg' ? 'PGM' : 'PVW'}</span>` : ''}</div><div class="nm">${esc(sc.name)}${sc.key ? `<kbd>${sc.key.toUpperCase()}</kbd>` : ''}</div>`;
    const th = $('.th', b), badge = th.firstChild; renderScene(th, id); if (badge) th.append(badge);
    if (sc.boxes?.some(x => sourceOf(x.src)?.online === false)) b.title = 'Waiting for a guest in this scene';
    b.onclick = () => pick(id);
    wrap.append(b);
  }
}

// Buttons this role may press and the lease does not cover (overlay graphics, Q&A, under the rules CVP advertises;
// owner ruling 2026-12-20) carry .lease-free, so the switcher lock (td.html body.locked) leaves them live. Tile names
// changes the Preview shot: locked. A role that may not press it (a1, producer) keeps it greyed.
export const leaseFree = (action, args) => (leaseFreeFor(me()?.role, action, args, client.leaseRules) ? ' lease-free' : '');

// ---------- lower thirds ----------
const l3State = (r) => r.on ? 'ON AIR ' + Math.floor((Date.now() - r.since) / 1000) + ' s' : sourceOf(r.sourceId)?.tally === 'pvw' ? 'IN PREVIEW SHOT' : 'READY';
function drawL3(s) {
  const sig = [s.l3.rowId, s.l3.autoOutMs, s.l3.rows.map(r => [r.sourceId, r.name, r.title, r.on, r.since, sourceOf(r.sourceId)?.tally]), s.tileNames, pend('l3:'), pending.has('tn'), me()?.role, client.leaseRules];
  sections.when('l3', sig, () => buildL3(s));
}
// The on-air timer ticks in place; the buttons are never replaced for it.
function tickL3(s) {
  for (const r of s.l3.rows) { const st = document.querySelector(`#l3s .gr[data-src="${CSS.escape(r.sourceId)}"] .state`); if (st) st.textContent = l3State(r); }
}
function buildL3(s) {
  const el = $('#l3s'); el.innerHTML = '';
  $('#autoout').textContent = s.l3.autoOutMs ? Math.round(s.l3.autoOutMs / 1000) + ' s' : s.l3.autoOutMs === 0 ? 'off' : '—';
  if (!s.l3.rowId) el.innerHTML = '<div class="hint" style="color:var(--mut);margin-bottom:6px">No Guest lower-third row in this show\'s graphics playlist.</div>';
  for (const r of s.l3.rows) {
    const row = document.createElement('div');
    row.className = 'gr' + (r.on ? ' on' : ''); row.dataset.src = r.sourceId;
    row.innerHTML = `<div><b>${esc(r.name)}</b><small>${esc(r.title)}</small></div><span class="state">${l3State(r)}</span>`;
    const btn = document.createElement('button'), key = 'l3:' + r.sourceId;
    btn.className = 'b ' + (r.on ? 'out' : 'in') + leaseFree(r.on ? 'graphics.playOut' : 'graphics.playIn') + (pending.has(key) ? ' pending' : '');
    btn.textContent = r.on ? 'Out' : 'In';
    btn.onclick = () => cmd(key, r.on ? 'graphics.playOut' : 'graphics.playIn', { rowId: s.l3.rowId, sourceId: r.sourceId });
    row.append(btn); el.append(row);
  }
  const tn = document.createElement('div');
  tn.className = 'gr' + (s.tileNames ? ' on' : '');
  tn.innerHTML = `<div><b>Tile names</b><small>Names on people in the Preview shot</small></div><span class="state">${s.tileNames ? 'ON' : 'OFF'}</span>`;
  const tb = document.createElement('button'); tb.className = 'b tn ' + (s.tileNames ? 'out' : 'in') + leaseFree('scene.tiles.names.set') + (pending.has('tn') ? ' pending' : ''); tb.textContent = s.tileNames ? 'Out' : 'In';
  tb.onclick = () => cmd('tn', 'scene.tiles.names.set', { enabled: !s.tileNames });
  tn.append(tb); el.append(tn);
}

// ---------- Q&A ----------
function drawQA(s) {
  sections.when('qa', [s.qa, pend('qa'), pend('ap'), me()?.role, client.leaseRules, client.link.cvp, !!client.raw], () => buildQA(s));
}
function buildQA(s) {
  const el = $('#qa'); el.innerHTML = '';
  if (!s.qa) {
    // No queue in the view: CVP is offline or has not sent its state yet (say so), or an older CVP sends no Q&A.
    const msg = qaMissingNote({ cvpUp: client.link.cvp === 'up', hasState: !!client.raw });
    el.innerHTML = `<div class="qa"><div class="q" style="color:var(--mut)">${msg}</div></div>`; $('#qacount').textContent = ''; return;
  }
  const onAir = s.qa.items.find(q => q.id === s.qa.currentId) || (s.qa.currentId != null ? { id: s.qa.currentId, text: '(question text not reported)', who: '' } : null);
  const next = s.qa.items.find(q => q.id === s.qa.nextId);
  const card = document.createElement('div');
  card.className = 'qa' + (onAir ? ' on' : '');
  const shown = onAir || next;
  card.innerHTML = shown
    ? `<div class="state" style="color:${onAir ? 'var(--air-tx)' : 'var(--pvw-tx)'}">${onAir ? 'ON AIR · QUESTION ' + esc(onAir.id) : 'NEXT UP · QUESTION ' + esc(next.id)}</div><div class="q">“${esc(shown.text)}”</div><div class="who">${esc(shown.who)}</div>`
    : `<div class="q" style="color:var(--mut)">No approved questions. Approve one below to queue it.</div>`;
  const row = document.createElement('div'); row.className = 'row';
  const out = document.createElement('button'); out.className = 'b out' + leaseFree('qa.out') + (pending.has('qaOut') ? ' pending' : ''); out.textContent = 'Out'; out.disabled = !onAir;
  out.onclick = () => cmd('qaOut', 'qa.out', {});
  const inn = document.createElement('button'); inn.className = 'b in' + leaseFree(onAir ? 'qa.next' : 'qa.in') + (pending.has('qaIn') ? ' pending' : '');
  inn.textContent = onAir ? (next ? 'Next question in' : 'No next question') : 'Question in'; inn.disabled = !next;
  inn.onclick = () => (onAir ? cmd('qaIn', 'qa.next', {}) : cmd('qaIn', 'qa.in', { id: next.id }));
  row.append(out, inn); card.append(row); el.append(card);
  for (const q of s.qa.items) {
    if (q.id === s.qa.currentId || (onAir == null && q.id === s.qa.nextId)) continue;
    const r = document.createElement('div'); r.className = 'qrow';
    r.innerHTML = `<span class="tag ${q.approved ? 'ok' : 'wait'}">${q.id === s.qa.nextId ? 'NEXT' : q.approved ? 'APPROVED' : 'WAITING'}</span><span class="t" title="${esc(q.text)}">“${esc(q.text)}”</span>`;
    if (!q.approved) { const a = document.createElement('button'); a.className = 'b in' + leaseFree('qa.approve') + (pending.has('ap' + q.id) ? ' pending' : ''); a.textContent = 'Approve'; a.onclick = () => cmd('ap' + q.id, 'qa.approve', { id: q.id }); r.append(a); }
    el.append(r);
  }
  const rest = s.qa.items.filter(q => q.id !== s.qa.currentId);
  $('#qacount').textContent = `${rest.filter(q => q.approved).length} approved · ${rest.filter(q => !q.approved).length} waiting`;
}

// ---------- engine events: a guest's input came online ----------
function drawToasts() {
  sections.when('toasts', [events().map(a => [a.id, a.name, a.slot, a.sourceId]), railScenes().map(sc => [sc.id, sc.name, sc.boxes?.map(b => b.src)])], buildToasts);
}
function tickToasts() {
  for (const a of events()) { const t = document.querySelector(`#toasts .toast[data-id="${CSS.escape(String(a.id))}"] .ago`); if (t) t.textContent = Math.floor((Date.now() - a.at) / 1000) + ' s ago'; }
}
function buildToasts() {
  const el = $('#toasts'); el.innerHTML = '';
  for (const a of events()) {
    const t = document.createElement('div'); t.className = 'toast'; t.dataset.id = String(a.id);
    const ago = Math.floor((Date.now() - a.at) / 1000);
    const has = railScenes().filter(sc => sc.boxes?.some(b => b.src === a.sourceId));
    const best = [...has].sort((x, y) => y.boxes.length - x.boxes.length)[0];
    t.innerHTML = `<b>${esc(a.name)} joined on input ${a.slot}</b><span><span class="ago">${ago} s ago</span>${has.length ? ` — ${esc(has.map(h => h.name).join(' and '))} now ${has.length > 1 ? 'have' : 'has'} this guest` : ''}. Stays lit until you acknowledge.</span>`;
    const acts = document.createElement('div'); acts.className = 'acts';
    const ok = document.createElement('button'); ok.className = 'b'; ok.innerHTML = 'Acknowledge <kbd>A</kbd>'; ok.onclick = () => ackEvent(a.id);
    acts.append(ok);
    if (best) { const pv = document.createElement('button'); pv.className = 'b in'; pv.textContent = 'Preview ' + best.name; pv.onclick = () => { ackEvent(a.id); pick(best.id); }; acts.append(pv); }
    t.append(acts); el.append(t);
  }
}

// ---------- commands ----------
function cmd(key, action, args) {
  pending.add(key); redraw();
  return send(action, args).then((r) => { pending.delete(key); redraw(); return r; });
}
function guard() { if (canSwitch()) return true; notify(getState().lease ? `${getState().lease.holderName} has the switcher.` : 'Your role cannot use the switcher.', 'err'); return false; }
function pick(sceneId) {
  if (!guard()) return;
  const s = getState();
  if (s.pvw === sceneId) return take('auto');
  pending.add('pvw'); cmd('sc:' + sceneId, 'scene.select', { sceneId }).then(() => { pending.delete('pvw'); redraw(); });
}
// Tap an input: full-frame to Preview; tap again while it is the Preview shot: take it.
function pickInput(slot) {
  if (!guard()) return;
  const s = getState(), i = s.inputs.find(x => x.slot === slot); if (!i) return;
  const pv = sceneDef(s.pvw);
  const solo = pv?.soloSourceId ? pv.soloSourceId === i.sourceId : (!!pv?.hidden && i.tally === 'pvw' && s.inputs.filter(x => x.tally === 'pvw').length === 1);
  if (solo) return take('auto');
  pending.add('pvw'); cmd('in:' + slot, 'input.preview', { slot }).then(() => { pending.delete('pvw'); redraw(); });
}
let busy = false;
async function take(kind) {
  if (busy || !guard()) return; busy = true;
  const s = getState();
  const dur = kind === 'cut' ? 0 : (s.trans?.type === 'cut' ? 0 : s.trans?.durationMs || 0);
  fadeMs = dur;
  $(kind === 'cut' ? '#cut' : '#auto').classList.add('pending');
  const r = await send('transport.' + kind, {});   // engine acks first; then the picture moves
  if (r.ok) await animate(dur);
  $('#cut').classList.remove('pending'); $('#auto').classList.remove('pending');
  busy = false; fadeMs = 0;
}
// T-bar travel, driven by what the engine took.
function animate(ms) {
  return new Promise(res => {
    const h = $('#handle'), track = $('#tbar');
    if (!ms) { res(); return; }
    const start = performance.now(); const range = track.clientHeight - 36;
    const fromBottom = h.dataset.at === 'top';
    const step = (t) => { const p = Math.min(1, (t - start) / ms); const pos = fromBottom ? (1 - p) : p; h.style.bottom = (12 + pos * range) + 'px'; if (p < 1) requestAnimationFrame(step); else { h.dataset.at = fromBottom ? 'bottom' : 'top'; res(); } };
    requestAnimationFrame(step);
  });
}
// Manual T-bar: CVP has no transition-position input yet, so dragging past 95% sends a Cut; release earlier and it springs back.
(() => {
  const h = $('#handle'), track = $('#tbar'); let drag = null;
  h.addEventListener('pointerdown', e => { if (!canSwitch()) return; drag = { y: e.clientY, b: parseFloat(getComputedStyle(h).bottom) }; h.setPointerCapture(e.pointerId); });
  h.addEventListener('pointermove', e => { if (!drag) return; const range = track.clientHeight - 36; const nb = Math.max(12, Math.min(12 + range, drag.b + (drag.y - e.clientY))); h.style.bottom = nb + 'px'; const p = (nb - 12) / range; const lay = $('.layer', pgmCell); lay.style.opacity = String(1 - (h.dataset.at === 'top' ? 1 - p : p) * .9); });
  h.addEventListener('pointerup', async () => { if (!drag) return; const range = track.clientHeight - 36; const p = (parseFloat(h.style.bottom) - 12) / range; const done = h.dataset.at === 'top' ? p < .05 : p > .95; drag = null; $('.layer', pgmCell).style.opacity = ''; if (done) { h.dataset.at = h.dataset.at === 'top' ? 'bottom' : 'top'; await send('transport.cut', {}); } h.style.bottom = (h.dataset.at === 'top' ? 12 + range : 12) + 'px'; });
})();

// ---------- rail & keys ----------
function drawRail(s) {
  document.querySelectorAll('[data-tt]').forEach(b => { b.setAttribute('aria-pressed', String(s.trans?.type === b.dataset.tt)); b.classList.toggle('pending', pending.has('tt')); });
  $('#rate').textContent = s.trans ? toFrames(s.trans.durationMs) + 'f' : '—';
  $('#ftb').setAttribute('aria-pressed', String(!!s.ftb)); $('#ftb').classList.toggle('pending', pending.has('ftb'));
}
document.querySelectorAll('[data-tt]').forEach(b => b.onclick = () => { const t = getState().trans; cmd('tt', 'transport.transition.set', { type: b.dataset.tt, durationMs: t?.durationMs ?? toMs(15) }); });
const RATES = [8, 15, 30, 45];
$('#rate').onclick = () => { const t = getState().trans; const f = toFrames(t?.durationMs ?? 0); const nf = RATES[(RATES.indexOf(f) + 1) % RATES.length] ?? 15; cmd('tt', 'transport.transition.set', { type: t?.type === 'cut' || !t ? 'fade' : t.type, durationMs: toMs(nf) }); };
$('#cut').onclick = () => take('cut');
$('#auto').onclick = () => take('auto');
$('#ftb').onclick = () => cmd('ftb', 'transport.ftb.set', { enabled: !getState().ftb });
pvwCell.onclick = (e) => { if (e.target.closest('a')) return; take('auto'); };
if (demo) {
  $('#drop').onclick = () => demo.dropLink();
  $('#resetBtn').onclick = () => demo.reset();
  $('#other').onclick = () => demo.otherTakesSwitcher();
}
document.querySelectorAll('[data-tab]').forEach(t => t.onclick = () => {
  document.querySelectorAll('[data-tab]').forEach(x => x.classList.toggle('sel', x === t));
  document.querySelectorAll('.drawer .col').forEach((c, i) => c.classList.toggle('show', i === +t.dataset.tab));
});
addEventListener('keydown', e => {
  if (e.target.closest?.('input,textarea') || e.metaKey || e.ctrlKey) return;
  const k = e.key.toLowerCase();
  if (k === ' ') { e.preventDefault(); take('cut'); }
  else if (k === 'enter') { e.preventDefault(); take('auto'); }
  else if (/^[1-9]$/.test(k)) { if (getState().inputs.some(i => i.slot === +k)) pickInput(+k); }
  else if (k === 'a') { const a = events()[0]; if (a) ackEvent(a.id); }
  else if (k === 'f') qfOpen();
  else if (k.startsWith('arrow') && qf.classList.contains('open')) e.preventDefault();
  else { const sc = railScenes().find(v => v.key === k); if (sc) pick(sc.id); }
});

// ---------- quick frame (Preview only: moves are live there; Program is never touched) ----------
const qf = $('#qf');
let qfSel = null, qfDraft = null, qfLast = 0, qfTrail = null, qfScene = null;
function qfOpen(open = !qf.classList.contains('open')) {
  qf.classList.toggle('open', open);
  if (open) { const boxes = sceneDef(getState().pvw)?.boxes || []; const i = boxes.findIndex(b => PEOPLE(b.src) && b.src === 'dev'); qfPick(i >= 0 ? i : boxes.findIndex(b => PEOPLE(b.src))); }
  else { qfSel = null; qfDraft = null; redraw(); }
}
function qfBlocked() {
  const s = getState();
  if (!sceneDef(s.pvw)?.boxes) return 'CVP has not reported this scene\'s layout, so it cannot be framed from here yet.';
  if (s.pvw === s.pgm) return 'This scene is also on Program. Use Full framing and Apply on air.';
  if (!canSwitch()) return 'Someone else has the switcher.';
  return null;
}
function qfPick(i) {
  const s = getState(); qfScene = s.pvw;
  const b = sceneDef(s.pvw)?.boxes?.[i];
  qfSel = b ? i : null; qfDraft = b ? { ...framingFor(s.pvw, i) } : null;
  qfPeople(); qfPaint();
}
function qfPeople() {
  const s = getState(), el = $('#qfPeople'); el.innerHTML = '';
  (sceneDef(s.pvw)?.boxes || []).forEach((b, i) => {
    if (!PEOPLE(b.src)) return;
    const btn = document.createElement('button'); btn.className = 'b'; btn.textContent = sourceOf(b.src)?.short || b.src;
    btn.setAttribute('aria-pressed', i === qfSel); btn.onclick = () => qfPick(i); el.append(btn);
  });
  const why = qfBlocked();
  $('.hint', qf).textContent = why || 'Moves are live on Preview only. Push further to move faster; let go to stop. Arrow keys and a USB controller also work.';
  $('#qfFull').href = pageHref('frame', { scene: s.pvw || '' });
  $('#qfAuto').disabled = !caps.autoCentre || !!why; $('#qfAuto').title = caps.autoCentre ? '' : 'Needs the face position from CVP, which it does not report yet';
  $('#qfReset').disabled = !!why;
}
function qfPaint() {
  const boxes = pvwCell.querySelectorAll('.box');
  boxes.forEach((bx, i) => bx.classList.toggle('qsel', i === qfSel && qf.classList.contains('open')));
  const f = boxes[qfSel]?.querySelector('.feed');
  if (f && qfDraft) { f.style.setProperty('--x', qfDraft.x); f.style.setProperty('--y', qfDraft.y); f.style.setProperty('--z', qfDraft.z); }
}
// Throttled to one command per 120 ms (the gateway allows 30 invokes per second).
function qfSend() {
  if (qfSel == null || qfBlocked()) return;
  const s = getState(), sceneId = s.pvw, i = qfSel, b = sceneDef(sceneId).boxes[i];
  const go = () => { qfLast = performance.now(); send('scene.route.framing.set', { sceneId, routeIndex: b.routeIndex, ...toWire(qfDraft, sceneId, i), glideMs: 0, scope: 'scene' }); };
  clearTimeout(qfTrail);
  if (performance.now() - qfLast > 120) go(); else qfTrail = setTimeout(go, 120);
}
const qfJ = joystick($('#qfJoy')), qfR = rocker($('#qfRock'));
driver({ joy: qfJ, rock: qfR, get: () => (qf.classList.contains('open') && qfSel != null && !qfBlocked() ? qfDraft : null), set: (f) => { qfDraft = clampDraft(f, getState().pvw, qfSel); qfPaint(); qfSend(); }, onPredict: (to) => { const bx = pvwCell.querySelectorAll('.box')[qfSel]; if (bx) landing(bx, to); }, onIdle: qfSend });
$('#qfClose').onclick = () => qfOpen(false);
$('#qfReset').onclick = () => { if (qfDraft) { qfDraft = { x: 0, y: 0, z: 1 }; qfPaint(); qfSend(); } };
$('#qfAuto').onclick = () => {
  const b = sceneDef(getState().pvw)?.boxes?.[qfSel]; const look = b && sourceOf(b.src)?.look; if (!look) return;
  const z = Math.max(qfDraft.z, 1.15);
  qfDraft = clampDraft({ x: -(look.sx || 0) * z, y: -(look.sy || 0) * z + 4, z }, getState().pvw, qfSel);
  const bx = pvwCell.querySelectorAll('.box')[qfSel], f = bx?.querySelector('.feed'); if (bx) landing(bx, null); if (f) { f.style.setProperty('--move', '.5s'); setTimeout(() => f.style.removeProperty('--move'), 550); }
  qfPaint(); qfSend();
};
mv.addEventListener('click', (e) => { const a = e.target.closest('[data-qf]'); if (a) { e.preventDefault(); e.stopPropagation(); qfOpen(true); } }, true);

function redraw() {
  const s = getState();
  drawMV(s); drawScenes(s); drawL3(s); drawQA(s); drawToasts(); drawRail(s);
  $('#showName').textContent = showTitle();
  $('#frameLink').href = pageHref('frame', { scene: s.pvw || '' });
  $('#rec').innerHTML = demo ? 'REC <b>ISO 6</b>' : `REC <b>${s.outputs.recording ? 'ON' : 'OFF'}</b>`;
  if (qf.classList.contains('open')) { if (s.pvw !== qfScene) qfPick(0); else { qfPeople(); qfPaint(); } }
}
subscribe((s, e) => { if (['init', 'state', 'events', 'link'].includes(e.kind)) redraw(); });
setInterval(() => {
  $('#clock').textContent = airLabel(); const pc = $('#pgmclock'); if (pc) pc.textContent = clock();
  const s = getState(); if (s.l3.rows.some(r => r.on)) tickL3(s); if (events().length) tickToasts();
}, 1000);
// Live multiview (gateway mode). TD and producer view the picture only: no audio track, so the
// browser never delays the video for lip-sync.
mountVideo({ host: $('#mvLive'), note: $('#mvNote'), pill: $('#vidPill'), suffix: 'The boxes below are the layout CVP reports, not pictures.' });
mountChrome();
$('#popMv').href = pageHref('td', { view: 'mv' });
