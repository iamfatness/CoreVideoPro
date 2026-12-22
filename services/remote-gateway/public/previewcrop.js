// Framing from the Preview tile (owner design 2026-12-20): the page crops each person's box out of CVP's live multiview
// video, using the multiview's Preview (or Program) tile rect (state.multiview) and the box the core drew for the scene
// (state.scenes[].placed). Pure: no DOM, so node --test can exercise it.

const clamp = (v, a, b) => Math.max(a, Math.min(b, v));

/** The multiview tile that shows `bus` ('pvw' | 'pgm'), or null while CVP reports no multiview geometry. */
export function busTile(view, bus) {
  if (!bus) return null;
  return view?.mv?.tiles?.find(t => t.role === bus) || null;
}

/** Which bus shows `sceneId` for framing: Program when it is on air (moves wait for Apply), else Preview, else null. */
export function busOf(view, sceneId) {
  if (!sceneId || !view) return null;
  return view.pgm === sceneId ? 'pgm' : view.pvw === sceneId ? 'pvw' : null;
}

/**
 * The part of the multiview picture that shows `box` (percent of the scene canvas, as map.js gives it) inside `tile`
 * (multiview units 0..1). No box: the whole tile. Returns multiview units {x, y, w, h}, or null without a tile.
 */
export function cropRegion(tile, box = null) {
  if (!tile || !(tile.w > 0) || !(tile.h > 0)) return null;
  if (!box) return { x: tile.x, y: tile.y, w: tile.w, h: tile.h };
  const bx = clamp(box.x / 100, 0, 1), by = clamp(box.y / 100, 0, 1);
  const bw = clamp(box.w / 100, 0, 1 - bx), bh = clamp(box.h / 100, 0, 1 - by);
  if (!(bw > 0) || !(bh > 0)) return null;
  return { x: tile.x + bx * tile.w, y: tile.y + by * tile.h, w: bw * tile.w, h: bh * tile.h };
}

/**
 * CSS (percent strings) for the whole multiview <video> inside a container that must show only `region`: the video is
 * scaled so the region fills the container and shifted so it sits at the container's origin (object-fit: fill).
 */
export function cropStyle(region) {
  if (!region || !(region.w > 0) || !(region.h > 0)) return null;
  const p = (v) => `${Math.round(v * 1e4) / 1e4}%`;
  return { width: p(100 / region.w), height: p(100 / region.h), left: p(-region.x / region.w * 100), top: p(-region.y / region.h * 100) };
}

/** The aspect (width / height) a crop container needs, given the multiview canvas size. */
export function cropAspect(region, mvWidth = 1920, mvHeight = 1080) {
  if (!region || !(region.h > 0) || !(mvHeight > 0)) return 16 / 9;
  return (region.w * mvWidth) / (region.h * mvHeight);
}

/** The box under a point (percent of the canvas): the topmost one, i.e. the last drawn. -1 = none. */
export function boxAt(boxes, x, y) {
  for (let i = (boxes?.length || 0) - 1; i >= 0; i--) {
    const b = boxes[i];
    if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) return i;
  }
  return -1;
}

// ---- Tiles members: left/right only (owner ruling 2026-12-21: "Left/right now, zoom later", #1528) ----
// CVP stores a member's crop as cropLeft / cropRight percent (0..45 each). The page edits it as
// slide (positive = the window moves right: more cropped on the left) and tighten (total cropped).

export const CROP_MAX = 45;

/** {left, right} -> {slide, tighten}. */
export function fromCrop(crop) {
  const l = clamp(+crop?.left || 0, 0, CROP_MAX), r = clamp(+crop?.right || 0, 0, CROP_MAX);
  return { slide: round((l - r) / 2), tighten: round(l + r) };
}

/** {slide, tighten} -> {left, right}, kept inside 0..45 each (tighten first, then the slide that still fits). */
export function toCrop({ slide = 0, tighten = 0 } = {}) {
  const t = clamp(+tighten || 0, 0, 2 * CROP_MAX);
  const half = t / 2, room = Math.min(half, CROP_MAX - half);
  const s = clamp(+slide || 0, -room, room);
  return { left: round(half + s), right: round(half - s) };
}

const round = (v) => Math.round(v * 100) / 100;
