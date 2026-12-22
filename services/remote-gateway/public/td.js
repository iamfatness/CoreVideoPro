// TD switcher: CoreVideo Pro's Studio page, remote. Renders engine truth (getState) and sends contract actions; a control
// shows pending until CVP's reply and the matching state frame have both arrived.
//
// The multiview IS the switcher: tap an input tile = Preview, tap it again = Take; tap Preview = Take. Its tiles are
// CVP's own (state.multiview), or the same layout computed from the inputs before CVP reports geometry (mvlayout.js).
// Tap targets are built only when the tile structure changes and painted in place on every state frame: rebuilding
// them per frame lost taps with 10 Zoom guests (2026-12-20), because a frame between press and release removed the
// element under the pointer.
import { leaseFreeFor, qaMissingNote } from './client.js';
import { getState, subscribe, send, renderScene, clock, airLabel, demo, caps, sceneDef, railScenes, sourceOf, framingFor, clampDraft, toWire, mountChrome, renderSource, events, ackEvent, canSwitch, pageHref, showTitle, notify, mountVideo, mountCrop, me, client, allowed } from './engine.js';
import { busTile, cropRegion } from './previewcrop.js';
import { tileCropControl } from './tilecrop.js';
import { joystick, rocker, driver, landing } from './joystick.js';
import { contentBox, multiviewTiles, structureKey } from './mvlayout.js';
import { Redraw } from './redraw.js';
import { sceneSig } from './sigs.js';
const $ = (s, r = document) => r.querySelector(s);
const params = new URLSearchParams(location.search);
if (params.get('view') === 'mv') document.body.classList.add('only-mv');
const pending = new Set();   // keys of things waiting for engine ack
// Sections are rebuilt only when what they show changes (CVP pushes ~2 state frames a second, more on a busy show; a
// rebuild between press and release lost the click: rehearsal 2026-12-20, lower-third Out and multiview taps).
const sections = new Redraw();
const pend = (prefix) => [...pending].filter(k => k.startsWith(prefix)).sort();
const esc = (t) => String(t ?? '').replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
const PEOPLE = (src) => { const s = sourceOf(src); return s && !/screen|bars|none/.test(s.look?.kind || '') && !/screen|share|media|bars|colou?r|slate/i.test(s.inputKind || ''); };
const TYPE_LABEL = { cut: 'Cut', fade: 'Fade', dip: 'Dip', wipe: 'Wipe' };
const TIMES = [300, 500, 750, 1000, 1500];
// Write a DOM value only when it changed: a paint never touches a node that already shows the right thing.
const setText = (el, v) => { v = String(v ?? ''); if (el && el.textContent !== v) el.textContent = v; };
const setClass = (el, v) => { if (el && el.className !== v) el.className = v; };
const setHidden = (el, v) => { if (el && el.hidden !== !!v) el.hidden = !!v; };
const setAttr = (el, k, v) => { v = String(v); if (el && el.getAttribute(k) !== v) el.setAttribute(k, v); };
const keyFor = (slot) => (slot >= 1 && slot <= 9 ? String(slot) : slot === 10 ? '0' : '');

// Buttons this role may press and the lease does not cover (overlay graphics, Q&A, under the rules CVP advertises;
// owner ruling 2026-12-20) carry .lease-free, so the switcher lock (td.html body.locked) leaves them live. Tile names
// changes the Preview shot: locked. A role that may not press it (a1, producer) keeps it greyed.
export const leaseFree = (action, args) => (leaseFreeFor(me()?.role, action, args, client.leaseRules) ? ' lease-free' : '');

// ---------- multiview ----------
const box = $('#mvbox'), tilesEl = $('#mvTiles'), picEl = $('#mvPic'), extraEl = $('#mvExtra');
let plan = { from: 'page', width: 1920, height: 1080, tiles: [], untiled: [] };
let tileEls = new Map();      // tile id -> { el, parts, pic }

function tileParts(el, big) {
  el.innerHTML = `<div class="ghost"></div><span class="key"></span><span class="flag" hidden></span>${big ? '<div class="tmeta"><span></span></div>' : ''}<div class="pring"></div><div class="pnote">SENT · WAITING FOR CVP</div><div class="nb"><span class="nm"></span><span class="sub"></span></div>`;
  return { ghost: $('.ghost', el), key: $('.key', el), flag: $('.flag', el), meta: $('.tmeta span', el), nm: $('.nm', el), sub: $('.sub', el) };
}
const pct = (v) => (v * 100) + '%';
function buildTiles() {
  tilesEl.textContent = ''; picEl.textContent = ''; extraEl.textContent = ''; tileEls = new Map();
  box.style.setProperty('--mv-aw', plan.width); box.style.setProperty('--mv-ah', plan.height);
  const make = (t, host, mini = false) => {
    const big = t.kind !== 'input';
    const el = document.createElement(t.kind === 'pgm' ? 'div' : 'button');
    el.className = 'tile'; el.dataset.id = t.id; if (t.slot != null) el.dataset.slot = t.slot;
    if (!mini) Object.assign(el.style, { left: pct(t.x), top: pct(t.y), width: pct(t.w), height: pct(t.h) });
    if (t.kind === 'pgm') el.setAttribute('role', 'img');
    const parts = tileParts(el, big);
    if (t.kind === 'pvw') el.onclick = () => take('auto');
    else if (t.kind === 'input') el.onclick = () => pickInput(t.slot, t.sourceId);
    host.append(el);
    let pic = null;
    if (!mini) {
      pic = document.createElement('div'); pic.className = 'pt'; pic.dataset.id = t.id;
      Object.assign(pic.style, { left: pct(t.x), top: pct(t.y), width: pct(t.w), height: pct(t.h) });
      pic.innerHTML = '<div class="layer"></div>'; picEl.append(pic);
    }
    tileEls.set(t.id, { el, parts, pic: pic && pic.firstChild, t, big });
  };
  for (const t of plan.tiles) make(t, tilesEl);
  for (const i of plan.untiled) make({ id: 'in:' + i.slot, kind: 'input', slot: i.slot, sourceId: i.sourceId, label: i.name }, extraEl, true);
  setHidden(extraEl, !plan.untiled.length);
  picSigs.invalidate(); lastPgm = null;
  qfPaint();
}

// Every state frame: tally, names, keys, flags and pending marks, in place. Never replaces a node.
function paintTiles(s) {
  const joinedNow = new Set(events().map(e => e.slot));
  const trans = s.trans ? (s.trans.type === 'cut' ? 'CUT' : `${(TYPE_LABEL[s.trans.type] || s.trans.type).toUpperCase()} ${s.trans.durationMs} ms`) : '';
  const sw = canSwitch();
  for (const [id, { el, parts, t, big }] of tileEls) {
    if (t.kind === 'pvw' || t.kind === 'pgm') {
      const isPvw = t.kind === 'pvw', name = sceneDef(isPvw ? s.pvw : s.pgm)?.name || '—';
      setClass(el, `tile big ${isPvw ? 'pv sw-ctl' : 'pg'}${isPvw && pending.has('pvw') ? ' pending' : ''}`);
      setText(parts.nm, isPvw ? 'PREVIEW' : 'PROGRAM'); setText(parts.sub, '· ' + name + (!isPvw && s.ftb ? ' · FTB' : ''));
      setText(parts.ghost, name); setText(parts.key, isPvw ? 'Enter' : ''); setHidden(parts.key, !isPvw);
      setText(parts.meta, isPvw ? trans : clock()); setHidden(parts.meta, isPvw && !trans);
      if (isPvw) setAttr(el, 'aria-label', `Preview: ${name}. Take it to Program.`);
      else setAttr(el, 'aria-label', `Program: ${name}`);
      continue;
    }
    const i = s.inputs.find(x => x.slot === t.slot) || (t.slot == null ? s.inputs.find(x => x.sourceId === t.sourceId) : null);
    const name = i ? (sourceOf(i.sourceId)?.short || i.name) : t.label;
    const tally = i?.tally === 'pgm' ? ' pg' : i?.tally === 'pvw' ? ' pv' : '';
    setClass(el, 'tile sw-ctl' + tally + (i && pending.has('in:' + i.slot) ? ' pending' : '') + (el.parentElement === extraEl ? ' mini' : ''));
    setText(parts.nm, name); setText(parts.sub, '');
    setText(parts.ghost, (i ? i.slot + ' · ' : '') + name);
    setText(parts.key, i ? keyFor(i.slot) : ''); setHidden(parts.key, !(i && keyFor(i.slot)));
    const look = i && sourceOf(i.sourceId)?.look;
    const flag = !i ? '' : joinedNow.has(i.slot) ? 'JOINED' : i.online === false ? 'WAITING' : (look?.clip ? 'READY 0:12' : '');
    setText(parts.flag, flag); setHidden(parts.flag, !flag); setClass(parts.flag, 'flag' + (flag === 'WAITING' ? ' wait' : ''));
    const solo = i && isSoloPreview(s, i);
    setAttr(el, 'aria-label', i ? `Input ${i.slot} ${name}${i.tally === 'pgm' ? ', on Program' : i.tally === 'pvw' ? ', in Preview' : ''}. ${solo ? 'Take it to Program.' : 'Put it in Preview.'}` : name);
    if (!sw) el.title = ''; else el.title = solo ? 'Tap again to take it' : 'Tap to preview, tap again to take';
  }
}

// The picture under the tiles. Demo: the stand-in show (synthetic pictures, never real video). Live: CVP's video plays
// under the tiles and only the Preview scene's boxes are drawn (invisible) so Quick frame can mark who it moves.
const picSigs = new Redraw();
let lastPgm = null, lastPgmFraming = null, fadeMs = 0;
function drawPics(s) {
  const synthetic = caps.video === 'synthetic';
  for (const [id, { pic, t }] of tileEls) {
    if (!pic) continue;
    if (t.kind === 'pvw') picSigs.when(id, [s.pvw, sceneDef(s.pvw), s.sources, s.tileNames], () => renderScene(pic, s.pvw));
    else if (!synthetic) picSigs.when(id, [null], () => { pic.textContent = ''; });
    else if (t.kind === 'pgm') drawPgm(s, pic);
    else {
      const i = s.inputs.find(x => x.slot === t.slot);
      const src = i?.sourceId;
      picSigs.when(id, [src, sourceOf(src), sceneDef('in:' + src)], () => { if (sceneDef('in:' + src)?.boxes) renderScene(pic, 'in:' + src); else renderSource(pic, src); });
    }
  }
}
function drawPgm(s, pl) {
  const pdef = sceneDef(s.pgm), sig = JSON.stringify(pdef?.boxes?.map(b => b.framing) || null);
  const changed = picSigs.when('pgm', [s.pgm, pdef, s.sources, s.l3.rows.map(r => r.on), s.qa?.currentId, s.ftb, s.tileNames], () => {
    const old = [...pl.querySelectorAll('.box .feed')].map(f => ['--x', '--y', '--z'].map(k => f.style.getPropertyValue(k)));
    renderScene(pl, s.pgm, { overlays: true });
    // Program reframes glide over the time CVP reports for the route (Apply on air = 1 s eased).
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
  });
  if (changed && lastPgm && s.pgm !== lastPgm && fadeMs) { pl.style.transition = 'none'; pl.style.opacity = '0'; pl.offsetWidth; pl.style.transition = `opacity ${fadeMs}ms linear`; pl.style.opacity = '1'; }
  lastPgmFraming = sig; lastPgm = s.pgm;
}

// While CVP's video plays, the tiles sit inside the picture's real box (object-fit: contain); without video, the whole
// box (it already has the canvas aspect). Styles are written only when the box moved.
let placed = '';
function placeLayers() {
  const video = $('#mvLive video');
  const playing = document.body.classList.contains('video-playing') && video?.videoWidth > 0;
  const w = box.clientWidth, h = box.clientHeight;
  const r = playing ? contentBox(w, h, video.videoWidth, video.videoHeight) : { x: 0, y: 0, w, h };
  const k = [r.x, r.y, r.w, r.h, w, h].map(v => Math.round(v)).join(',');
  if (k === placed || !w || !h) return;
  placed = k;
  for (const el of [tilesEl, picEl]) Object.assign(el.style, { left: pct(r.x / w), top: pct(r.y / h), width: pct(r.w / w), height: pct(r.h / h), right: 'auto', bottom: 'auto' });
}
new ResizeObserver(() => placeLayers()).observe(box);
new MutationObserver(() => placeLayers()).observe(document.body, { attributes: true, attributeFilter: ['class'] });
$('#mvLive').addEventListener('resize', () => placeLayers(), true);
$('#mvLive').addEventListener('loadedmetadata', () => placeLayers(), true);

function drawMV(s) {
  plan = multiviewTiles(s);
  sections.when('mvtiles', structureKey(plan), buildTiles);
  paintTiles(s);
  drawPics(s);
  const n = s.inputs.length;
  setText($('#mvTag'), n ? `${n} input${n === 1 ? '' : 's'}${plan.from === 'cvp' ? '' : ' · layout from inputs'}` : 'no inputs');
}

// ---------- scenes ----------
function drawScenes(s) {
  const list = railScenes();
  sections.when('scenes', sceneSig(s, list, pend('sc:')), () => buildScenes(s, list));
  setText($('#busPg'), sceneDef(s.pgm)?.name || '—'); setText($('#busPv'), sceneDef(s.pvw)?.name || '—');
}
function buildScenes(s, list) {
  const wrap = $('#scenes'); wrap.textContent = '';
  if (!list.length) { wrap.innerHTML = '<div class="empty">No scenes reported by CVP yet.</div>'; return; }
  list.forEach((sc, k) => {
    const id = sc.id, b = document.createElement('button');
    const st = s.pgm === id ? 'pg' : s.pvw === id ? 'pv' : '';
    b.className = 'sc sw-ctl ' + st + (pending.has('sc:' + id) ? ' pending' : '');
    b.innerHTML = `<span class="n">${k + 1}</span><span class="tx"><span class="nm">${esc(sc.name)}</span><span class="lay">${esc(sc.layout || '')}</span></span><span class="st"><span class="chip">${st === 'pg' ? 'PGM' : st === 'pv' ? 'PVW' : 'IDLE'}</span>${sc.key ? `<kbd>${sc.key.toUpperCase()}</kbd>` : ''}</span>`;
    b.setAttribute('aria-label', `${sc.name}${st === 'pg' ? ', on Program' : st === 'pv' ? ', in Preview: take it' : ''}`);
    if (sc.boxes?.some(x => sourceOf(x.src)?.online === false)) b.title = 'Waiting for a guest in this scene';
    b.onclick = () => pick(id);
    wrap.append(b);
  });
}

// ---------- graphics: on air, overlays, lower thirds ----------
// A guest's lower third draws over that guest, so (as in CVP Studio) it plays only while the guest is in the Program shot.
const inProgram = (r) => sourceOf(r.sourceId)?.tally === 'pgm';
const l3State = (r) => r.on ? 'ON AIR ' + Math.floor((Date.now() - r.since) / 1000) + ' s' : inProgram(r) ? 'READY' : 'NOT ON PGM';
function drawGfx(s) {
  sections.when('onair', [s.l3.rows.map(r => [r.sourceId, r.name, r.on]), s.qa?.currentId ?? null, s.tileNames, s.overlays, pend('l3:'), pend('ov:'), pending.has('qaOut'), pending.has('tn'), me()?.role, client.leaseRules], () => buildOnAir(s));
  sections.when('overlays', [s.overlays, pend('ov:'), me()?.role, client.leaseRules], () => buildOverlays(s));
  sections.when('l3', [s.l3.rowId, s.l3.autoOutMs, s.l3.rows.map(r => [r.sourceId, r.name, r.title, r.on, r.since, sourceOf(r.sourceId)?.tally, sourceOf(r.sourceId)?.n]), s.tileNames, sceneDef(s.pvw)?.name, pend('l3:'), pending.has('tn'), me()?.role, client.leaseRules], () => buildL3(s));
  const on = s.l3.rows.filter(r => r.on).length + (s.qa?.currentId != null ? 1 : 0) + (s.tileNames ? 1 : 0) + s.overlays.filter(o => o.on).length;
  setText($('#gfxCount'), on + ' ON AIR');
  $('#gdLt').classList.toggle('on', s.l3.rows.some(r => r.on)); $('#gdQa').classList.toggle('on', s.qa?.currentId != null); $('#gdTn').classList.toggle('on', !!s.tileNames);
  $('#hideAll').className = 'mini gx' + leaseFree('graphics.playOutAll') + (pending.has('hideAll') ? ' pending' : '');
  $('#hideAll').disabled = !on;
}
function rb(label, cls, key, onclick, title = '') {
  const b = document.createElement('button'); b.className = 'rb ' + cls + (pending.has(key) ? ' pending' : ''); b.textContent = label; if (title) b.title = title; b.onclick = onclick; return b;
}
function buildOnAir(s) {
  const el = $('#onair'); el.textContent = '';
  const chip = (text, btn) => { const c = document.createElement('span'); c.className = 'oachip'; c.textContent = text; c.append(btn); el.append(c); };
  for (const r of s.l3.rows.filter(x => x.on))
    chip('Lower third · ' + r.name, rb('Out', 'out gx' + leaseFree('graphics.playOut'), 'l3:' + r.sourceId, () => cmd('l3:' + r.sourceId, 'graphics.playOut', { rowId: s.l3.rowId, sourceId: r.sourceId })));
  for (const o of s.overlays.filter(x => x.on))
    chip(o.name, rb('Out', 'out gx' + (o.tied ? '' : leaseFree('graphics.playOut')), 'ov:' + o.id, () => cmd('ov:' + o.id, 'graphics.playOut', { rowId: o.id })));
  if (s.qa?.currentId != null) chip('Q&A · question ' + s.qa.currentId, rb('Out', 'out gx' + leaseFree('qa.out'), 'qaOut', () => cmd('qaOut', 'qa.out', {})));
  if (s.tileNames) chip('Participant names', rb('Out', 'out sw-ctl', 'tn', () => cmd('tn', 'scene.tiles.names.set', { enabled: false })));
  if (!el.childElementCount) el.innerHTML = '<span class="oaempty">Nothing on Program.</span>';
}
// Logo, LIVE bug, sponsor and title rows of CVP's graphics playlist: In and Out on Program. A row tied to scenes is a
// switcher call (CVP resolves the target), so it stays under the lease.
function buildOverlays(s) {
  const el = $('#overlays'); el.textContent = '';
  for (const o of s.overlays) {
    const c = document.createElement('span'); c.className = 'brc' + (o.on ? ' on' : '');
    const b = document.createElement('button'); b.className = 'sw gx' + (o.tied ? '' : leaseFree(o.on ? 'graphics.playOut' : 'graphics.playIn')) + (pending.has('ov:' + o.id) ? ' pending' : '');
    b.setAttribute('role', 'switch'); b.setAttribute('aria-checked', String(o.on)); b.setAttribute('aria-label', o.name + (o.on ? ' on Program' : ''));
    b.onclick = () => cmd('ov:' + o.id, o.on ? 'graphics.playOut' : 'graphics.playIn', { rowId: o.id });
    const n = document.createElement('b'); n.textContent = o.name;
    c.append(n, b); el.append(c);
  }
  el.hidden = !s.overlays.length;
}
// The on-air timer ticks in place; the buttons are never replaced for it.
function tickL3(s) {
  for (const r of s.l3.rows) { const st = document.querySelector(`#l3s .row[data-src="${CSS.escape(r.sourceId)}"] .rst`); if (st) st.textContent = l3State(r); }
}
function buildL3(s) {
  const el = $('#l3s'); el.textContent = '';
  $('#autoout').textContent = s.l3.autoOutMs ? Math.round(s.l3.autoOutMs / 1000) + ' s' : s.l3.autoOutMs === 0 ? 'off' : '—';
  // Participant names (Tile names): names on the people in the Preview shot. It changes the shot: switcher call.
  const tn = document.createElement('div');
  tn.className = 'row tnrow' + (s.tileNames ? ' on' : '');
  tn.innerHTML = `<span class="rtx"><b>Participant names</b><small>on ${esc(sceneDef(s.pvw)?.name || 'Preview')} (Preview)</small></span><span class="rst">${s.tileNames ? 'ON' : 'OFF'}</span>`;
  const tb = document.createElement('button'); tb.className = 'sw tn sw-ctl' + leaseFree('scene.tiles.names.set') + (pending.has('tn') ? ' pending' : '');
  tb.setAttribute('role', 'switch'); tb.setAttribute('aria-checked', String(!!s.tileNames)); tb.setAttribute('aria-label', 'Participant names');
  tb.onclick = () => cmd('tn', 'scene.tiles.names.set', { enabled: !s.tileNames });
  tn.append(tb); el.append(tn);
  if (!s.l3.rowId) { const h = document.createElement('div'); h.className = 'hint'; h.textContent = 'No Guest lower-third row in this show\'s graphics playlist.'; el.append(h); }
  for (const r of s.l3.rows) {
    const row = document.createElement('div'), off = !r.on && !inProgram(r);
    row.className = 'row' + (r.on ? ' on' : '') + (off ? ' off' : ''); row.dataset.src = r.sourceId;
    row.innerHTML = `<span class="n" title="Input">${esc(sourceOf(r.sourceId)?.n ?? '')}</span><span class="rtx"><b>${esc(r.name)}</b>${r.title ? `<small>${esc(r.title)}</small>` : ''}</span><span class="rst">${l3State(r)}</span>`;
    const key = 'l3:' + r.sourceId, btn = document.createElement('button');
    btn.className = 'rb gx ' + (r.on ? 'out' : 'in') + leaseFree(r.on ? 'graphics.playOut' : 'graphics.playIn') + (pending.has(key) ? ' pending' : '');
    btn.textContent = r.on ? 'Out' : 'In';
    btn.disabled = off;
    btn.setAttribute('aria-label', `${r.on ? 'Take out' : 'Play in'} the lower third for ${r.name}`);
    btn.onclick = () => cmd(key, r.on ? 'graphics.playOut' : 'graphics.playIn', { rowId: s.l3.rowId, sourceId: r.sourceId });
    row.append(btn); el.append(row);
  }
}
// The take bar's LT button: out with the one on air, else in with a guest in the Program shot (CVP Studio's Program subject).
function nextL3(s) { return s.l3.rows.find(r => r.on) || s.l3.rows.find(inProgram) || null; }
function drawLtButton(s) {
  const r = nextL3(s), btn = $('#ltIn');
  const on = !!r?.on, key = r ? 'l3:' + r.sourceId : '';
  btn.className = 'tb ltb gx' + (on ? ' on' : '') + (r ? leaseFree(on ? 'graphics.playOut' : 'graphics.playIn') : '') + (key && pending.has(key) ? ' pending' : '');
  btn.disabled = !r || !s.l3.rowId;
  const tx = $('#ltTx'), want = `${on ? 'LT out' : 'LT in'}|${r?.name || 'No lower thirds'}`;
  if (tx.dataset.v !== want) { tx.dataset.v = want; tx.innerHTML = `${on ? 'LT out' : 'LT in'}<small>${esc(r?.name || 'No lower thirds')}</small>`; }
  btn.title = on ? 'Take the lower third out' : 'Play in the lower third for the guest on Program';
}
$('#ltIn').onclick = () => { const s = getState(), r = nextL3(s); if (r) cmd('l3:' + r.sourceId, r.on ? 'graphics.playOut' : 'graphics.playIn', { rowId: s.l3.rowId, sourceId: r.sourceId }); };

// ---------- Q&A ----------
let showApproved = false;
function drawQA(s) {
  sections.when('qa', [s.qa, pend('qa'), pend('ap'), me()?.role, client.leaseRules, client.link.cvp, !!client.raw, showApproved], () => buildQA(s));
}
function buildQA(s) {
  const el = $('#qa'); el.textContent = '';
  const card = document.createElement('div'); card.className = 'qa';
  if (!s.qa) {
    // No queue in the view: CVP is offline or has not sent its state yet (say so), or an older CVP sends no Q&A.
    card.innerHTML = `<div class="top2"><b>Q&amp;A question</b></div><div class="qwho">${esc(qaMissingNote({ cvpUp: client.link.cvp === 'up', hasState: !!client.raw }))}</div>`;
    el.append(card); return;
  }
  const onAir = s.qa.items.find(q => q.id === s.qa.currentId) || (s.qa.currentId != null ? { id: s.qa.currentId, text: '(question text not reported)', who: '' } : null);
  const next = s.qa.items.find(q => q.id === s.qa.nextId);
  const shown = onAir || next;
  card.classList.toggle('on', !!onAir);
  card.innerHTML = `<div class="top2"><b>Q&amp;A question</b><span class="sp"></span><span class="src"><span class="dot"></span>Mukana</span></div>`
    + (shown ? `<div class="qstate" style="color:${onAir ? 'var(--air-tx)' : 'var(--pvw)'}">${onAir ? 'ON AIR · QUESTION ' + esc(onAir.id) : 'NEXT UP · QUESTION ' + esc(next.id)}</div><div class="qtext">“${esc(shown.text)}”</div><div class="qwho">${esc(shown.who)}</div>`
      : '<div class="qwho">No approved questions. Approve one below to queue it.</div>');
  const acts = document.createElement('div'); acts.className = 'acts';
  const out = rb('Out', 'out gx' + leaseFree('qa.out'), 'qaOut', () => cmd('qaOut', 'qa.out', {})); out.disabled = !onAir;
  const inn = rb(onAir ? (next ? 'Next question in' : 'No next question') : 'Question in', 'big gx' + leaseFree(onAir ? 'qa.next' : 'qa.in'), 'qaIn', () => (onAir ? cmd('qaIn', 'qa.next', {}) : cmd('qaIn', 'qa.in', { id: next.id })));
  inn.disabled = !next;
  acts.append(out, inn); card.append(acts);
  const rest = s.qa.items.filter(q => q.id !== s.qa.currentId && q.id !== s.qa.nextId);
  const waiting = rest.filter(q => !q.approved), approved = rest.filter(q => q.approved);
  const appr = document.createElement('div'); appr.className = 'appr';
  const ah = document.createElement('div'); ah.className = 'ah';
  ah.innerHTML = `<span>Question approval · ${waiting.length} waiting</span><span class="sp"></span>`;
  if (approved.length) { const t = document.createElement('button'); t.className = 'linkb ui'; t.textContent = `${approved.length} approved · ${showApproved ? 'hide' : 'show'}`; t.onclick = () => { showApproved = !showApproved; drawQA(getState()); }; ah.append(t); }
  appr.append(ah);
  for (const q of [...waiting, ...(showApproved ? approved : [])]) {
    const r = document.createElement('div'); r.className = 'qr';
    r.innerHTML = `<span class="qtag ${q.approved ? 'ok' : 'wait'}">${q.approved ? 'APPROVED' : 'WAITING'}</span><span class="t" title="${esc(q.text)}">“${esc(q.text)}”</span>`;
    if (!q.approved) r.append(rb('Approve', 'gx' + leaseFree('qa.approve'), 'ap' + q.id, () => cmd('ap' + q.id, 'qa.approve', { id: q.id })));
    else r.append(document.createElement('span'));
    appr.append(r);
  }
  if (!waiting.length && !(showApproved && approved.length)) { const h = document.createElement('div'); h.className = 'qwho'; h.textContent = 'No questions waiting for approval.'; appr.append(h); }
  card.append(appr); el.append(card);
}

// ---------- engine events: a guest's input came online ----------
function drawToasts() {
  sections.when('toasts', [events().map(a => [a.id, a.name, a.slot, a.sourceId]), railScenes().map(sc => [sc.id, sc.name, sc.boxes?.map(b => b.src)])], buildToasts);
}
function tickToasts() {
  for (const a of events()) { const t = document.querySelector(`#toasts .toast[data-id="${CSS.escape(String(a.id))}"] .ago`); if (t) t.textContent = Math.floor((Date.now() - a.at) / 1000) + ' s ago'; }
}
function buildToasts() {
  const el = $('#toasts'); el.textContent = '';
  for (const a of events()) {
    const t = document.createElement('div'); t.className = 'toast'; t.dataset.id = String(a.id);
    const ago = Math.floor((Date.now() - a.at) / 1000);
    const has = railScenes().filter(sc => sc.boxes?.some(b => b.src === a.sourceId));
    const best = [...has].sort((x, y) => y.boxes.length - x.boxes.length)[0];
    t.innerHTML = `<b>${esc(a.name)} joined on input ${a.slot}</b><span><span class="ago">${ago} s ago</span>${has.length ? ` · ${esc(has.map(h => h.name).join(' and '))} now ${has.length > 1 ? 'have' : 'has'} this guest` : ''}.</span>`;
    const acts = document.createElement('div'); acts.className = 'acts';
    const ok = document.createElement('button'); ok.className = 'b ui'; ok.innerHTML = 'Acknowledge <kbd>A</kbd>'; ok.onclick = () => ackEvent(a.id);
    acts.append(ok);
    if (best) { const pv = document.createElement('button'); pv.className = 'b in sw-ctl'; pv.textContent = 'Preview ' + best.name; pv.onclick = () => { ackEvent(a.id); pick(best.id); }; acts.append(pv); }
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
// Whether the Preview shot is this input alone (its full-frame scene), so a second tap takes it.
function isSoloPreview(s, i) {
  const pv = sceneDef(s.pvw);
  return pv?.soloSourceId ? pv.soloSourceId === i.sourceId : (!!pv?.hidden && i.tally === 'pvw' && s.inputs.filter(x => x.tally === 'pvw').length === 1);
}
// Tap an input: full-frame to Preview; tap again while it is the Preview shot: take it.
function pickInput(slot, sourceId) {
  if (!guard()) return;
  const s = getState(), i = s.inputs.find(x => x.slot === slot) || (slot == null ? s.inputs.find(x => x.sourceId === sourceId) : null); if (!i) return;
  if (isSoloPreview(s, i)) return take('auto');
  pending.add('pvw'); cmd('in:' + i.slot, 'input.preview', { slot: i.slot }).then(() => { pending.delete('pvw'); redraw(); });
}
let busy = false;
async function take(kind) {
  if (busy || !guard()) return; busy = true;
  const s = getState();
  fadeMs = kind === 'cut' ? 0 : (s.trans?.type === 'cut' ? 0 : s.trans?.durationMs || 0);
  const btn = $(kind === 'cut' ? '#cut' : '#auto'); btn.classList.add('pending');
  await send('transport.' + kind, {});   // engine acks first; then the picture moves
  btn.classList.remove('pending');
  setTimeout(() => { fadeMs = 0; }, fadeMs + 50);
  busy = false;
}
const OUTS = {
  record: { on: (s) => s.outputs.recording, action: 'transport.record.set', name: 'Recording', stop: ['Stop recording?', 'Stops the program recording and every ISO file at CVP.', 'Stop recording'], start: ['Start recording?', 'Starts the program recording (and ISOs, as CVP is set up) at CVP.', 'Start recording'] },
  stream: { on: (s) => s.outputs.streaming, action: 'transport.stream.set', name: 'Stream', stop: ['Stop the stream?', 'Viewers lose the show.', 'Stop stream'], start: ['Go live?', 'Starts the stream CVP is set up for.', 'Start stream'] },
  vcam: { on: (s) => s.outputs.vcam, action: 'transport.virtualcam.set', name: 'Virtual camera', stop: ['Turn off the virtual camera?', 'Apps using the CoreVideo Pro camera go black.', 'Turn off'], start: ['Turn on the virtual camera?', 'Program goes out as the CoreVideo Pro camera.', 'Turn on'] },
  ndi: { on: (s) => s.outputs.ndi, action: 'transport.ndi.set', name: 'NDI output', stop: ['Stop NDI output?', 'Program stops going out on the venue network.', 'Stop NDI'], start: ['Start NDI output?', 'Sends Program on the venue network.', 'Start NDI'] },
};
function drawTakeBar(s) {
  const t = s.trans;
  const tt = $('#transTx'), want = t ? (t.type === 'cut' ? 'Cut' : `${TYPE_LABEL[t.type] || t.type}|${t.durationMs}`) : '—';
  if (tt.dataset.v !== want) { tt.dataset.v = want; tt.innerHTML = !t ? '—' : t.type === 'cut' ? 'Cut' : `${esc(TYPE_LABEL[t.type] || t.type)} <small>· ${t.durationMs} ms</small>`; }
  $('#transBtn').classList.toggle('pending', pending.has('tt'));
  setAttr($('#ftb'), 'aria-pressed', !!s.ftb); $('#ftb').classList.toggle('pending', pending.has('ftb'));
  for (const b of document.querySelectorAll('[data-out]')) {
    const o = OUTS[b.dataset.out], on = o.on(s);
    setHidden(b, on == null);
    setAttr(b, 'aria-pressed', !!on); b.classList.toggle('pending', pending.has('out:' + b.dataset.out));
    b.title = `${o.name}: ${on ? 'on' : 'off'}`; setAttr(b, 'aria-label', `${o.name}: ${on ? 'on' : 'off'}`);
  }
  drawLtButton(s);
  const l = s.lease, role = me()?.role;
  setText($('#lockTxt'), client.viewOnly() ? 'Watch only' : !allowed('transport.cut') ? 'Graphics only' : l ? 'Switcher: ' + l.holderName : 'Switcher free');
}

// ---------- popovers ----------
const pop = $('#pop');
let popAnchor = null;
function openPop(anchor, html, { above = true, align = 'right' } = {}) {
  pop.innerHTML = html; pop.classList.add('open'); popAnchor = anchor; anchor.setAttribute('aria-expanded', 'true');
  const a = anchor.getBoundingClientRect(), pr = pop.getBoundingClientRect();
  let left = align === 'right' ? a.right - pr.width : a.left;
  left = Math.max(12, Math.min(left, innerWidth - pr.width - 12));
  let top = above ? a.top - pr.height - 8 : a.bottom + 8;
  if (top < 8) top = a.bottom + 8;
  if (top + pr.height > innerHeight - 8) top = Math.max(8, a.top - pr.height - 8);
  Object.assign(pop.style, { left: left + 'px', top: top + 'px' });
  pop.querySelector('button')?.focus();
}
function closePop() { if (!pop.classList.contains('open')) return; pop.classList.remove('open'); popAnchor?.setAttribute('aria-expanded', 'false'); popAnchor?.focus?.(); popAnchor = null; }
document.addEventListener('pointerdown', (e) => { if (pop.classList.contains('open') && !pop.contains(e.target) && !popAnchor?.contains(e.target)) closePop(); });
$('#transBtn').onclick = () => {
  if (!guard()) return;
  if (popAnchor === $('#transBtn')) return closePop();
  const t = getState().trans || { type: 'fade', durationMs: 500 };
  const times = [...new Set([...TIMES, t.durationMs].filter(v => v > 0))].sort((a, b) => a - b);
  openPop($('#transBtn'), `<div class="ph">Take transition</div>${Object.entries(TYPE_LABEL).map(([k, l]) => `<button class="mi" role="menuitemradio" aria-checked="${t.type === k}" data-t="${k}">${l}</button>`).join('')}<div class="sep"></div><div class="ph">Time</div>${times.map(m => `<button class="mi" role="menuitemradio" aria-checked="${t.type !== 'cut' && t.durationMs === m}" data-m="${m}">${m} ms</button>`).join('')}`);
  pop.querySelectorAll('[data-t]').forEach(b => b.onclick = () => { closePop(); cmd('tt', 'transport.transition.set', { type: b.dataset.t, durationMs: t.durationMs || 500 }); });
  pop.querySelectorAll('[data-m]').forEach(b => b.onclick = () => { closePop(); cmd('tt', 'transport.transition.set', { type: t.type === 'cut' ? 'fade' : t.type, durationMs: +b.dataset.m }); });
};
$('#ltDd').onclick = () => {
  if (popAnchor === $('#ltDd')) return closePop();
  const s = getState();
  if (!s.l3.rows.length) { notify('No Guest lower-third row in this show\'s graphics playlist.', 'err'); return; }
  openPop($('#ltDd'), `<div class="ph">Lower thirds<span class="sp"></span>auto-out ${esc($('#autoout').textContent)}</div>${s.l3.rows.map(r => `<button class="mi" role="menuitemradio" aria-checked="${r.on}" data-l="${esc(r.sourceId)}">${esc(r.name)}<small>${r.on ? 'ON AIR' : sourceOf(r.sourceId)?.tally === 'pvw' ? 'IN PVW' : ''}</small></button>`).join('')}`, { align: 'left' });
  pop.querySelectorAll('[data-l]').forEach(b => b.onclick = () => { closePop(); const st = getState(), r = st.l3.rows.find(x => x.sourceId === b.dataset.l); if (r) cmd('l3:' + r.sourceId, r.on ? 'graphics.playOut' : 'graphics.playIn', { rowId: st.l3.rowId, sourceId: r.sourceId }); });
};
// Outputs start and stop behind a confirmation (a stray tap must never end the recording or the stream).
document.querySelectorAll('[data-out]').forEach(b => b.onclick = () => {
  if (!guard()) return;
  if (popAnchor === b) return closePop();
  const o = OUTS[b.dataset.out], on = !!o.on(getState()), [h, p, go] = on ? o.stop : o.start;
  openPop(b, `<div class="ph">${esc(h)}</div><div class="pt2">${esc(p)}</div><div class="seg"><button data-keep>Keep</button><button class="${on ? 'danger' : ''}" data-go>${esc(go)}</button></div>`, { align: 'left' });
  pop.querySelector('[data-keep]').onclick = closePop;
  pop.querySelector('[data-go]').onclick = () => { closePop(); cmd('out:' + b.dataset.out, o.action, { on: !on }); };
});
$('#cut').onclick = () => take('cut');
$('#auto').onclick = () => take('auto');
$('#ftb').onclick = () => cmd('ftb', 'transport.ftb.set', { enabled: !getState().ftb });
$('#hideAll').onclick = () => cmd('hideAll', 'graphics.playOutAll', {});
if (demo) {
  $('#drop').onclick = () => demo.dropLink();
  $('#resetBtn').onclick = () => demo.reset();
  $('#other').onclick = () => demo.otherTakesSwitcher();
}

// ---------- panels: the Graphics toggle, the collapsed column, tabs ----------
const store = { get(k) { try { return localStorage.getItem(k); } catch { return null; } }, set(k, v) { try { localStorage.setItem(k, v); } catch { /* private mode */ } } };
const collapsed = () => matchMedia('(max-width: 1400px) and (orientation: landscape)').matches;
let gfxOpen = false;
function paintPanels() {
  const hidden = store.get('cvp-td-gfx') === 'hidden';
  document.body.classList.toggle('gfx-hidden', hidden);
  document.body.classList.toggle('gfx-open', gfxOpen);
  setAttr($('#gfxToggle'), 'aria-pressed', collapsed() ? gfxOpen : !hidden);
  setAttr($('#gcolOpen'), 'aria-expanded', gfxOpen);
}
$('#gfxToggle').onclick = () => { if (collapsed()) gfxOpen = !gfxOpen; else store.set('cvp-td-gfx', store.get('cvp-td-gfx') === 'hidden' ? 'shown' : 'hidden'); paintPanels(); };
$('#gcolOpen').onclick = () => { gfxOpen = !gfxOpen; paintPanels(); };
matchMedia('(max-width: 1400px) and (orientation: landscape)').addEventListener('change', () => { gfxOpen = false; paintPanels(); });
document.querySelectorAll('[data-ptab]').forEach(t => t.onclick = () => {
  document.querySelectorAll('[data-ptab]').forEach(x => x.setAttribute('aria-selected', String(x === t)));
  document.querySelectorAll('.gfx .scroll > section').forEach(sec => sec.classList.toggle('show', sec.dataset.sec === t.dataset.ptab));
});

// ---------- keys ----------
addEventListener('keydown', e => {
  if (e.target.closest?.('input,textarea,select') || e.metaKey || e.ctrlKey || e.altKey) return;
  const k = e.key.toLowerCase();
  if (k === 'escape') { if (pop.classList.contains('open')) closePop(); else if (qf.classList.contains('open')) qfOpen(false); else if (gfxOpen) { gfxOpen = false; paintPanels(); } return; }
  if (e.target.closest?.('.pop')) return;
  if (k === ' ') { if (e.target.closest?.('button,a')) return; e.preventDefault(); take('cut'); }
  else if (k === 'enter') { if (e.target.closest?.('button,a')) return; e.preventDefault(); take('auto'); }
  else if (/^[0-9]$/.test(k)) { const slot = k === '0' ? 10 : +k; if (getState().inputs.some(i => i.slot === slot)) pickInput(slot); }
  else if (k === 'a') { const a = events()[0]; if (a) ackEvent(a.id); }
  else if (k === 'f') qfOpen();
  else if (k.startsWith('arrow') && qf.classList.contains('open')) e.preventDefault();
  else { const sc = railScenes().find(v => v.key === k); if (sc) pick(sc.id); }
});

// ---------- quick frame (Preview only: moves are live there; Program is never touched) ----------
const qf = $('#qf');
let qfSel = null, qfDraft = null, qfCrop = null, qfLast = 0, qfTrail = null, qfScene = null;
// The selected person, cropped out of the multiview's Preview tile (the same picture Framing frames from).
const qfPicView = mountCrop($('#qfPic'), { fitAspect: true });
const qfBox = () => sceneDef(getState().pvw)?.boxes?.[qfSel] || null;
const qfIsTile = () => qfBox()?.kind === 'tile';
// A Tiles member has no name in the state unless it is a Show Input: its place on the wall.
function qfLabel(b, boxes) {
  const s = sourceOf(b.src);
  if (s) return s.short || s.name;
  return b.kind === 'tile' ? `Tile ${boxes.filter(x => x.kind === 'tile').indexOf(b) + 1}` : b.src;
}
const qfPerson = (b) => b.kind === 'tile' || PEOPLE(b.src);
const pvwBoxes = () => tileEls.get('pvw')?.pic?.querySelectorAll('.box') || [];
function placeQf() {
  const a = $('#qfBtn').getBoundingClientRect(), r = qf.getBoundingClientRect();
  const left = Math.max(12, Math.min(a.right - r.width, innerWidth - r.width - 12));
  let top = a.bottom + 8; if (top + r.height > innerHeight - 8) top = Math.max(8, innerHeight - r.height - 8);
  Object.assign(qf.style, { left: left + 'px', top: top + 'px' });
}
function qfOpen(open = !qf.classList.contains('open')) {
  if (open && !guard()) return;
  closePop();
  qf.classList.toggle('open', open); setAttr($('#qfBtn'), 'aria-expanded', open);
  if (open) { placeQf(); const boxes = sceneDef(getState().pvw)?.boxes || []; const i = boxes.findIndex(b => qfPerson(b) && b.src === 'dev'); qfPick(i >= 0 ? i : boxes.findIndex(qfPerson)); }
  else { qfSel = null; qfDraft = null; qfCrop = null; qfPaint(); }
}
function qfBlocked() {
  const s = getState();
  if (!sceneDef(s.pvw)?.boxes) return 'No layout from CVP';
  if (s.pvw === s.pgm) return 'Also on Program · Full framing';
  if (!canSwitch()) return 'Switcher held';
  return null;
}
function qfPick(i) {
  const s = getState(); qfScene = s.pvw;
  const b = sceneDef(s.pvw)?.boxes?.[i];
  qfSel = b ? i : null;
  qfDraft = b && b.kind !== 'tile' ? { ...framingFor(s.pvw, i) } : null;
  qfCrop = b?.kind === 'tile' ? { ...(b.crop || { left: 0, right: 0 }) } : null;
  qfPeople(); qfPaint();
}
function qfPeople() {
  const s = getState(), el = $('#qfPeople'); el.textContent = '';
  const boxes = sceneDef(s.pvw)?.boxes || [];
  boxes.forEach((b, i) => {
    if (!qfPerson(b)) return;
    const btn = document.createElement('button'); btn.className = 'b'; btn.textContent = qfLabel(b, boxes);
    btn.setAttribute('aria-pressed', i === qfSel); btn.onclick = () => qfPick(i); el.append(btn);
  });
  const why = qfBlocked();
  setText($('.hint', qf), why || '');
  $('#qfFull').href = pageHref('frame', { scene: s.pvw || '' });
  $('#qfAuto').disabled = !caps.autoCentre || !!why || qfIsTile();
  $('#qfReset').disabled = !!why;
}
function qfPaint() {
  const open = qf.classList.contains('open'), tile = open && qfIsTile();
  setHidden($('#qfJoyRow'), tile); setHidden($('#qfTile'), !tile);
  if (tile) qfTileCtl.paint();
  const s = getState();
  qfPicView.set(open && qfBox() && sceneDef(s.pvw)?.placed ? cropRegion(busTile(s, 'pvw'), qfBox()) : null);
  const boxes = pvwBoxes();
  boxes.forEach((bx, i) => bx.classList.toggle('qsel', i === qfSel && qf.classList.contains('open')));
  const f = boxes[qfSel]?.querySelector('.feed');
  if (f && qfDraft && !tile) { f.style.setProperty('--x', qfDraft.x); f.style.setProperty('--y', qfDraft.y); f.style.setProperty('--z', qfDraft.z); }
}
// Throttled to one command per 120 ms (the gateway allows 30 invokes per second).
function qfSend() {
  if (qfSel == null || qfBlocked()) return;
  const s = getState(), sceneId = s.pvw, i = qfSel, b = sceneDef(sceneId).boxes[i];
  const go = b.kind === 'tile'
    ? () => { qfLast = performance.now(); if (qfCrop) send('scene.tiles.crop.set', { sceneId, sourceId: b.src, cropLeft: qfCrop.left, cropRight: qfCrop.right }); }
    : () => { qfLast = performance.now(); send('scene.route.framing.set', { sceneId, routeIndex: b.routeIndex, ...toWire(qfDraft, sceneId, i), glideMs: 0, scope: 'scene' }); };
  clearTimeout(qfTrail);
  if (performance.now() - qfLast > 120) go(); else qfTrail = setTimeout(go, 120);
}
const qfJ = joystick($('#qfJoy')), qfR = rocker($('#qfRock'));
// A Tiles member: left/right only (scene.tiles.crop.set), live on Preview like the joystick.
const qfTileCtl = tileCropControl($('#qfTile'), { get: () => (qf.classList.contains('open') && qfIsTile() && !qfBlocked() ? qfCrop : null),
  set: (c) => { qfCrop = c; qfSend(); }, idPrefix: 'qf' });
driver({ joy: qfJ, rock: qfR, get: () => (qf.classList.contains('open') && qfSel != null && !qfIsTile() && !qfBlocked() ? qfDraft : null), set: (f) => { qfDraft = clampDraft(f, getState().pvw, qfSel); qfPaint(); qfSend(); }, onPredict: (to) => { const bx = pvwBoxes()[qfSel]; if (bx) landing(bx, to); }, onIdle: qfSend });
$('#qfBtn').onclick = () => qfOpen();
$('#qfClose').onclick = () => qfOpen(false);
$('#qfReset').onclick = () => {
  if (qfIsTile()) { if (qfCrop) { qfCrop = { left: 0, right: 0 }; qfPaint(); qfSend(); } return; }
  if (qfDraft) { qfDraft = { x: 0, y: 0, z: 1 }; qfPaint(); qfSend(); }
};
$('#qfAuto').onclick = () => {
  const b = sceneDef(getState().pvw)?.boxes?.[qfSel]; const look = b && sourceOf(b.src)?.look; if (!look) return;
  const z = Math.max(qfDraft.z, 1.15);
  qfDraft = clampDraft({ x: -(look.sx || 0) * z, y: -(look.sy || 0) * z + 4, z }, getState().pvw, qfSel);
  const bx = pvwBoxes()[qfSel], f = bx?.querySelector('.feed'); if (bx) landing(bx, null); if (f) { f.style.setProperty('--move', '.5s'); setTimeout(() => f.style.removeProperty('--move'), 550); }
  qfPaint(); qfSend();
};
addEventListener('resize', () => { if (qf.classList.contains('open')) placeQf(); closePop(); });

// ---------- show bar + stats ----------
function drawStatus(s) {
  const up = client.link.status === 'up', n = s.inputs.length;
  const zoom = s.inputs.filter(i => /zoom/i.test(i.kind)).length, waiting = s.inputs.filter(i => i.online === false).length;
  setText($('#showState'), up ? 'SHOW' : 'HOLDING'); $('#showK').classList.toggle('bad', !up);
  setText($('#showLine'), up ? `Live · CVP connected${showTitle() ? ' · ' + showTitle() : ''}` : 'CVP is not connected: the show holds on its current shot');
  const feeds = `${n} input${n === 1 ? '' : 's'}${zoom ? ` · ${zoom} Zoom` : ''}`;
  setText($('#feedLine'), feeds + (waiting ? ` · ${waiting} waiting` : ''));
  const o = s.outputs, air = o.streaming ? 'ON AIR' : o.recording ? 'RECORDING' : 'OFF AIR';
  setText($('#stPgm'), air); setText($('#stPgmS'), s.ftb ? 'Faded to black' : sceneDef(s.pgm)?.name || ''); setClass($('#stPgmS'), 's' + (s.ftb ? ' wn' : ''));
  setText($('#stFeeds'), feeds); setText($('#stFeedsS'), waiting ? `${waiting} waiting` : n ? 'all present' : ''); setClass($('#stFeedsS'), 's' + (waiting ? ' wn' : ' ok'));
  setText($('#stRec'), o.recording ? 'Recording' : 'Off'); setText($('#stStr'), o.streaming ? 'Live' : 'Off');
  const rtt = client.link.rttMs;
  setText($('#stLink'), up ? (rtt != null ? rtt + ' ms' : '— ms') : 'down'); setText($('#stVid'), caps.video === 'synthetic' ? 'demo pictures' : 'video ' + ($('#vidPill')?.textContent.replace(/^VIDEO\s*/, '') || '—').toLowerCase());
  const L = s.loudness;
  setText($('#lufs'), L.lufs != null ? L.lufs.toFixed(1) + ' LUFS' : '—'); setText($('#tp'), L.truePeak != null ? L.truePeak.toFixed(1) + ' dBTP' : 'not reported');
}

function redraw() {
  const s = getState();
  drawMV(s); drawScenes(s); drawGfx(s); drawQA(s); drawToasts(); drawTakeBar(s); drawStatus(s);
  setText($('#showName'), showTitle() || 'not connected');
  for (const id of ['#frameLink', '#frameLink2']) $(id).href = pageHref('frame', { scene: s.pvw || '' });
  if (qf.classList.contains('open')) { if (s.pvw !== qfScene) qfPick(0); else { qfPeople(); qfPaint(); } }
  else qfPaint();
}
subscribe((s, e) => { if (['init', 'state', 'events', 'link'].includes(e.kind)) redraw(); });
setInterval(() => {
  setText($('#clock'), airLabel()); setText($('#mvClock'), clock());
  const pg = tileEls.get('pgm'); if (pg) setText(pg.parts.meta, clock());
  const s = getState(); if (s.l3.rows.some(r => r.on)) tickL3(s); if (events().length) tickToasts();
  const rtt = client.link.rttMs; if (client.link.status === 'up' && rtt != null) setText($('#stLink'), rtt + ' ms');
}, 1000);
// Live multiview (gateway mode), plus Program audio for anyone not in the Zoom room (owner, 2026-12-21). The audio is its
// own stream, not lip-synced, so the browser never delays the picture.
mountVideo({ host: $('#mvLive'), note: $('#mvNote'), pill: $('#vidPill'), tracks: ['multiview', 'pgm-audio'], monitorButton: $('#pgmAudio'),
  listenTrack: 'pgm-audio', listenLabel: 'PGM audio', compactListen: true, suffix: 'Tally, names and controls stay live: they come from CVP\'s state, not the picture.' });
mountChrome();
$('#popMv').href = pageHref('td', { view: 'mv' });
document.body.classList.toggle('synthetic', caps.video === 'synthetic');
paintPanels();
