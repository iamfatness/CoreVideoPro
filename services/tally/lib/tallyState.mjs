// Pure tally state for the panelist page Worker (#1426). No I/O, no dependencies.

const STATUSES = new Set(["live", "no-core", "no-meeting", "off"]);
const MAX_PINS = 512;
const MAX_PIN = 99999999;
const MAX_SESSION = 64;
const MAX_SUPERSEDED = 16;

const bad = (error, status = 400) => ({ ok: false, status, error });

function pinList(v, name) {
  if (!Array.isArray(v)) return bad(`${name} must be an array`);
  if (v.length > MAX_PINS) return bad(`${name} has more than ${MAX_PINS} entries`, 413);
  for (const n of v) {
    if (!Number.isInteger(n) || n < 0 || n > MAX_PIN) return bad(`${name} entries must be integers 0..${MAX_PIN}`);
  }
  return null;
}

export function validatePublish(body) {
  if (body === null || typeof body !== "object" || Array.isArray(body)) return bad("body must be an object");
  if (body.v !== 1) return bad("v must be 1");
  if (typeof body.session !== "string" || body.session.length < 1 || body.session.length > MAX_SESSION) {
    return bad(`session must be a string of 1..${MAX_SESSION} characters`);
  }
  if (!Number.isInteger(body.seq) || body.seq < 0 || body.seq > Number.MAX_SAFE_INTEGER) {
    return bad("seq must be an integer 0..MAX_SAFE_INTEGER");
  }
  if (!STATUSES.has(body.status)) return bad("status must be live, no-core, no-meeting or off");
  for (const name of ["program", "preview", "known"]) {
    const err = pinList(body[name], name);
    if (err) return err;
  }
  return {
    ok: true,
    value: {
      v: 1,
      session: body.session,
      seq: body.seq,
      status: body.status,
      program: body.program.slice(),
      preview: body.preview.slice(),
      known: body.known.slice(),
    },
  };
}

// The newest session to publish owns the show. Sessions are opaque GUIDs, so "older"
// is remembered: a session that has been replaced is kept in `superseded` (bounded)
// and gets 409 if it publishes again, rather than taking the show back.
export function acceptPublish(current, incoming, nowMs = Date.now()) {
  const prevSuperseded = current?.superseded ?? [];
  if (current && incoming.session !== current.session && prevSuperseded.includes(incoming.session)) {
    return { accept: false, status: 409, next: current };
  }
  if (current && incoming.session === current.session && incoming.seq < current.seq) {
    return { accept: false, status: 200, next: current };
  }
  let superseded = prevSuperseded;
  if (current && incoming.session !== current.session) {
    superseded = [...prevSuperseded, current.session].slice(-MAX_SUPERSEDED);
  }
  return {
    accept: true,
    status: 200,
    next: {
      session: incoming.session,
      seq: incoming.seq,
      status: incoming.status,
      program: new Set(incoming.program),
      preview: new Set(incoming.preview),
      known: new Set(incoming.known),
      receivedAtMs: nowMs,
      superseded,
    },
  };
}

export function stateForPin(show, pin, nowMs, staleAfterMs = 5000) {
  if (!show) return { state: "no-show", ageMs: 0 };
  const ageMs = Math.max(0, nowMs - show.receivedAtMs);
  // `off` is a deliberate state (clean app close publishes it once, no heartbeats follow).
  if (show.status !== "off" && ageMs > staleAfterMs) return { state: "stale", ageMs };
  if (show.status !== "live") return { state: show.status, ageMs };
  if (show.program.has(pin)) return { state: "program", ageMs };
  if (show.preview.has(pin)) return { state: "preview", ageMs };
  if (show.known.has(pin)) return { state: "clear", ageMs };
  return { state: "not-found", ageMs };
}
