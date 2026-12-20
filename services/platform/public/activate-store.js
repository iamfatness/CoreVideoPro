// The pending activation code, kept in this tab while the person signs in or joins an organisation
// (sessionStorage: this tab, this origin, gone when the tab closes). The code arrives in the app's
// link (in the /activate query); once stored it is taken out of the address bar and never put back into a
// URL. Same pattern as invite-store.js.

export const PENDING_CODE_KEY = "cvm.pending-activation";
const CODE_RE = /^[BCDFGHJKLMNPQRSTVWXZ]{4}-[BCDFGHJKLMNPQRSTVWXZ]{4}$/;

function store() {
  try {
    return window.sessionStorage;
  } catch {
    return null;
  }
}

/** "bcdf ghjk" -> "BCDF-GHJK" when it is a well-formed user code, else null. */
export function normaliseCode(raw) {
  const v = String(raw || "").toUpperCase().replace(/[\s-]/g, "");
  const c = v.length === 8 ? `${v.slice(0, 4)}-${v.slice(4)}` : v;
  return CODE_RE.test(c) ? c : null;
}

export function readPendingCode(s = store()) {
  try {
    const v = s ? s.getItem(PENDING_CODE_KEY) : null;
    return v && CODE_RE.test(v) ? v : null;
  } catch {
    return null;
  }
}

export function savePendingCode(s, code) {
  try {
    const c = normaliseCode(code);
    if (s && c) s.setItem(PENDING_CODE_KEY, c);
  } catch {
    // Storage blocked: the code is still on the machine's screen.
  }
}

export function clearPendingCode(s = store()) {
  try {
    if (s) s.removeItem(PENDING_CODE_KEY);
  } catch {
    // Nothing to clear.
  }
}

export function pageStore() {
  return store();
}
