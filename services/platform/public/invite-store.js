// The pending invite token, kept across sign-in. The token arrives in the URL fragment
// (/invite#<token>), which browsers never send to a server. It is kept in sessionStorage (this tab,
// this origin, gone when the tab closes) while the person signs in, and sent only in the R11 POST
// body. Never in a URL query, a log or a Referer. /invite-gate.js reads the same key (it is a
// classic script and repeats the key and shape; test/pages.test.ts checks they agree).

export const PENDING_INVITE_KEY = "cvm.pending-invite";
const TOKEN_RE = /^[A-Za-z0-9_-]{32}$/;

function store() {
  try {
    return window.sessionStorage;
  } catch {
    return null;
  }
}

/** The token in a fragment ("#<token>"), or null. */
export function tokenFromHash(hash) {
  const v = String(hash || "").replace(/^#/, "");
  return TOKEN_RE.test(v) ? v : null;
}

/** The token from a pasted invite link (or a bare token), or null. */
export function tokenFromLink(text) {
  const v = String(text || "").trim();
  if (TOKEN_RE.test(v)) return v;
  const i = v.indexOf("#");
  return i >= 0 && /\/invite$/.test(v.slice(0, i).replace(/\/+$/, "")) ? tokenFromHash(v.slice(i)) : null;
}

export function readPendingInvite(s = store()) {
  try {
    const v = s ? s.getItem(PENDING_INVITE_KEY) : null;
    return v && TOKEN_RE.test(v) ? v : null;
  } catch {
    return null;
  }
}

export function savePendingInvite(s, token) {
  try {
    if (s && TOKEN_RE.test(token)) s.setItem(PENDING_INVITE_KEY, token);
  } catch {
    // Storage blocked: the token still works from the link itself.
  }
}

export function clearPendingInvite(s = store()) {
  try {
    if (s) s.removeItem(PENDING_INVITE_KEY);
  } catch {
    // Nothing to clear.
  }
}

/** The page's own storage (sessionStorage), for callers. */
export function pageStore() {
  return store();
}
