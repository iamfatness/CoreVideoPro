// Show-wide internal tally stream for CoreVideo Connect (#1544). Pure: no I/O, no dependencies.
//
// Served only by the TallyInternal entrypoint (a Cloudflare service binding); the public handler on
// tally.iamfatness.us never routes here. Contract (Connect phase 1 plan, "Tally internal stream"):
//   {"v":1,"status":…,"program":[…],"preview":[…],"known":[…],"ageMs":n}
// status is live, no-core, no-meeting or off (as published), stale (a non-off show silent for more
// than 5 s) or no-show (nothing ever published). PIN lists are sorted ascending and are carried only
// while the status is live: every other status sends empty lists, so a consumer can never derive a
// colour from a state that is not live.

export const SHOW_NAME_RE = /^[A-Za-z0-9_-]{1,64}$/;
export const MAX_INTERNAL_SOCKETS_PER_SHOW = 16;
export const INTERNAL_TAG = "internal";

const STATUSES = new Set(["live", "no-core", "no-meeting", "off", "stale", "no-show"]);
const KEYS = ["ageMs", "known", "preview", "program", "status", "v"];
const MAX_PIN = 99999999;
const MAX_PINS = 512;

const sorted = (set) => [...set].sort((a, b) => a - b);

// `show` is the TallyShow state (null before any publish), as stateForPin reads it.
export function internalMessage(show, nowMs, staleAfterMs = 5000) {
  if (!show) return { v: 1, status: "no-show", program: [], preview: [], known: [], ageMs: 0 };
  const ageMs = Math.max(0, nowMs - show.receivedAtMs);
  const status = show.status !== "off" && ageMs > staleAfterMs ? "stale" : show.status;
  if (status !== "live") return { v: 1, status, program: [], preview: [], known: [], ageMs };
  return {
    v: 1,
    status,
    program: sorted(show.program),
    preview: sorted(show.preview),
    known: sorted(show.known),
    ageMs,
  };
}

function pinListOk(v) {
  return (
    Array.isArray(v) &&
    v.length <= MAX_PINS &&
    v.every((n) => Number.isInteger(n) && n >= 0 && n <= MAX_PIN) &&
    v.every((n, i) => i === 0 || v[i - 1] < n)
  );
}

// The schema every internal message satisfies; the shared fixture is checked against it.
export function validateInternalMessage(m) {
  const bad = (error) => ({ ok: false, error });
  if (m === null || typeof m !== "object" || Array.isArray(m)) return bad("message must be an object");
  const keys = Object.keys(m).sort();
  if (keys.length !== KEYS.length || keys.some((k, i) => k !== KEYS[i])) return bad(`keys must be ${KEYS.join(", ")}`);
  if (m.v !== 1) return bad("v must be 1");
  if (!STATUSES.has(m.status)) return bad("unknown status");
  for (const name of ["program", "preview", "known"]) {
    if (!pinListOk(m[name])) return bad(`${name} must be ascending integers 0..${MAX_PIN}`);
    if (m.status !== "live" && m[name].length > 0) return bad(`${name} must be empty unless live`);
  }
  if (!Number.isInteger(m.ageMs) || m.ageMs < 0) return bad("ageMs must be a non-negative integer");
  return { ok: true };
}

// Routes a request that arrived through the service binding. Returns
// { show, action: "watch-all" | "snapshot" } or a Response to send as is.
export function routeInternal(request) {
  const json = (value, status, headers = {}) =>
    new Response(JSON.stringify(value), {
      status,
      headers: { "content-type": "application/json; charset=utf-8", "cache-control": "no-store", ...headers },
    });
  const url = new URL(request.url);
  const parts = url.pathname.split("/").slice(1);
  if (parts.length !== 2 || !SHOW_NAME_RE.test(parts[0])) return json({ error: "not found" }, 404);
  const [show, action] = parts;
  if (action !== "watch-all" && action !== "snapshot") return json({ error: "not found" }, 404);
  if (request.method !== "GET") return json({ error: "method not allowed" }, 405, { allow: "GET" });
  if (action === "watch-all" && (request.headers.get("upgrade") ?? "").toLowerCase() !== "websocket") {
    return json({ error: "expected a WebSocket upgrade" }, 426);
  }
  return { show, action };
}
