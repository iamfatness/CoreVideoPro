// The TD multiview: which tiles CVP draws, where, and which Show Input each one is. The page draws the SAME
// tile layout with video and without it: CVP's own geometry (state.multiview) while CVP reports it, else the
// core's layout computed here from the inputs (a port of native/src/compositor/CompositorLayout.h
// computeMultiviewLayout + centeredAspectRect). Pure: no DOM, so node --test can exercise it.
//
// Tap targets are built once per structureKey (the tiles and their rects) and painted in place on every state
// frame. Rebuilding them per frame lost taps on the live multiview (2026-12-20, 10 Zoom guests): a state frame
// landing between press and release replaced the element under the pointer and the browser sent no click.

/** The picture's rect inside a container of cw x ch when drawn with object-fit: contain. */
export function contentBox(cw, ch, vw, vh) {
  if (!(vw > 0 && vh > 0) || !(cw > 0 && ch > 0)) return { x: 0, y: 0, w: cw, h: ch };
  const s = Math.min(cw / vw, ch / vh), w = vw * s, h = vh * s;
  return { x: (cw - w) / 2, y: (ch - h) / 2, w, h };
}

const PGM_PVW_MODES = new Set(['pgmPvwTop', 'pgmPvwLarge', 'pgmPvwSide']);
const r4 = (v) => Math.round(v * 1e4) / 1e4;

function inset(r, pad) {
  const p = Math.max(0, Math.min(pad, 0.4 * Math.min(r.w, r.h)));
  return { x: r.x + p, y: r.y + p, w: r.w - 2 * p, h: r.h - 2 * p };
}
// The largest 16:9 rect inside a cell, centred, measured in canvas pixels (CompositorLayout.h centeredAspectRect).
function centered(c, cw, ch, aspect = 16 / 9) {
  const pw = c.w * cw, ph = c.h * ch;
  if (!(pw > 0 && ph > 0)) return c;
  let tw = pw, th = pw / aspect;
  if (th > ph) { th = ph; tw = ph * aspect; }
  const w = tw / cw, h = th / ch;
  return { x: c.x + (c.w - w) / 2, y: c.y + (c.h - h) / 2, w, h };
}
function gridColumns(n) { return n <= 1 ? 1 : n <= 4 ? 2 : n <= 6 ? 3 : 4; }

/**
 * CVP's multiview cells for `count` source tiles in `mode` (pgmPvwTop, pgmPvwLarge, pgmPvwSide, grid), as
 * 16:9 tiles in canvas units 0..1, rounded like state.multiview: {pvw, pgm, sources: [rect...]}. pvw/pgm are
 * null in grid mode.
 */
export function coreLayout(mode, count, width = 1920, height = 1080, pad = 0.006) {
  const n = Math.max(0, count | 0);
  const T = (c) => { const r = centered(c, width, height); return { x: r4(r.x), y: r4(r.y), w: r4(r.w), h: r4(r.h) }; };
  const cells = [];
  let pvw = null, pgm = null;
  if (mode === 'pgmPvwSide') {
    const leftW = 2 / 3, cols = n > 8 ? 2 : 1, rows = Math.max(1, Math.ceil(n / cols)), cw = (1 - leftW) / cols, ch = 1 / rows;
    pgm = inset({ x: 0, y: 0, w: leftW, h: 0.5 }, pad); pvw = inset({ x: 0, y: 0.5, w: leftW, h: 0.5 }, pad);
    for (let i = 0; i < n; i++) cells.push(inset({ x: leftW + (i % cols) * cw, y: Math.floor(i / cols) * ch, w: cw, h: ch }, pad));
  } else if (PGM_PVW_MODES.has(mode)) {
    const busY = n > 0 ? 0 : 0.25;
    pvw = inset({ x: 0, y: busY, w: 0.5, h: 0.5 }, pad); pgm = inset({ x: 0.5, y: busY, w: 0.5, h: 0.5 }, pad);
    if (n > 0) {
      const regionH = 0.5;
      let rows = 1, best = 0;
      for (let r = 1; r <= 4; r++) { const c = Math.ceil(n / r), t = Math.min(1 / c, regionH / r); if (t > best + 1e-6) { best = t; rows = r; } }
      const cols = Math.ceil(n / rows);
      let tw = 1 / cols, th = tw;
      if (th * rows > regionH) { th = regionH / rows; tw = th; }
      const top = 0.5 + (regionH - th * rows) / 2;
      for (let i = 0; i < n; i++) {
        const row = Math.floor(i / cols), col = i % cols, inRow = Math.min(cols, n - row * cols), left = (1 - tw * inRow) / 2;
        cells.push(inset({ x: left + col * tw, y: top + row * th, w: tw, h: th }, pad));
      }
    }
  } else {
    const cols = gridColumns(Math.max(1, n)), rows = Math.ceil(Math.max(1, n) / cols), p = 0.01;
    for (let i = 0; i < n; i++) cells.push({ x: (i % cols) / cols + p, y: Math.floor(i / cols) / rows + p, w: 1 / cols - 2 * p, h: 1 / rows - 2 * p });
  }
  return { pvw: pvw && T(pvw), pgm: pgm && T(pgm), sources: cells.map(T) };
}

/** The placed tile for a Show Input: the tile with its slot; only when no tile carries that slot, a tile whose
 * source is the input's source and that has no slot of its own (never another slot's tile). Null = untiled. */
export function tileForInput(tiles, input) {
  if (!tiles || !input) return null;
  const inputs = tiles.filter(t => t.kind === 'input');
  const bySlot = inputs.find(t => t.slot != null && t.slot === input.slot);
  if (bySlot) return bySlot;
  if (!input.sourceId) return null;
  return inputs.find(t => t.slot == null && t.sourceId === input.sourceId) || null;
}

/**
 * The multiview the TD draws: {from: 'cvp'|'page', width, height, tiles, untiled}. Each tile is
 * {id, kind: 'pvw'|'pgm'|'input', slot, sourceId, label, x, y, w, h} in canvas units 0..1; `untiled` lists the
 * in-show inputs CVP draws no tile for (they get a strip under the picture, so every input stays reachable).
 * With state.multiview the tiles are CVP's own; without it the page computes the core's layout for the inputs
 * CVP puts on the wall (in show, with a source that is present, in slot order, up to the tile count).
 */
export function multiviewTiles(view) {
  const inputs = view?.inputs || [];
  let from = 'page', width = 1920, height = 1080, tiles = [];
  const mv = view?.mv;
  if (mv && mv.tiles?.some(t => t.role === 'pgm') && mv.tiles.some(t => t.role === 'pvw')) {
    from = 'cvp'; width = mv.width; height = mv.height;
    tiles = mv.tiles.map((t) => {
      const kind = t.role === 'source' ? 'input' : t.role;
      const id = kind !== 'input' ? kind : t.slot != null ? 'in:' + t.slot : 'src:' + (t.sourceId || t.label);
      return { id, kind, slot: kind === 'input' ? t.slot ?? null : null, sourceId: t.sourceId ?? null, label: t.label || '', x: t.x, y: t.y, w: t.w, h: t.h };
    });
    // Two tiles can never share a tap target: a repeated id keeps the first tile (CVP never sends one).
    const seen = new Set(); tiles = tiles.filter(t => !seen.has(t.id) && seen.add(t.id));
  } else {
    const mode = view?.mvMode || 'pgmPvwTop';
    const wall = inputs.filter(i => i.sourceId && i.online !== false);
    const cap = PGM_PVW_MODES.has(mode) ? Math.max(1, view?.mvTileCount || 16) : wall.length;
    const shown = wall.slice(0, Math.min(wall.length, cap));
    const L = coreLayout(mode, shown.length);
    if (L.pvw) tiles.push({ id: 'pvw', kind: 'pvw', slot: null, sourceId: null, label: 'Preview', ...L.pvw });
    if (L.pgm) tiles.push({ id: 'pgm', kind: 'pgm', slot: null, sourceId: null, label: 'Program', ...L.pgm });
    shown.forEach((i, k) => tiles.push({ id: 'in:' + i.slot, kind: 'input', slot: i.slot, sourceId: i.sourceId, label: i.name, ...L.sources[k] }));
  }
  const untiled = inputs.filter(i => !tileForInput(tiles, i));
  return { from, width, height, tiles, untiled };
}

/** What the tap targets depend on: tile ids and rects, the canvas, the untiled inputs. Tally, names, presence,
 * pending marks and the picture never change it, so a state frame never rebuilds a target under the finger. */
export function structureKey(plan) {
  return JSON.stringify([plan.width, plan.height, plan.tiles.map(t => [t.id, t.x, t.y, t.w, t.h]), plan.untiled.map(i => i.slot)]);
}

/** The tile under a point given in canvas units 0..1, or null (the gaps between tiles). */
export function tileAt(plan, x, y) {
  return plan.tiles.find(t => x >= t.x && x < t.x + t.w && y >= t.y && y < t.y + t.h) || null;
}
