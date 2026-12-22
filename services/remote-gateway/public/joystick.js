// Spring-back joystick + zoom rocker with PTZ-style rate control.
// Push further = move faster; release = stop. Also reads a USB gamepad/joystick
// (left stick pans, right stick Y or triggers zoom) through the Gamepad API.

const CSS = `
.joy { position: relative; width: var(--joy, 140px); aspect-ratio: 1; border-radius: 50%; background: radial-gradient(circle at 50% 50%, #1a2229 0 58%, #11171b 59%); border: 1px solid var(--edge); touch-action: none; cursor: grab; user-select: none; }
.joy::before, .joy::after { content: ""; position: absolute; background: #2a343b; }
.joy::before { left: 50%; top: 12%; bottom: 12%; width: 1px; } .joy::after { top: 50%; left: 12%; right: 12%; height: 1px; }
.joy .knob { position: absolute; left: 50%; top: 50%; width: 42%; aspect-ratio: 1; border-radius: 50%; transform: translate(-50%,-50%); background: radial-gradient(circle at 40% 35%, #dfe5e9, #9aa4ab 70%); box-shadow: 0 4px 10px rgba(0,0,0,.6); z-index: 1; transition: transform .18s cubic-bezier(.16,1,.3,1); }
.joy.active { cursor: grabbing; border-color: var(--amb); } .joy.active .knob { transition: none; }
.rock { position: relative; width: 44px; height: var(--joy, 140px); border-radius: 22px; background: #11171b; border: 1px solid var(--edge); touch-action: none; user-select: none; cursor: ns-resize; }
.rock span { position: absolute; left: 0; right: 0; text-align: center; font: 600 11px var(--mono); color: var(--mut); pointer-events: none; }
.rock .tele { top: 8px; } .rock .wide { bottom: 8px; }
.rock .knob { position: absolute; left: 4px; right: 4px; top: 50%; height: 34px; border-radius: 17px; transform: translateY(-50%); background: linear-gradient(#dfe5e9, #9aa4ab); box-shadow: 0 3px 8px rgba(0,0,0,.6); transition: transform .18s cubic-bezier(.16,1,.3,1); }
.rock.active { border-color: var(--amb); } .rock.active .knob { transition: none; }
.land { position: absolute; z-index: 5; width: 0; height: 0; pointer-events: none; }
.land i { position: absolute; left: 50%; top: 50%; width: max(18px, var(--d, 10%)); aspect-ratio: 1; transform: translate(-50%,-50%); border: 2px dashed var(--pvw-tx); border-radius: 50%; box-shadow: 0 0 0 1px rgba(0,0,0,.6); }
.land i::before, .land i::after { content: ""; position: absolute; background: var(--pvw-tx); left: 50%; top: 50%; transform: translate(-50%,-50%); }
.land i::before { width: 10px; height: 2px; } .land i::after { width: 2px; height: 10px; }
`;
let styled = false;
function style() { if (styled) return; styled = true; const s = document.createElement('style'); s.textContent = CSS; document.head.append(s); }

const curve = (v) => Math.sign(v) * Math.pow(Math.abs(v), 1.8);   // fine control near centre

// Creates a joystick inside `host`. onRate(vx, vy) is called every frame with -1..1 rates.
export function joystick(host, onRate, onRelease) {
  style();
  const el = document.createElement('div'); el.className = 'joy'; el.setAttribute('role', 'application'); el.setAttribute('aria-label', 'Joystick: drag to move the picture, release to stop');
  const knob = document.createElement('div'); knob.className = 'knob'; el.append(knob); host.append(el);
  let v = { x: 0, y: 0 }, active = false;
  const set = (x, y) => { v = { x, y }; const r = el.clientWidth * 0.32; knob.style.transform = `translate(calc(-50% + ${x * r}px), calc(-50% + ${y * r}px))`; };
  const fromEvent = (e) => { const b = el.getBoundingClientRect(); let x = (e.clientX - b.left - b.width / 2) / (b.width * 0.32), y = (e.clientY - b.top - b.height / 2) / (b.height * 0.32); const m = Math.hypot(x, y); if (m > 1) { x /= m; y /= m; } set(x, y); };
  el.addEventListener('pointerdown', (e) => { active = true; el.classList.add('active'); el.setPointerCapture(e.pointerId); fromEvent(e); });
  el.addEventListener('pointermove', (e) => active && fromEvent(e));
  const end = () => { if (!active) return; active = false; el.classList.remove('active'); set(0, 0); onRelease?.(); };
  el.addEventListener('pointerup', end); el.addEventListener('pointercancel', end);
  return { el, rate: () => ({ x: curve(v.x), y: curve(v.y) }), isActive: () => active, set };
}

// Vertical spring-back zoom rocker. Up = tighter (tele), down = wider.
export function rocker(host, onRelease) {
  style();
  const el = document.createElement('div'); el.className = 'rock'; el.setAttribute('aria-label', 'Zoom rocker: push up to zoom in, down to zoom out');
  el.innerHTML = '<span class="tele">T</span><span class="wide">W</span><div class="knob"></div>'; host.append(el);
  const knob = el.querySelector('.knob'); let z = 0, active = false;
  const set = (v) => { z = v; knob.style.transform = `translateY(calc(-50% + ${-v * el.clientHeight * 0.34}px))`; };
  el.addEventListener('pointerdown', (e) => { active = true; el.classList.add('active'); el.setPointerCapture(e.pointerId); move(e); });
  const move = (e) => { if (!active) return; const b = el.getBoundingClientRect(); set(Math.max(-1, Math.min(1, -(e.clientY - b.top - b.height / 2) / (b.height * 0.34)))); };
  el.addEventListener('pointermove', move);
  const end = () => { if (!active) return; active = false; el.classList.remove('active'); set(0); onRelease?.(); };
  el.addEventListener('pointerup', end); el.addEventListener('pointercancel', end);
  return { el, rate: () => curve(z), isActive: () => active };
}

// Held arrow keys / +/- produce the same rates as the stick (rate control, not steps).
const held = new Set();
addEventListener('keydown', (e) => { if (['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown', '+', '=', '-', 'Shift'].includes(e.key)) held.add(e.key); });
addEventListener('keyup', (e) => held.delete(e.key));
addEventListener('blur', () => held.clear());
export function keyRates() {
  const s = held.has('Shift') ? 1 : 0.35;
  return { x: ((held.has('ArrowRight') ? 1 : 0) - (held.has('ArrowLeft') ? 1 : 0)) * s, y: ((held.has('ArrowDown') ? 1 : 0) - (held.has('ArrowUp') ? 1 : 0)) * s, z: ((held.has('+') || held.has('=') ? 1 : 0) - (held.has('-') ? 1 : 0)) * s };
}

// First connected gamepad: left stick pan, right stick Y (or triggers) zoom. Dead zone 0.12.
export function padRates() {
  const p = [...(navigator.getGamepads?.() || [])].find(Boolean);
  if (!p) return null;
  const dz = (v) => Math.abs(v) < 0.12 ? 0 : (v - Math.sign(v) * 0.12) / 0.88;
  const zTrig = (p.buttons[7]?.value || 0) - (p.buttons[6]?.value || 0);
  return { x: curve(dz(p.axes[0] || 0)), y: curve(dz(p.axes[1] || 0)), z: zTrig || curve(-dz(p.axes[3] || 0)), id: p.id };
}

// Drives a framing value {x,y,z} from all inputs each frame. speed in %/s at full deflection.
// Velocity eases toward the stick (exponential, ~90 ms in, ~110 ms out), so moves start
// and stop smoothly instead of jerking. Because the slow-down is exponential, the stopping
// point is known in advance: position + velocity × TAU_OUT. onPredict gets that landing
// point every frame while moving (null once settled) so the UI can show where it will stop.
export const TAU_IN = 0.09, TAU_OUT = 0.11;
export function driver({ joy, rock, get, set, onIdle, onPredict, speed = 60, zspeed = 0.9 }) {
  let last = performance.now(), moving = false;
  const v = { x: 0, y: 0, z: 0 };
  function tick(t) {
    const dt = Math.min(0.05, (t - last) / 1000); last = t;
    const j = joy?.rate() || { x: 0, y: 0 }, k = keyRates(), g = padRates() || { x: 0, y: 0, z: 0 };
    const tgt = { x: clamp1(j.x + k.x + g.x) * speed, y: clamp1(j.y + k.y + g.y) * speed, z: clamp1((rock?.rate() || 0) + k.z + g.z) * zspeed };
    const f = get();
    if (!f) { v.x = v.y = v.z = 0; moving = false; requestAnimationFrame(tick); return; }
    for (const a of ['x', 'y', 'z']) {
      const pushing = Math.abs(tgt[a]) > Math.abs(v[a]) && Math.sign(tgt[a] || v[a]) === Math.sign(v[a] || tgt[a]);
      const tau = pushing ? TAU_IN : TAU_OUT;
      v[a] += (tgt[a] - v[a]) * (1 - Math.exp(-dt / tau));
    }
    const live = Math.abs(v.x) > 0.5 || Math.abs(v.y) > 0.5 || Math.abs(v.z) > 0.005 || tgt.x || tgt.y || tgt.z;
    if (live) {
      moving = true;
      const n = { x: clamp(f.x + v.x * dt, -60, 60), y: clamp(f.y + v.y * dt, -60, 60), z: clamp(f.z + v.z * dt, 1, 2.5) };
      set(n);
      // Where it lands if released now (exponential decay integrates to v × TAU_OUT).
      onPredict?.({ x: clamp(n.x + v.x * TAU_OUT, -60, 60), y: clamp(n.y + v.y * TAU_OUT, -60, 60), z: clamp(n.z + v.z * TAU_OUT, 1, 2.5) }, n);
    } else if (moving) { moving = false; v.x = v.y = v.z = 0; onPredict?.(null); onIdle?.(); }
    requestAnimationFrame(tick);
  }
  requestAnimationFrame(tick);
}

// Places a landing marker (crosshair) on the face of the feed inside `box` as it would look at framing `to`.
export function landing(box, to) {
  let m = box.querySelector('.land');
  if (!to) { m?.remove(); return; }
  const feed = box.querySelector('.feed'), head = feed?.querySelector('.who i');
  if (!head) return;
  if (!m) { m = document.createElement('div'); m.className = 'land'; m.innerHTML = '<i></i>'; box.append(m); }
  const br = box.getBoundingClientRect(), hr = head.getBoundingClientRect();
  const cur = { x: +feed.style.getPropertyValue('--x') || 0, y: +feed.style.getPropertyValue('--y') || 0, z: +feed.style.getPropertyValue('--z') || 1 };
  // face centre in box-percent at current framing, mapped back to unscaled, then forward to target
  const fx = ((hr.left + hr.width / 2) - br.left) / br.width * 100, fy = ((hr.top + hr.height * 0.45) - br.top) / br.height * 100;
  const ux = 50 + (fx - 50 - cur.x) / cur.z, uy = 50 + (fy - 50 - cur.y) / cur.z;
  const tx = 50 + (ux - 50) * to.z + to.x, ty = 50 + (uy - 50) * to.z + to.y;
  m.style.left = tx + '%'; m.style.top = ty + '%'; m.style.setProperty('--d', (hr.width / br.width * 100 / cur.z * to.z) + '%');
}
const clamp = (v, a, b) => Math.max(a, Math.min(b, v));
const clamp1 = (v) => clamp(v, -1, 1);
