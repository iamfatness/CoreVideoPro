// Pure state machine for the panelist tally page (#1426). No DOM, no timers: the page
// (index.html) feeds it messages and clock ticks and paints what render() returns.
// Served as a static asset at /pageLogic.mjs; lib/pageLogic.mjs re-exports it for tests.

export const WATCHDOG_MS = 6000;

const TALLY = new Set(["program", "preview", "clear"]);
const SERVER_STATES = new Set(["program", "preview", "clear", "not-found", "stale", "off", "no-meeting", "no-core", "no-show"]);
const BACKOFF = [500, 1000, 2000, 4000, 5000];

// lastStateMs: last state message from the studio side (socket push or poll reply).
// lastLinkMs: last anything from the server, including the socket's "pong" auto-reply.
export function createPageState(pin = null) {
  return { pin, state: "offline", ageMs: 0, lastStateMs: null, lastLinkMs: null, nowMs: 0 };
}

function parse(msg) {
  if (typeof msg === "string") {
    if (msg === "pong") return "pong";
    try {
      msg = JSON.parse(msg);
    } catch {
      return null;
    }
  }
  if (!msg || typeof msg !== "object") return null;
  if (!SERVER_STATES.has(msg.state)) return null;
  const ageMs = Number.isFinite(msg.ageMs) && msg.ageMs >= 0 ? msg.ageMs : 0;
  return { state: msg.state, ageMs };
}

export function onMessage(s, msg, nowMs) {
  const m = parse(msg);
  if (m === null) return s; // garbage never refreshes the watchdog
  if (m === "pong") return { ...s, lastLinkMs: nowMs, nowMs };
  return { ...s, state: m.state, ageMs: m.ageMs, lastStateMs: nowMs, lastLinkMs: nowMs, nowMs };
}

export function onTick(s, nowMs) {
  const next = { ...s, nowMs };
  if (s.state === "offline") return next;
  if (s.lastLinkMs === null || nowMs - s.lastLinkMs >= WATCHDOG_MS) {
    return { ...next, state: "offline" };
  }
  // The link is alive (pongs) but the studio has gone quiet while showing a colour: the
  // Worker's alarm should have said "stale" at 5 s; never keep a colour on trust.
  if (TALLY.has(s.state) && (s.lastStateMs === null || nowMs - s.lastStateMs >= WATCHDOG_MS)) {
    return { ...next, state: "stale" };
  }
  return next;
}

// Page came back from background / sleep: whatever was showing may be old. Show no
// colour until a fresh state message arrives.
export function onResume(s) {
  return { ...s, state: "offline", lastStateMs: null };
}

export function reconnectDelayMs(attempt) {
  const i = Math.max(0, Math.min(BACKOFF.length - 1, Math.floor(attempt) || 0));
  return BACKOFF[i];
}

export function render(s) {
  const state = s.state;
  const colourClass = TALLY.has(state) ? state : "unknown";
  switch (state) {
    case "program":
      return { state, word: "ON AIR", line: "You are on Program", colourClass };
    case "preview":
      return { state, word: "GET READY", line: "You are on Preview", colourClass };
    case "clear":
      return { state, word: "OFF AIR", line: "You are not on Program or Preview", colourClass };
    case "not-found":
      return {
        state,
        word: "NOT FOUND",
        line: `No one in the meeting has ${s.pin} in their Zoom name. Add it to your name, or ask the producer.`,
        colourClass,
      };
    case "stale": {
      const since = s.lastStateMs === null ? 0 : Math.max(0, s.nowMs - s.lastStateMs);
      const n = Math.floor((s.ageMs + since) / 1000);
      return { state, word: "NO SIGNAL", line: `Lost touch with the studio ${n} s ago. Don't trust this screen.`, colourClass };
    }
    case "off":
      return { state, word: "TALLY OFF", line: "The studio has not turned tally on", colourClass };
    case "no-show":
      return { state, word: "WAITING", line: "The studio hasn't connected yet", colourClass };
    case "no-meeting":
    case "no-core":
      return { state, word: "WAITING", line: "The studio isn't in the meeting right now", colourClass };
    default:
      return { state: "offline", word: "NO SIGNAL", line: "This device lost its connection. Reconnecting…", colourClass: "unknown" };
  }
}
