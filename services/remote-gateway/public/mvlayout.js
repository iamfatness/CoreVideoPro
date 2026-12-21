// Where CVP's multiview tiles sit inside the live video, so the TD page can put its tap targets, tally,
// labels and Quick-frame boxes exactly over them (rehearsal 2026-12-20: the page's own fixed layout did
// not line up with the picture). Pure: no DOM, so node --test can exercise it.

/** The picture's rect inside a container of cw x ch when drawn with object-fit: contain. */
export function contentBox(cw, ch, vw, vh) {
  if (!(vw > 0 && vh > 0) || !(cw > 0 && ch > 0)) return { x: 0, y: 0, w: cw, h: ch };
  const s = Math.min(cw / vw, ch / vh), w = vw * s, h = vh * s;
  return { x: (cw - w) / 2, y: (ch - h) / 2, w, h };
}

/**
 * One placed cell per tile, as percentages of the container (so they survive a resize until the next
 * layout pass): {kind: 'pvw'|'pgm'|'input', slot, sourceId, label, tally, left, top, width, height}.
 * Null when CVP reports no geometry or no Program/Preview tile: the page keeps its own layout then.
 */
export function placeCells(mv, box, container) {
  if (!mv || !Array.isArray(mv.tiles) || !box || !(container?.w > 0 && container?.h > 0)) return null;
  if (!mv.tiles.some(t => t.role === 'pgm') || !mv.tiles.some(t => t.role === 'pvw')) return null;
  const pct = (px, total) => px / total * 100;
  return mv.tiles.map(t => ({
    kind: t.role === 'source' ? 'input' : t.role, slot: t.slot ?? null, sourceId: t.sourceId ?? null,
    label: t.label || '', tally: t.tally || 'none',
    left: pct(box.x + t.x * box.w, container.w), top: pct(box.y + t.y * box.h, container.h),
    width: pct(t.w * box.w, container.w), height: pct(t.h * box.h, container.h),
  }));
}

/** The placed tile for a Show Input: the tile with its slot; only when no tile carries that slot, a tile whose
 * source is the input's source and that has no slot of its own (never another slot's tile). Null = untiled. */
export function tileForInput(cells, input) {
  if (!cells || !input) return null;
  const inputs = cells.filter(c => c.kind === 'input');
  const bySlot = inputs.find(c => c.slot != null && c.slot === input.slot);
  if (bySlot) return bySlot;
  if (!input.sourceId) return null;
  return inputs.find(c => c.slot == null && c.sourceId === input.sourceId) || null;
}

/** Everything the video layout depends on. The TD re-lays its cells only when this changes, never per state
 * frame or video frame (no forced reflow while nothing moved). */
export function layoutKey({ mv, videoW, videoH, wrapW, naturalH, slots }) {
  return JSON.stringify([mv ?? null, videoW | 0, videoH | 0, Math.round(wrapW || 0), Math.round(naturalH || 0), slots || []]);
}
