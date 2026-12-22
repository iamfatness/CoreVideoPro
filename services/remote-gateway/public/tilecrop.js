// Left/right framing for a CoreVideo Tiles member (owner ruling 2026-12-21: "Left/right now, zoom later", #1528):
// Slide moves the picture's window left or right, Tighten crops both sides. Shared by Framing and the TD's Quick frame.
import { fromCrop, toCrop, CROP_MAX } from './previewcrop.js';

const fmt = (v) => `${(Math.round(v * 10) / 10).toFixed(1)} %`;

/**
 * Builds the control into `host` once. get() -> {left, right} | null (null disables it); set({left, right}) is called on
 * every move. paint() refreshes it from get() unless a slider is under the hand.
 */
export function tileCropControl(host, { get, set, idPrefix = 'tc' }) {
  host.classList.add('cropctl');
  host.innerHTML = `
    <div class="cf"><label for="${idPrefix}S">Slide</label><input id="${idPrefix}S" type="range" min="${-CROP_MAX}" max="${CROP_MAX}" step="0.5"><output></output></div>
    <div class="cf"><label for="${idPrefix}T">Tighten</label><input id="${idPrefix}T" type="range" min="0" max="${2 * CROP_MAX}" step="0.5"><output></output></div>
    <div class="row"><button class="b" type="button" data-nudge="-2">◀</button><button class="b" type="button" data-nudge="2">▶</button><button class="b" type="button" data-reset>Reset</button></div>`;
  const [slide, tight] = host.querySelectorAll('input');
  const [oSlide, oTight] = host.querySelectorAll('output');
  const current = () => fromCrop(get() || {});
  const apply = (v) => { const c = toCrop(v); set(c); paint(true); };
  slide.oninput = () => apply({ slide: +slide.value, tighten: +tight.value });
  tight.oninput = () => apply({ slide: +slide.value, tighten: +tight.value });
  host.querySelectorAll('[data-nudge]').forEach(b => { b.onclick = () => { const v = current(); apply({ ...v, slide: v.slide + +b.dataset.nudge }); }; });
  host.querySelector('[data-reset]').onclick = () => apply({ slide: 0, tighten: 0 });
  function paint(force = false) {
    const c = get(), off = !c;
    for (const el of host.querySelectorAll('input, button')) el.disabled = off;
    const v = current();
    if (force || document.activeElement !== slide) slide.value = v.slide;
    if (force || document.activeElement !== tight) tight.value = v.tighten;
    oSlide.textContent = off ? '—' : fmt(v.slide);
    oTight.textContent = off ? '—' : fmt(v.tighten);
  }
  paint();
  return { paint };
}
