// Framing units: the ONE place that converts between what the pages edit and what CVP stores.
//
// Pages edit a draft {x, y, z}: x/y = how far the picture is shifted, in percent of the box
// (positive x moves the picture right, positive y moves it down), z = zoom (1 = natural size).
// CVP stores SourceRoute.SourceScale (1..4 on the remote contract) and SourceOffsetX/Y (-1..1),
// which the compositor reads as a fraction of the available travel
// (native/src/compositor/CompositorLayout.h computeSourceFraming):
//   imageX = centre + (renderW >= destW ? -offsetX : offsetX) * |renderW - destW| / 2
// So an offset only means something when the rendered source is bigger (or smaller) than the box.
// A 16:9 source filling a full-frame 16:9 box at zoom 1 has no travel and cannot pan.

export const SCALE_MIN = 1, SCALE_MAX = 4;
const clamp = (v, a, b) => Math.max(a, Math.min(b, v));

// geom: { boxAspect, srcAspect?, fit? }  boxAspect = box width / box height in pixels.
export function boxGeom(box, canvasAspect = 16 / 9) {
  const boxAspect = box && box.h > 0 ? (box.w / box.h) * canvasAspect : canvasAspect;
  return { boxAspect, srcAspect: box?.srcAspect || 16 / 9, fit: box?.fit || 'fill' };
}

// Rendered source size relative to the box (1 = same as the box) at zoom z.
function rendered(z, g) {
  const ratio = (g.srcAspect || 16 / 9) / (g.boxAspect || 16 / 9);
  const wider = ratio > 1 + 1e-3, taller = ratio < 1 - 1e-3;
  let w = 1, h = 1;
  if (g.fit === 'fit' || g.fit === 'contain') { if (wider) h = 1 / ratio; else if (taller) w = ratio; }
  else if (g.fit !== 'stretch') { if (wider) w = ratio; else if (taller) h = 1 / ratio; }
  return { w: w * z, h: h * z };
}

// Half the travel, in percent of the box, and which way an offset moves the picture.
export function travel(z, g) {
  const r = rendered(clamp(z, SCALE_MIN, SCALE_MAX), g);
  return { tx: Math.abs(r.w - 1) / 2 * 100, ty: Math.abs(r.h - 1) / 2 * 100, sx: r.w >= 1 ? -1 : 1, sy: r.h >= 1 ? -1 : 1 };
}

// Keep a draft inside what the compositor can actually show.
export function clampDraft(f, g) {
  const z = clamp(+f.z || 1, SCALE_MIN, SCALE_MAX);
  const t = travel(z, g);
  return { x: clamp(+f.x || 0, -t.tx, t.tx), y: clamp(+f.y || 0, -t.ty, t.ty), z };
}

export function toWire(f, g) {
  const d = clampDraft(f, g), t = travel(d.z, g);
  const off = (v, tr, s) => (tr > 1e-4 ? clamp(s * v / tr, -1, 1) : 0);
  return { scale: round(d.z, 4), offsetX: round(off(d.x, t.tx, t.sx), 4), offsetY: round(off(d.y, t.ty, t.sy), 4) };
}

export function fromWire(w, g) {
  const z = clamp(w?.scale ?? 1, SCALE_MIN, SCALE_MAX), t = travel(z, g);
  return { x: round(t.sx * clamp(w?.offsetX ?? 0, -1, 1) * t.tx, 3) || 0, y: round(t.sy * clamp(w?.offsetY ?? 0, -1, 1) * t.ty, 3) || 0, z };
}

const round = (v, n) => Math.round(v * 10 ** n) / 10 ** n;
