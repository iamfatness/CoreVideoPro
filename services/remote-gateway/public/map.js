// ControlState (docs/remote-protocol.md §2, camelCase as the shell serializes it) -> the view
// the pages render. Pure: no DOM, no globals, so node --test can exercise it.
// Anything CVP does not report stays null/empty here; pages degrade instead of inventing.

const KEYS = 'qwertyuiop';
const NOT_A_GUEST = /screen|share|media|clip|bars|colou?r|slate|still|image/i;

export const BUS_LABEL = { master: 'PGM', 'zoom-mm': 'ZOOM MM', 'aux-1': 'AUX 1', 'aux-2': 'AUX 2' };
// audio.mastering.target takes an index (ControlActionRegistry: 0=-14 streaming, 1=-16 podcast, 2=-23 broadcast).
export const LOUDNESS_TARGETS = [{ index: 0, lufs: -14, label: 'web' }, { index: 1, lufs: -16, label: 'podcast' }, { index: 2, lufs: -23, label: 'EBU' }];

const num = (v, d = null) => (typeof v === 'number' && Number.isFinite(v) ? v : d);
const pct = (v) => { const n = num(v, 0); return n <= 1.0001 ? n * 100 : n; };   // routes may carry 0..1 or percent

const hundred = (v) => Math.round(v * 1e6) / 1e4;   // 0..1 -> percent, without float dust
const framingOf = (r) => ({ scale: num(r?.scale ?? r?.sourceScale, 1), offsetX: num(r?.offsetX ?? r?.sourceOffsetX, 0), offsetY: num(r?.offsetY ?? r?.sourceOffsetY, 0), glideMs: num(r?.framingGlideMs ?? r?.glideMs, 0) });

// One box the core drew (state.scenes[].placed[]): a route (framed by scene.route.framing.set with its routeIndex, framing
// and fit from the scene's routes) or a Tiles member (left/right crop only: scene.tiles.crop.set).
function placedBox(p, routes) {
  if (!p || ['x', 'y', 'w', 'h'].some(k => typeof p[k] !== 'number')) return null;
  const tile = p.kind === 'tile';
  const routeIndex = tile ? null : num(p.routeIndex);
  if (!tile && routeIndex == null) return null;
  const r = tile ? null : (routes || []).find(x => num(x?.routeIndex) === routeIndex) || null;
  return {
    kind: tile ? 'tile' : 'route', routeIndex, layerId: p.layerId || '', src: p.sourceId || r?.sourceId || null,
    x: hundred(p.x), y: hundred(p.y), w: hundred(p.w), h: hundred(p.h), fit: tile ? 'fill' : (r?.fitMode || r?.fit || 'fill'),
    framing: tile ? framingOf(null) : framingOf(r),
    crop: tile ? { left: num(p.cropLeftPercent, 0), right: num(p.cropRightPercent, 0) } : null,
  };
}

function routeBox(r, i) {
  const x = r.x ?? r.rectX ?? r.rect?.x, y = r.y ?? r.rectY ?? r.rect?.y;
  const w = r.w ?? r.width ?? r.rectWidth ?? r.rect?.width, h = r.h ?? r.height ?? r.rectHeight ?? r.rect?.height;
  if ([x, y, w, h].some(v => typeof v !== 'number')) return null;
  return {
    kind: 'route', routeIndex: num(r.routeIndex, i), src: r.sourceId ?? null,
    x: pct(x), y: pct(y), w: pct(w), h: pct(h), fit: r.fitMode || r.fit || 'fill',
    framing: framingOf(r), crop: null,
  };
}

export function mapScenes(raw, sceneList) {
  const src = Array.isArray(raw?.scenes) ? raw.scenes : Array.isArray(sceneList) ? sceneList : [];
  // CVP hands each scene its key (#1610: the key stays with the scene when the operator reorders; "" = none). Only an
  // older CVP, which sends no keys, gets them by position.
  const cvpKeys = src.some(s => typeof s?.key === 'string');
  let k = 0;
  return src.map((s) => {
    let boxes = null;
    // What the core drew wins (a scene on Preview or Program: layout-placed routes and Tiles members included); else the
    // authored boxes, which exist only when every route has one.
    const placed = Array.isArray(s.placed);
    if (placed) boxes = s.placed.map(p => placedBox(p, s.routes)).filter(Boolean);
    else if (Array.isArray(s.routes)) { const b = s.routes.map(routeBox); boxes = b.every(Boolean) ? b : null; }
    const hidden = !!s.hidden;
    // Every source the scene shows, including routes the layout places (no box): "in all N scenes" counts them.
    const sources = Array.isArray(s.routes) ? s.routes.map(r => r?.sourceId).filter(Boolean) : (boxes || []).map(b => b.src).filter(Boolean);
    return { id: s.id, name: s.name || s.id, layout: s.layout || '', key: cvpKeys ? (hidden ? '' : s.key || '') : (!hidden && k < KEYS.length ? KEYS[k++] : ''), hidden, soloSourceId: s.soloSourceId ?? null, boxes, placed, sources };
  });
}

/** The scenes that show sourceId (boxed or layout-placed). */
export function scenesUsing(scenes, sourceId) { return (scenes || []).filter(sc => (sc.sources || sc.boxes?.map(b => b.src) || []).includes(sourceId)); }

/** Whether the A1 may pick what it listens to (Program, Aux, PFL): only when CVP reports the remote monitor
 * bus (rmon). On an older CVP the same action would move the desk's local monitor, so it stays off. */
export function monitorPickerEnabled(view, caps = {}) { return !!(caps.pfl || view?.audio?.pfl); }

/** The A1's listen level is this browser's playback volume of the monitor audio (rmon has no level in
 * CVP): a dB slider (-60..0) mapped to the <audio> element's 0..1 volume, -60 = silent. */
// Audio return buses ret-1..ret-4 (#1538): read-only on the remote A1. The rows come from state.audioReturns (mode,
// level, mute); the values from the meters frame's buses[] entries with the same id. A value CVP did not measure is
// null (the page shows "—"). A CVP without returns lists none.
export function returnMeters(returns, meters) {
  const buses = Object.fromEntries((meters?.buses || []).map(b => [b.busId, b]));
  return (returns || []).filter(r => /^ret-[1-4]$/.test(r.busId)).map(r => {
    const m = buses[r.busId] || null;
    return {
      id: r.busId, label: 'RET ' + r.busId.slice(4), mode: r.mode === 'manual' ? 'Manual' : 'Program −',
      levelDb: num(r.levelDb, 0), muted: !!r.muted, excluded: (r.exclude || []).length,
      peakDbfs: num(m?.peakDbfs), lufsS: num(m?.lufsS), lufsI: num(m?.lufsI), truePeakDbfs: num(m?.truePeakDbfs),
    };
  });
}
export function listenGain(db) { return db <= -60 ? 0 : Math.min(1, Math.round(10 ** (db / 20) * 1000) / 1000); }

export function toView(raw, { sceneList = null, prev = null, now = Date.now() } = {}) {
  raw = raw || {};
  const scenes = mapScenes(raw, sceneList);
  const looks = raw.demo?.looks || {};

  const inputs = (raw.inputs || []).filter(i => i.inShow !== false).map(i => ({
    slot: i.slot, sourceId: i.sourceId ?? null, name: i.name || `Input ${i.slot}`, kind: i.kind || '',
    online: typeof i.online === 'boolean' ? i.online : null,
    tally: i.tally === 'pgm' || i.tally === 'pvw' ? i.tally : 'none',
  }));
  const sources = {};
  for (const i of inputs) {
    if (!i.sourceId) continue;
    const look = looks[i.sourceId] || null;
    sources[i.sourceId] = { id: i.sourceId, n: i.slot, name: i.name, short: look?.short || i.name, title: look?.title || '', kind: look?.kind || '', look, online: i.online, tally: i.tally, inputKind: i.kind };
  }

  const byId = Object.fromEntries(scenes.map(s => [s.id, s]));
  for (const id of [raw.activeSceneId, raw.previewSceneId]) {
    if (id && !byId[id]) { const s = { id, name: unknownSceneName(id, id === raw.previewSceneId ? 'pvw' : 'pgm', inputs), layout: '', key: '', hidden: true, soloSourceId: null, boxes: null }; scenes.push(s); byId[id] = s; }
  }

  // Lower thirds: the Guest playlist row, one line per guest on a Show Input.
  const guestRow = (raw.graphicsPlaylist || []).find(r => r.kind === 'guest') || null;
  const onPgm = raw.graphicsStrip?.onProgram || [];
  const prevSince = Object.fromEntries((prev?.l3?.rows || []).filter(r => r.on).map(r => [r.sourceId, r.since]));
  // Prefer the row's own guest entries (graphics.playlist.list reports guests bound to Show Inputs);
  // without them, every in-show input that is not a screen/clip/bars source.
  const bound = guestRow && (Array.isArray(guestRow.sourceIds) ? guestRow.sourceIds : Array.isArray(guestRow.entries) ? guestRow.entries.map(e => e.sourceId) : null);
  const l3rows = guestRow ? inputs.filter(i => i.sourceId && (bound ? bound.includes(i.sourceId) : !NOT_A_GUEST.test(i.kind) && !NOT_A_GUEST.test(sources[i.sourceId]?.kind || ''))).map(i => {
    const item = onPgm.find(it => it.rowId === guestRow.id && it.sourceId === i.sourceId);
    return { sourceId: i.sourceId, name: i.name, title: sources[i.sourceId]?.title || '', on: !!item, instanceId: item?.instanceId ?? null, since: item ? (prevSince[i.sourceId] ?? now) : null };
  }) : [];

  const qa = raw.qa ? { items: (raw.qa.items || []).map(q => ({ ...q })), currentId: raw.qa.currentId ?? null, nextId: raw.qa.nextId ?? null } : null;

  // A remote A1 listens on CVP's remote monitor bus (rmon, #1475); audioMonitor is the CVP machine's own
  // monitor, which a remote caller can never change (local-monitor-only), so it is never shown as ours.
  // rmon has no level in CVP: volumeDb stays null and the page says the level is this browser's.
  const rmon = raw.remoteMonitor || null;
  const monitor = rmon ? { source: rmon.source || 'pgm', volumeDb: null, remote: true } : null;
  const routes = raw.audioRoutes || [];
  const strips = (raw.audioStrips || []).map(s => {
    const sends = {};
    for (const bus of Object.keys(BUS_LABEL)) sends[bus] = routes.some(r => r.sourceId === s.sourceId && r.busId === bus);
    const look = looks[s.sourceId];
    return {
      id: s.sourceId, name: s.name || s.sourceId, short: look?.short || s.name || s.sourceId, n: sources[s.sourceId]?.n ?? look?.n ?? '',
      faderDb: num(s.faderDb, 0), mute: !!s.mute, solo: !!s.solo, pan: num(s.pan, 0), trimDb: num(s.trimDb, 0), locked: !!s.locked,
      pfl: monitor?.source === 'pfl:' + s.sourceId, sends, gain: Object.fromEntries(routes.filter(r => r.sourceId === s.sourceId).map(r => [r.busId, num(r.gainDb, 0)])),
    };
  });
  const tIdx = num(raw.masteringTarget);
  const target = LOUDNESS_TARGETS.find(t => t.index === tIdx) || null;

  return {
    showName: raw.showName || null,
    pgm: raw.activeSceneId || null, pvw: raw.previewSceneId || null,
    scenes, sceneById: byId, inputs, sources,
    trans: raw.transition ? { type: raw.transition.type || 'cut', durationMs: num(raw.transition.durationMs, 0) } : null,
    ftb: !!raw.programBlackout,
    leaseRules: Number.isInteger(raw.leaseRules) && raw.leaseRules >= 1 ? raw.leaseRules : 1,
    lease: raw.lease ? { holderId: raw.lease.holderId ?? null, holderName: raw.lease.holderName || 'Someone', role: raw.lease.role || '', since: raw.lease.since ?? null, local: !!raw.lease.local } : null,
    tileNames: !!raw.previewTilesNamesOn,
    l3: { rowId: guestRow?.id ?? null, autoOutMs: guestRow ? num(guestRow.playOutAfterMs, 0) : null, rows: l3rows },
    qa,
    audio: {
      strips, monitor, pfl: !!rmon,
      returns: (raw.audioReturns || []).map(r => ({ busId: r.busId, mode: r.mode, levelDb: num(r.levelDb, 0), muted: !!r.muted, exclude: [...(r.exclude || [])] })),
      master: { targetIndex: tIdx, targetLufs: target?.lufs ?? null, limiter: typeof raw.masterLimiterOn === 'boolean' ? raw.masterLimiterOn : null },
      routeEpoch: raw.audioRouteAuthorityEpoch ?? '', routeRevision: num(raw.audioRouteRevision, 0),
    },
    // Outputs CVP reports. vcam / ndi are null on a state that does not carry them (never guessed off).
    outputs: { recording: !!raw.recording, streaming: !!raw.streaming,
      vcam: typeof raw.virtualCameraOn === 'boolean' ? raw.virtualCameraOn : null, ndi: typeof raw.ndiOutputOn === 'boolean' ? raw.ndiOutputOn : null },
    // Program loudness from the state (the TD gets no meters socket); null at CVP's -120 "not measured" floor.
    loudness: { lufs: measured(raw.programLoudnessLufs), truePeak: measured(raw.programTruePeakDbfs) },
    // Overlay graphics the TD plays in and out (logo, LIVE bug, sponsor, title rows of the playlist).
    overlays: mapOverlays(raw),
    // CVP's multiview geometry (state.multiview): canvas size and tile rects 0..1; null until reported. The mode
    // and tile count let the page draw the same layout before CVP reports geometry (mvlayout.js multiviewTiles).
    mv: mapMultiview(raw.multiview),
    mvMode: typeof raw.multiviewLayoutMode === 'string' && raw.multiviewLayoutMode ? raw.multiviewLayoutMode : null,
    mvTileCount: num(raw.multiviewTileCount),
  };
}

const measured = (v) => (typeof v === 'number' && Number.isFinite(v) && v > -119 ? v : null);
const OVERLAY_KINDS = new Set(['logo', 'liveBug', 'sponsor', 'title']);
// A row tied to scenes is a switcher call (CVP resolves the target): `tied` keeps its button under the lease.
function mapOverlays(raw) {
  const onPgm = raw.graphicsStrip?.onProgram || [];
  return (raw.graphicsPlaylist || []).filter(r => OVERLAY_KINDS.has(r.kind)).map(r => ({
    id: r.id, kind: r.kind, name: r.name || r.id,
    on: !!r.onProgram || onPgm.some(i => i.rowId === r.id),
    tied: !!(r.tieMode || r.tieSceneIds?.length),
  }));
}

function mapMultiview(m) {
  if (!m || !(num(m.width, 0) > 0) || !(num(m.height, 0) > 0) || !Array.isArray(m.tiles)) return null;
  const tiles = m.tiles.filter(t => t && ['x', 'y', 'w', 'h'].every(k => typeof t[k] === 'number' && Number.isFinite(t[k])))
    .map(t => ({ role: t.role || 'source', slot: num(t.slot), sourceId: t.sourceId ?? null, label: t.label || '', tally: t.tally || 'none', x: t.x, y: t.y, w: t.w, h: t.h }));
  return { width: m.width, height: m.height, tiles };
}

function unknownSceneName(id, bus, inputs) {
  const lit = inputs.filter(i => i.tally === bus);
  if (lit.length === 1) return `${lit[0].name} full`;
  return id;
}

// Which inputs came online since the last view: CVP reports presence, the page turns it into a "joined" event.
export function joinedSince(prev, next) {
  if (!prev) return [];
  const was = Object.fromEntries(prev.inputs.map(i => [i.slot + '|' + i.sourceId, i.online]));
  return next.inputs.filter(i => i.online === true && was[i.slot + '|' + i.sourceId] === false);
}
