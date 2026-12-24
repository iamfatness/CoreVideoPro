// Shared helpers for the console pages. DOM is built with createElement/textContent only (never an
// HTML string), so names from the API are always inert text.
import { createSecretTracker, secretState } from "/secret-state.js";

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

/** Escape inside `container` runs `cancel` (edit panels and confirmations). */
export function escapeCancels(container, cancel) {
  container.addEventListener("keydown", (ev) => {
    if (ev.key !== "Escape") return;
    ev.preventDefault();
    ev.stopPropagation();
    cancel();
  });
}

/**
 * An inline confirmation in `panel` (no modal). For a destructive action (`danger`, the default)
 * focus starts on Cancel, so a repeated Enter never confirms it; Escape cancels and focus returns to
 * `back`, the button that opened it (marked aria-expanded while open). `text` is a line or lines;
 * `run` returns an api() result, shown in the panel on failure; `done(r)` runs after success.
 */
export function confirmIn(panel, { text, label, danger = true, back, run, done, errorText }) {
  const yes = el("button", { class: `btn ${danger ? "btn-danger" : "btn-primary"} btn-small`, type: "button" }, label);
  const no = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Cancel");
  const err = el("div", { class: "flash" });
  const box = el("div", { class: "confirm", role: "group" }, ...[].concat(text).map((t) => el("p", { class: "confirm-text", text: t })), err, el("div", { class: "confirm-buttons" }, yes, no));
  if (box.firstChild) {
    const id = `confirm-${++confirmSeq}`;
    box.firstChild.id = id;
    box.setAttribute("aria-labelledby", id);
  }
  panel.replaceChildren(box);
  if (back) back.setAttribute("aria-expanded", "true");
  const close = (focusBack) => {
    panel.replaceChildren();
    if (back) {
      back.setAttribute("aria-expanded", "false");
      if (focusBack) back.focus();
    }
  };
  if (danger) no.focus();
  else yes.focus();
  no.addEventListener("click", () => close(true));
  escapeCancels(box, () => close(true));
  yes.addEventListener("click", () =>
    busy(yes, async () => {
      const r = await run();
      if (!r.ok) {
        flash(err, "error", errorText ? errorText(r.data.error, r.status) : commonError(r.data.error, r.status) || "That didn't work. Try again.");
        yes.focus();
        return;
      }
      close(false);
      await done(r);
    }),
  );
  return box;
}

let confirmSeq = 0;
/** A secret's status beside its title (labels only, no instructions). */
export const SHOWN_ONCE = "Shown once";
let secretSeq = 0;
/** Secrets on screen that nobody has copied yet (secret-state.js). */
const secrets = createSecretTracker();

function guardUnload(ev) {
  if (secrets.pending > 0) {
    ev.preventDefault();
    ev.returnValue = "";
  }
}
window.addEventListener("beforeunload", guardUnload);

/**
 * Shows a secret once (an invite link, an enrolment token, a new organisation's owner link) in
 * `slot`. It looks unlike a success message: the title is the label with a "Shown once" status (labels
 * only, no instructions). The value sits in a
 * read-only box that wraps, with Copy. It counts as copied only when the clipboard write succeeds,
 * or when the person copies or selects the whole value themselves (the page's own select() after a
 * failed write never counts). Until then Done asks first ("Not copied. This … can't be shown
 * again."), and leaving the page asks the browser to confirm. A second secret is added above
 * the first, never in its place, so an uncopied one is never lost. Done clears the value and removes
 * the box; nothing stores it, and no list route ever returns it again.
 * @param {{ noun: "link"|"token", what: string, lines?: string[], value: string, label: string, onDone?: () => void }} o
 */
export function showSecret(slot, { noun, what, lines = [], value, label, onDone }) {
  const id = `secret-${++secretSeq}`;
  const state = secretState(secrets);
  const field = el("textarea", { class: "input mono secret-value", id: `${id}-value`, readonly: true, rows: "3", spellcheck: "false", autocomplete: "off", "aria-describedby": `${id}-what` });
  field.value = value;
  const status = el("p", { class: "hint secret-status", "aria-live": "polite" });
  const copy = el("button", { class: "btn btn-primary", type: "button" }, `Copy ${noun}`);
  const done = el("button", { class: "btn btn-quiet", type: "button" }, "Done");
  const check = el("div", { class: "secret-check" });
  const heading = el("h3", { id: `${id}-title`, tabindex: "-1" }, icon("warn"), el("span", { text: label }), el("span", { class: "pill pill-warn", text: SHOWN_ONCE }));
  const box = el(
    "div",
    { class: "secret", role: "group", "aria-labelledby": `${id}-title` },
    heading,
    el("p", { class: "secret-what", id: `${id}-what`, text: what }),
    ...lines.map((t) => el("p", { text: t })),
    el("label", { class: "sr-only", for: field.id, text: label }),
    field,
    el("div", { class: "actions secret-actions" }, copy, done),
    status,
    check,
  );
  const showCopied = (text) => {
    done.textContent = `I've copied the ${noun}`;
    check.replaceChildren();
    if (text) status.textContent = text;
  };
  // A selection counts only when the person made it (pointer or keyboard in the field), never the
  // page's own select() after a failed write.
  let byPerson = false;
  field.addEventListener("pointerdown", () => (byPerson = true));
  field.addEventListener("keydown", () => (byPerson = true));
  field.addEventListener("copy", () => {
    if (state.userCopied()) showCopied("Copied.");
  });
  field.addEventListener("select", () => {
    if (state.selected(byPerson, field.selectionEnd - field.selectionStart >= value.length)) showCopied("");
  });
  copy.addEventListener("click", async () => {
    let ok = false;
    try {
      await navigator.clipboard.writeText(field.value);
      ok = true;
    } catch {
      ok = false;
    }
    if (ok && state.copySucceeded()) {
      showCopied("Copied.");
      return;
    }
    if (ok) return;
    state.copyFailed();
    // Help them copy it by hand; this selection is the page's, so it doesn't count as copied.
    byPerson = false;
    field.focus();
    field.select();
    status.textContent = `Couldn't copy the ${noun}. It's selected: press Ctrl+C (or Cmd+C) to copy it yourself.`;
  });
  let removed = false;
  const close = () => {
    if (removed) return;
    removed = true;
    state.closeAnyway();
    field.value = "";
    box.remove();
    if (onDone) onDone();
  };
  done.addEventListener("click", () => {
    if (state.done() === "close") return close();
    const anyway = el("button", { class: "btn btn-danger btn-small", type: "button" }, "Close anyway");
    const backBtn = el("button", { class: "btn btn-quiet btn-small", type: "button" }, `Back to the ${noun}`);
    const back = () => {
      check.replaceChildren();
      done.focus();
    };
    const q = el("div", { class: "confirm", role: "group" }, el("p", { class: "confirm-text", text: `Not copied. This ${noun} can't be shown again.` }), el("div", { class: "confirm-buttons" }, anyway, backBtn));
    check.replaceChildren(q);
    backBtn.focus();
    backBtn.addEventListener("click", back);
    escapeCancels(q, back);
    anyway.addEventListener("click", close);
  });
  // Never replace a secret still on screen: the newest goes on top, each keeps its own guard.
  slot.prepend(box);
  heading.focus();
  announce("warn", `${label}: ${SHOWN_ONCE}`);
  return box;
}
