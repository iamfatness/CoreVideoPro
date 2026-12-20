// Shared helpers for the console pages. DOM is built with createElement/textContent only (never an
// HTML string), so names from the API are always inert text.

/** The session's CSRF token, rendered by the server into <meta name="csrf-token">. */
export function csrf() {
  const m = document.querySelector('meta[name="csrf-token"]');
  return m ? m.getAttribute("content") || "" : "";
}

/**
 * One API call. POSTs send JSON with the CSRF header (the session-csrf routes also check Origin,
 * which the browser sets). Resolves to { ok, status, data }; a network failure is status 0.
 */
export async function api(path, body, method = body === undefined ? "GET" : "POST") {
  const init = { method, credentials: "same-origin", headers: { accept: "application/json" } };
  if (method === "POST") {
    init.headers = { accept: "application/json", "content-type": "application/json", "x-csrf-token": csrf() };
    init.body = JSON.stringify(body ?? {});
  }
  let res;
  try {
    res = await fetch(path, init);
  } catch {
    return { ok: false, status: 0, data: { error: "network" } };
  }
  let data = {};
  try {
    data = await res.json();
  } catch {
    data = {};
  }
  return { ok: res.ok, status: res.status, data };
}

/** Messages every page shares, by error code (or status when the code is unknown). */
export function commonError(code, status) {
  if (status === 0 || code === "network") return "Couldn't reach CoreVideo. Check your connection and try again.";
  if (status === 401 || code === "sign-in-required") return "You've been signed out. Reload the page to sign in again.";
  if (code === "csrf" || code === "bad-origin") return "This page is out of date. Reload it and try again.";
  if (status === 429 || code === "rate-limited") return "Too many tries. Wait a minute, then try again.";
  if (status >= 500) return "Something went wrong on our side. Try again in a moment.";
  return null;
}

/** el("p", { class: "x" }, "text", child, ...) */
export function el(tag, attrs = {}, ...children) {
  const n = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (v === false || v === null || v === undefined) continue;
    if (k === "class") n.className = v;
    else if (k === "text") n.textContent = v;
    else n.setAttribute(k, v === true ? "" : String(v));
  }
  for (const c of children) {
    if (c === null || c === undefined || c === false) continue;
    n.append(typeof c === "string" ? document.createTextNode(c) : c);
  }
  return n;
}

const ICONS = {
  info: [["circle", { cx: 12, cy: 12, r: 9 }], ["path", { d: "M12 11v5" }], ["path", { d: "M12 8h.01" }]],
  warn: [["path", { d: "M10.3 3.9 2.4 17.6A2 2 0 0 0 4.1 20.6h15.8a2 2 0 0 0 1.7-3L13.7 3.9a2 2 0 0 0-3.4 0z" }], ["path", { d: "M12 9v4" }], ["path", { d: "M12 17h.01" }]],
  error: [["circle", { cx: 12, cy: 12, r: 9 }], ["path", { d: "m15 9-6 6" }], ["path", { d: "m9 9 6 6" }]],
  ok: [["circle", { cx: 12, cy: 12, r: 9 }], ["path", { d: "m8 12.5 2.8 2.8L16 10" }]],
};

function icon(tone) {
  const ns = "http://www.w3.org/2000/svg";
  const svg = document.createElementNS(ns, "svg");
  for (const [k, v] of Object.entries({ class: "icon", viewBox: "0 0 24 24", width: 20, height: 20, fill: "none", stroke: "currentColor", "stroke-width": 1.75, "stroke-linecap": "round", "stroke-linejoin": "round", "aria-hidden": "true", focusable: "false" })) {
    svg.setAttribute(k, String(v));
  }
  for (const [tag, attrs] of ICONS[tone] || ICONS.info) {
    const p = document.createElementNS(ns, tag);
    for (const [k, v] of Object.entries(attrs)) p.setAttribute(k, String(v));
    svg.append(p);
  }
  return svg;
}

/** A notice (same markup as the server's): tone info|warn|error|ok, children are nodes or text. */
export function notice(tone, ...children) {
  return el("div", { class: `notice ${tone}` }, icon(tone), el("div", {}, ...children.map((c) => (typeof c === "string" ? el("p", { text: c }) : c))));
}

/** Repeats a message in the page's screen-reader live region (#status, visually hidden). */
export function announce(_tone, text) {
  const s = document.getElementById("status");
  if (!s) return;
  s.textContent = "";
  // A new text node after clearing, so the same message twice is still announced.
  if (text) setTimeout(() => (s.textContent = text), 50);
}

/**
 * Shows a message next to the control that caused it (`slot`, an element), scrolls it into view
 * when needed, and repeats it for screen readers. An empty text clears the slot.
 */
export function flash(slot, tone, text, ...extra) {
  if (!slot) return;
  slot.replaceChildren();
  if (!text) return;
  slot.append(notice(tone, text, ...extra));
  announce(tone, text);
  const r = slot.getBoundingClientRect();
  if (r.top < 0 || r.bottom > window.innerHeight) slot.scrollIntoView({ block: "nearest", behavior: "smooth" });
}

/** Marks a button busy (and disabled) while `work` runs. */
export async function busy(button, work) {
  const was = button.disabled;
  button.disabled = true;
  button.setAttribute("aria-busy", "true");
  try {
    return await work();
  } finally {
    button.removeAttribute("aria-busy");
    button.disabled = was;
  }
}

/** Shows (or clears) a field's error, wired to the input with aria-invalid. */
export function fieldError(input, errorEl, text) {
  errorEl.textContent = text || "";
  if (text) input.setAttribute("aria-invalid", "true");
  else input.removeAttribute("aria-invalid");
}

let secretSeq = 0;

/**
 * Shows a secret once (an invite link, an enrolment token) in `slot`, with Copy and Done. Done
 * clears the field and removes the box, so the secret is gone from the page; nothing stores it, and
 * no list route ever returns it again. `onDone` gets focus back to a sensible place.
 */
export function showSecret(slot, { title, lines = [], value, label, onDone }) {
  const id = `secret-${++secretSeq}`;
  const field = el("input", { class: "input mono secret-value", id: `${id}-value`, readonly: true, spellcheck: "false", autocomplete: "off" });
  field.value = value;
  const copied = el("p", { class: "hint", "aria-live": "polite" });
  const copy = el("button", { class: "btn btn-primary", type: "button" }, "Copy");
  const done = el("button", { class: "btn btn-quiet", type: "button" }, "Done");
  const heading = el("h3", { id: `${id}-title`, tabindex: "-1", text: title });
  const box = el(
    "div",
    { class: "secret", role: "group", "aria-labelledby": `${id}-title` },
    heading,
    ...lines.map((t) => el("p", { text: t })),
    el("label", { for: `${id}-value`, text: label }),
    el("div", { class: "field-row" }, field, copy),
    copied,
    el("div", { class: "actions" }, done),
  );
  copy.addEventListener("click", async () => {
    field.focus();
    field.select();
    let ok = false;
    try {
      await navigator.clipboard.writeText(field.value);
      ok = true;
    } catch {
      ok = false;
    }
    copied.textContent = ok ? "Copied." : "Couldn't copy. It's selected: press Ctrl+C (or Cmd+C).";
  });
  done.addEventListener("click", () => {
    field.value = "";
    box.remove();
    if (onDone) onDone();
  });
  slot.replaceChildren(box);
  heading.focus();
  announce("ok", title);
  return box;
}
