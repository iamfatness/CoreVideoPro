// Framing. Owner rulings: framing defaults to this scene only; on Preview (or off air) moves are
// live; on Program they wait for "Apply on air" and glide over 1 s (eased) — or jump if chosen.
import { getState, subscribe, send, renderScene, renderSource, sceneDef, railScenes, sourceOf, framingFor, clampDraft, toWire, airLabel, mountChrome, mountVideo, mountCrop, canSwitch, caps, pageHref } from './engine.js';
import { busOf, busTile, cropRegion } from './previewcrop.js';
import { tileCropControl } from './tilecrop.js';
import { joystick, rocker, driver, padRates, landing } from './joystick.js';
import { scenesUsing } from './map.js';
import { Redraw } from './redraw.js';
import { sceneSig } from './sigs.js';
// The scene list is rebuilt only when it changes (a rebuild per state frame lost taps: rehearsal 2026-12-20).
const sections = new Redraw();
const $ = (s, r = document) => r.querySelector(s);
const esc = (t) => String(t ?? '').replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
let sceneId = new URLSearchParams(location.search).get('scene') || null;
let sel = null;              // selected box index
let draft = null;            // {x,y,z} being edited, not yet sent (a route box)
let crop = null;             // {left,right} being edited (a Tiles member: left/right only, #1528)
let applyTo = 'scene';       // 'scene' | 'source'
let smooth = true;
let sending = false;
let started = false;

function liveState() { const s = getState(); return s.pgm === sceneId ? 'pgm' : s.pvw === sceneId ? 'pvw' : 'off'; }
const def = () => sceneDef(sceneId);
const current = () => def()?.boxes?.[sel];
const base = () => framingFor(sceneId, sel);
const isTile = () => current()?.kind === 'tile';
const isPerson = (src) => { const s = sourceOf(src); return !!s && !/screen|bars|none/.test(s.look?.kind || '') && !/screen|share|media|bars|colou?r|slate/i.test(s.inputKind || ''); };

function drawList() {
  const s = getState(), scenes = railScenes();
  if (sceneId && !scenes.some(x => x.id === sceneId) && def()) scenes.unshift(def());
  sections.when('list', [sceneSig(s, scenes, []), sceneId], () => buildList(s, scenes));
}
function buildList(s, scenes) {
  const list = $('#list'); list.innerHTML = '';
  for (const sc of scenes) {
    const id = sc.id, b = document.createElement('button'); b.className = 'sc';
    if (id === sceneId) b.setAttribute('aria-current', 'true');
    const st = s.pgm === id ? '<span class="st pg">PGM</span>' : s.pvw === id ? '<span class="st pv">PVW</span>' : '';
    b.innerHTML = `<div class="th"></div><div class="nm">${esc(sc.name)}${st}</div>`;
    renderScene($('.th', b), id);
    b.onclick = () => { sceneId = id; sel = null; draft = null; crop = null; history.replaceState(null, '', pageHref('frame', { scene: id })); drawAll(); };
    list.append(b);
  }
}

// The picture under the boxes: CVP's own Preview (or Program) tile, cropped out of the live multiview (owner design
// 2026-12-20), for a scene whose boxes the core reported (placed). The selected person's crop is the framing picture.
const livePic = mountCrop($('#livepic'));
const whoPic = mountCrop($('#whoLive'), { fitAspect: true });
function drawLive() {
  const s = getState(), tile = def()?.placed ? busTile(s, busOf(s, sceneId)) : null;
  $('#stage').classList.toggle('placed', !!tile);
  livePic.set(cropRegion(tile));
  whoPic.set(tile && current() ? cropRegion(tile, current()) : null);
}

function drawCanvas() {
  const c = $('#canvas');
  const boxes = renderScene(c, sceneId, { overlays: liveState() === 'pgm' });
  boxes.forEach((box, i) => {
    const g = document.createElement('div'); g.className = 'guide';
    g.innerHTML = '<i class="v1"></i><i class="v2"></i><i class="vc"></i><i class="head"></i><i class="eye"></i><span style="left:4px;top:calc(10% + 2px)">HEADROOM</span><span style="left:4px;top:calc(33.33% + 2px)">EYES</span>';
    box.append(g);
    if (i === sel) { box.classList.add('sel'); if (draft && !isTile()) setFeed(box, draft); }
    box.setAttribute('aria-label', label(def()?.boxes?.[i], i));
    box.addEventListener('pointerdown', (e) => startDrag(e, box, i));
    box.addEventListener('wheel', (e) => { if (i !== sel) return; e.preventDefault(); zoomBy(e.deltaY < 0 ? 0.04 : -0.04); }, { passive: false });
  });
  drawEyeline();
  drawLive();
}
// A box's name: its Show Input, else (a Tiles member CVP names nowhere in the state) its place on the wall.
function label(b, i) {
  if (!b) return '';
  const s = sourceOf(b.src);
  if (s) return s.short || s.name;
  return b.kind === 'tile' ? `Tile ${def().boxes.filter(x => x.kind === 'tile').indexOf(b) + 1}` : b.src || `Box ${i + 1}`;
}
function setFeed(box, f) { const feed = $('.feed', box); feed.style.setProperty('--x', f.x); feed.style.setProperty('--y', f.y); feed.style.setProperty('--z', f.z); }

// Eye line: where the selected person's eyes sit on the whole canvas (demo faces only).
function drawEyeline() {
  const c = $('#canvas'); c.querySelector('.eyeline')?.remove();
  if (sel == null) return;
  const box = c.querySelectorAll('.box')[sel], who = box?.querySelector('.feed:not(.none) .who i');
  if (!who) return;
  const cr = c.getBoundingClientRect(), wr = who.getBoundingClientRect();
  const y = (wr.top + wr.height * 0.45 - cr.top) / cr.height * 100;
  const l = document.createElement('div'); l.className = 'eyeline'; l.style.top = y + '%'; c.append(l);
}

let drag = null;
function startDrag(e, box, i) {
  if (!canSwitch()) return;
  if (i !== sel) { select(i); drawAll(); return; }
  const r = box.getBoundingClientRect();
  if (isTile()) {   // a Tiles member: a sideways drag slides its window
    if (!crop) return;
    const x0 = e.clientX, c0 = { ...crop };
    box.setPointerCapture(e.pointerId);
    box.onpointermove = (ev) => setCrop(shiftCrop(c0, -(ev.clientX - x0) / r.width * 100));
    box.onpointerup = () => { box.onpointermove = null; };
    return;
  }
  drag = { x0: e.clientX, y0: e.clientY, f: { ...draft }, w: r.width, h: r.height, box };
  box.setPointerCapture(e.pointerId);
  box.onpointermove = (ev) => {
    if (!drag) return;
    setDraft({ x: drag.f.x + (ev.clientX - drag.x0) / drag.w * 100, y: drag.f.y + (ev.clientY - drag.y0) / drag.h * 100, z: draft.z });
    refreshSel();
  };
  box.onpointerup = () => { drag = null; box.onpointermove = null; };
}
function select(i) {
  sel = i;
  const b = def()?.boxes?.[i];
  draft = b && b.kind !== 'tile' ? { ...base() } : null;
  crop = b?.kind === 'tile' ? { ...(b.crop || { left: 0, right: 0 }) } : null;
}
// A sideways shift of a member's window (positive = the window moves right), kept inside 0..45 % each side.
function shiftCrop(c, d) {
  const s = Math.max(-c.left, Math.min(c.right, d));
  return { left: Math.min(45, c.left + s), right: Math.min(45, c.right - s) };
}

// ---- Tiles member: left/right (scene.tiles.crop.set; only the Tiles scene in Preview) ----
const tileSendable = () => isTile() && getState().pvw === sceneId && canSwitch();
let cropLast = 0, cropTrail = null;
function setCrop(c) {
  crop = { left: Math.round(c.left * 100) / 100, right: Math.round(c.right * 100) / 100 };
  tileCtl.paint();
  if (!tileSendable()) return;
  const args = { sceneId, sourceId: current().src, cropLeft: crop.left, cropRight: crop.right };
  const go = () => { cropLast = performance.now(); send('scene.tiles.crop.set', args); };
  clearTimeout(cropTrail);
  if (performance.now() - cropLast > 120) go(); else cropTrail = setTimeout(go, 120);
}
const tileCtl = tileCropControl($('#tileCtl'), { get: () => (tileSendable() ? crop : null), set: setCrop, idPrefix: 'fr' });

// The draft never goes past what the compositor can show (framing.js).
function setDraft(f) { draft = clampDraft(f, sceneId, sel); }
function zoomBy(d) { if (!draft || isTile()) return; setDraft({ ...draft, z: +(draft.z + d).toFixed(2) }); refreshSel(); }
function refreshSel() { const box = $('#canvas').querySelectorAll('.box')[sel]; if (box) setFeed(box, draft); readouts(); drawEyeline(); liveSend(); }

function framingArgs(glideMs) { const b = current(); return { sceneId, routeIndex: b.routeIndex, ...toWire(draft, sceneId, sel), glideMs, scope: applyTo }; }
// Preview / off-air scenes update live while you move (one command per 120 ms at most; the
// gateway allows 30 a second). Program waits for "Apply on air".
let lastSend = 0, trailing = null;
function liveSend() {
  if (sel == null || !draft || isTile() || liveState() === 'pgm' || !canSwitch()) return;
  const go = () => { lastSend = performance.now(); if (current()) send('scene.route.framing.set', framingArgs(0)); };
  clearTimeout(trailing);
  if (performance.now() - lastSend > 120) go(); else trailing = setTimeout(go, 120);
}

// Auto-centre: face on the centre line, eyes on the upper third. Needs a face position: only the demo has one.
function autoTarget() { const look = sourceOf(current()?.src)?.look; if (!look || !draft) return null; const z = Math.max(draft.z, 1.15); return clampDraft({ x: -(look.sx || 0) * z, y: -(look.sy || 0) * z + 4, z }, sceneId, sel); }
function autoCenter() {
  const t = autoTarget(); if (!t) return;
  draft = t;
  const box = $('#canvas').querySelectorAll('.box')[sel];
  const feed = box && $('.feed', box);
  if (feed) { feed.style.setProperty('--move', '.5s'); setTimeout(() => feed.style.removeProperty('--move'), 550); }
  if (box) landing(box, null);
  refreshSel();
}

// ---- persistent controls: joystick + zoom rocker (never re-rendered, so a push is never interrupted)
const ctl = $('#ctl');
ctl.innerHTML = `<div class="h">Move <span class="sp"></span><span id="padname" style="letter-spacing:0;text-transform:none"></span></div><div class="joyrow"><div id="joyHost"></div><div id="rockHost"></div></div><div class="row" style="margin-top:10px"><button class="b" id="center" title="Centre face, eyes on the upper third">Auto-centre</button><button class="b" id="resetF">Reset</button></div>`;
const joy = joystick($('#joyHost'));
const rock = rocker($('#rockHost'));
const selBox = () => $('#canvas').querySelectorAll('.box')[sel];
driver({ joy, rock, get: () => (sel != null && !isTile() && canSwitch() ? draft : null), set: (f) => { setDraft(f); refreshSel(); }, onPredict: (to) => { const bx = selBox(); if (bx) landing(bx, to && clampDraft(to, sceneId, sel)); }, onIdle: () => { liveSend(); drawSide(); } });
$('#center').onclick = autoCenter;
$('#center').onpointerenter = () => { const bx = selBox(), t = autoTarget(); if (bx && t) landing(bx, t); };
$('#center').onpointerleave = () => { const bx = selBox(); if (bx) landing(bx, null); };
$('#center').onfocus = $('#center').onpointerenter; $('#center').onblur = $('#center').onpointerleave;
$('#resetF').onclick = () => { if (draft) { setDraft({ x: 0, y: 0, z: 1 }); refreshSel(); drawSide(); } };
setInterval(() => { const p = padRates(); $('#padname').textContent = p ? 'Controller connected' : ''; }, 1000);

function readouts() {
  if (!draft) return;
  const o = document.querySelectorAll('#side .field output'), r = document.querySelectorAll('#side .field input');
  if (o.length) { o[0].textContent = draft.x.toFixed(1) + ' %'; o[1].textContent = draft.y.toFixed(1) + ' %'; o[2].textContent = Math.round(draft.z * 100) + ' %'; r[0].value = draft.x; r[1].value = draft.y; r[2].value = draft.z; }
  const ap = $('#apply'); if (ap && !sending) ap.disabled = false;
}

// Rebuilt only when what it shows changes, so Apply on air / This scene only are never replaced under a press.
function drawSide() {
  const b = current();
  sections.when('side', [sceneId, sel, draft, crop, getState().pvw, sel != null && !isTile() ? base() : null, liveState(), applyTo, smooth, sending, !!def()?.boxes, def()?.boxes?.length,
    b?.src ?? null, b ? sourceOf(b.src) : null, b ? scenesUsing(railScenes(), b.src).length : 0, caps.autoCentre], buildSide,
    // Never rebuild under the hand: an Exact values slider being dragged (or any focused control) keeps its element.
    { hold: () => !!$('#side').querySelector(':focus, :active') });
}
function buildSide() {
  const side = $('#side'), who = $('#who'), live = liveState();
  const auto = caps.autoCentre && !!sourceOf(current()?.src)?.look;
  $('#center').disabled = !auto; $('#center').title = auto ? 'Centre face, eyes on the upper third' : '';
  ctl.style.display = sel == null || isTile() ? 'none' : '';
  $('#tileCtl').hidden = sel == null || !isTile();
  if (!def()?.boxes) { who.innerHTML = ''; ctl.style.display = 'none'; side.innerHTML = `<div class="h">Framing</div><div class="empty">${sceneId ? 'No layout from CVP' : 'Waiting for the show…'}</div>`; return; }
  if (sel == null) { who.innerHTML = ''; side.innerHTML = `<div class="h">Framing</div><div class="empty">No one selected</div>`; return; }
  if (isTile()) {
    who.innerHTML = `<div class="who"><div><b>${esc(label(current(), sel))}</b><small>Tiles · left / right</small></div></div>`;
    side.innerHTML = getState().pvw === sceneId ? '' : '<div class="empty">Preview only</div>';
    tileCtl.paint();
    return;
  }
  const b = current(), src = sourceOf(b.src) || { name: label(b, sel), short: label(b, sel), n: '?' }, f = draft, saved = base();
  const changed = f.x !== saved.x || f.y !== saved.y || f.z !== saved.z;
  const usedIn = scenesUsing(railScenes(), b.src).length;
  who.innerHTML = `<div class="who"><div class="th" id="whoTh"></div><div><b>${esc(src.name)}</b><small>Input ${esc(src.n)} · box ${sel + 1} of ${def().boxes.length}</small></div></div>`;
  renderSource($('#whoTh'), b.src);
  side.innerHTML = `
    <details><summary class="h" style="cursor:pointer">Exact values</summary>
      <div class="field"><label for="zx">Left / right</label><input id="zx" type="range" min="-60" max="60" step="0.5" value="${f.x}"><output>${f.x.toFixed(1)} %</output></div>
      <div class="field"><label for="zy">Up / down</label><input id="zy" type="range" min="-60" max="60" step="0.5" value="${f.y}"><output>${f.y.toFixed(1)} %</output></div>
      <div class="field"><label for="zz">Zoom</label><input id="zz" type="range" min="1" max="2.5" step="0.01" value="${f.z}"><output>${Math.round(f.z * 100)} %</output></div></details>
    <div><div class="h">Apply to</div>
      <div class="seg" role="group"><button data-apply="scene" aria-pressed="${applyTo === 'scene'}">This scene only</button><button data-apply="source" aria-pressed="${applyTo === 'source'}">${esc(src.short)} in all ${usedIn} scenes</button></div></div>
    ${live === 'pgm' ? `<div><div class="h">On air</div>
      <div class="seg" role="group"><button data-smooth="1" aria-pressed="${smooth}">Glide 1 s (eased)</button><button data-smooth="0" aria-pressed="${!smooth}">Jump</button></div></div>
      <div class="row"><button class="b" id="revert" ${changed ? '' : 'disabled'}>Revert</button></div>
      <button class="b go" id="apply" style="min-height:46px;font-size:15px" ${changed && !sending ? '' : 'disabled'}>${sending ? 'Sent · waiting for CVP' : 'Apply on air'}</button>`
    : ''}`;
  const bind = (id, k) => { const el = $('#' + id); el.oninput = () => { setDraft({ ...draft, [k]: +el.value }); refreshSel(); }; };
  bind('zx', 'x'); bind('zy', 'y'); bind('zz', 'z');
  side.querySelectorAll('[data-apply]').forEach(btn => btn.onclick = () => { applyTo = btn.dataset.apply; drawSide(); liveSend(); });
  side.querySelectorAll('[data-smooth]').forEach(btn => btn.onclick = () => { smooth = btn.dataset.smooth === '1'; drawSide(); });
  const rv = $('#revert'); if (rv) rv.onclick = () => { draft = { ...saved }; refreshSel(); drawSide(); };
  const ap = $('#apply'); if (ap) ap.onclick = async () => {
    sending = true; drawSide();
    await send('scene.route.framing.set', framingArgs(smooth ? 1000 : 0));
    sending = false; drawSide();
  };
}

function drawHeader() {
  const live = liveState();
  $('#title').textContent = def()?.name || sceneId || 'Scene';
  $('#warn').innerHTML = live === 'pgm' ? '<div class="warn live"><span class="dot" style="background:var(--air)"></span>On Program — moves wait for Apply on air</div>' : live === 'pvw' ? '<div class="warn safe"><span class="dot" style="background:var(--pvw)"></span>In Preview — moves are live, Program untouched</div>' : '<div class="warn safe">Not on air — safe to adjust</div>';
  const tp = $('#toPvw'); tp.style.display = live === 'off' && sceneId ? '' : 'none';
  tp.onclick = (e) => { e.preventDefault(); send('scene.select', { sceneId }); };
}

function drawAll() { drawList(); drawHeader(); drawCanvas(); drawSide(); }
subscribe((s, e) => {
  if (!['init', 'state', 'link'].includes(e.kind)) return;
  if (!sceneId && s.pvw) sceneId = s.pvw;
  if (!started && def()?.boxes) {   // pre-select the off-centre guest so the job is obvious on arrival
    started = true;
    const i = def().boxes.findIndex(b => b.src === 'dev' && isPerson(b.src)); if (i >= 0) select(i);
  }
  if (drag || joy.isActive() || rock.isActive()) { drawList(); return; }   // never fight a hand that is moving the picture
  if (sel != null && !current()) { sel = null; draft = null; crop = null; }
  drawAll();
});
$('#gOn').onclick = () => { document.body.classList.add('show-guides'); $('#gOn').setAttribute('aria-pressed', 'true'); $('#gOff').setAttribute('aria-pressed', 'false'); };
$('#gOff').onclick = () => { document.body.classList.remove('show-guides'); $('#gOn').setAttribute('aria-pressed', 'false'); $('#gOff').setAttribute('aria-pressed', 'true'); };
addEventListener('keydown', (e) => {
  if (['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown'].includes(e.key) && !e.target.closest?.('input')) e.preventDefault();
  if (e.key === 'Escape') { sel = null; draft = null; crop = null; drawAll(); }
});
addEventListener('resize', drawEyeline);
setInterval(() => { $('#clock').textContent = airLabel(); }, 1000);
// CVP's live multiview beside the framing canvas; the canvas and the framing picture are crops of it (mountCrop).
mountVideo({ host: $('#frLive'), note: $('#frNote'), pill: $('#vidPill'), tracks: ['multiview', 'pgm-audio'], monitorButton: $('#pgmAudio'),
  listenTrack: 'pgm-audio', listenLabel: 'PGM audio', compactListen: true });
mountChrome();
