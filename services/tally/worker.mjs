// Panelist tally Worker for tally.iamfatness.us (#1426).
// Spec: docs/superpowers/specs/2026-12-12-tally-page-design.md §5.6 (wire contract) and §5.7.
//
// Routes:
//   GET  /                         short help page
//   GET  /<show>, /<show>/<pin>    the full-screen page (public/index.html)
//   POST /<show>/api/publish       the app's full state (Bearer key from the PUBLISH_KEYS secret)
//   GET  /<show>/api/watch?pin=    WebSocket: {"state","ageMs"} for that PIN only
//   GET  /<show>/api/state?pin=    {"state","ageMs"} for that PIN only (polling fallback)
// Internal, binding only (TallyInternal, CoreVideo Connect #1544; never on the public handler):
//   GET  /<show>/watch-all         WebSocket: the show's full program/preview/known PIN lists
//   GET  /<show>/snapshot          the same message as JSON
// Only integer PINs and their states ever reach this Worker: no names, no Zoom ids.
// Module exports are only the default handler, the DO class and the named WorkerEntrypoint
// TallyInternal: workerd rejects any other export (a constant, a helper function).

import { WorkerEntrypoint } from "cloudflare:workers";
import {
  INTERNAL_TAG,
  MAX_INTERNAL_SOCKETS_PER_SHOW,
  SHOW_NAME_RE,
  internalMessage,
  routeInternal,
} from "./lib/internal.mjs";
import { acceptPublish, stateForPin, validatePublish } from "./lib/tallyState.mjs";

const MAX_PUBLISH_BYTES = 16 * 1024;
const STALE_AFTER_MS = 5000;
const MAX_SOCKETS_PER_SHOW = 200; // page sockets per show; over it the upgrade is refused with 429 (the page falls back to polling)

const SHOW_RE = SHOW_NAME_RE;
const PIN_RE = /^\d{1,8}$/;
// Static files the page needs. Everything else with a dot in it is a 404.
const ASSET_PATHS = new Set(["/pageLogic.mjs", "/manifest.webmanifest"]);
const STORAGE_KEY = "show";

const HELP_HTML = `<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>CoreVideo tally</title>
<style>body{font:16px/1.5 system-ui,sans-serif;margin:0 auto;max-width:36rem;padding:2rem 1rem;background:#111;color:#eee}code{color:#FFC20A}</style>
</head><body><h1>CoreVideo panelist tally</h1>
<p>Your producer sends you a link like <code>https://tally.iamfatness.us/&lt;show&gt;/</code>.
Open it, type your panelist number once, and keep the page open. The whole screen turns
red when you are on air, yellow when you are next, and green when you are off air.</p>
</body></html>`;

function json(value, status = 200, headers = {}) {
  return new Response(JSON.stringify(value), {
    status,
    headers: { "content-type": "application/json; charset=utf-8", "cache-control": "no-store", ...headers },
  });
}

const notFound = () => json({ error: "not found" }, 404);

function parseKeys(raw) {
  if (typeof raw !== "string") return [];
  return raw
    .split(",")
    .map((k) => k.trim())
    .filter((k) => k.length > 0);
}

async function sha256(text) {
  return new Uint8Array(await crypto.subtle.digest("SHA-256", new TextEncoder().encode(text)));
}

// Constant-time compare: both sides are hashed to 32 bytes first, so neither the length
// nor the position of the first differing byte leaks through timing.
async function keyMatches(presented, keys) {
  const a = await sha256(presented);
  let any = 0;
  for (const key of keys) {
    const b = await sha256(key);
    let diff = 0;
    for (let i = 0; i < a.length; i++) diff |= a[i] ^ b[i];
    any |= diff === 0 ? 1 : 0;
  }
  return any === 1;
}

// Reads at most `cap` bytes; returns null when the body is larger.
async function readCapped(request, cap) {
  const declared = Number(request.headers.get("content-length"));
  if (Number.isFinite(declared) && declared > cap) return null;
  if (!request.body) return "";
  const reader = request.body.getReader();
  const chunks = [];
  let total = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    total += value.byteLength;
    if (total > cap) {
      try {
        await reader.cancel();
      } catch {
        /* already closed */
      }
      return null;
    }
    chunks.push(value);
  }
  const all = new Uint8Array(total);
  let at = 0;
  for (const c of chunks) {
    all.set(c, at);
    at += c.byteLength;
  }
  return new TextDecoder().decode(all);
}

// Abuse limit per client IP on /api/state and /api/watch. A limiter outage lets the
// request through: tally must not go dark because the limiter did.
async function rateLimited(request, env) {
  if (!env.RATE_LIMITER) return false;
  try {
    const ip = request.headers.get("cf-connecting-ip") ?? "unknown";
    return !(await env.RATE_LIMITER.limit({ key: ip })).success;
  } catch {
    return false;
  }
}

function stubFor(env, show) {
  return env.SHOWS.get(env.SHOWS.idFromName(show));
}

function servePage(request, env) {
  const url = new URL(request.url);
  url.pathname = "/index.html";
  url.search = "";
  return env.ASSETS.fetch(new Request(url, { method: "GET", headers: request.headers }));
}

async function handlePublish(request, env, show) {
  const keys = parseKeys(env.PUBLISH_KEYS);
  if (keys.length === 0) return json({ error: "not configured" }, 500);
  const auth = request.headers.get("authorization") ?? "";
  const m = /^Bearer\s+(.+)$/i.exec(auth);
  if (!m || !(await keyMatches(m[1].trim(), keys))) {
    return json({ error: "unauthorized" }, 401, { "www-authenticate": "Bearer" });
  }
  const text = await readCapped(request, MAX_PUBLISH_BYTES);
  if (text === null) return json({ error: "body larger than 16 KB" }, 413);
  let body;
  try {
    body = JSON.parse(text);
  } catch {
    return json({ error: "body is not JSON" }, 400);
  }
  const v = validatePublish(body);
  if (!v.ok) return json({ error: v.error }, v.status);
  return stubFor(env, show).fetch(
    new Request("https://tally-show/publish", {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify(v.value),
    }),
  );
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    const path = url.pathname;

    if (path === "/") {
      if (request.method !== "GET" && request.method !== "HEAD") return json({ error: "method not allowed" }, 405);
      return new Response(HELP_HTML, { headers: { "content-type": "text/html; charset=utf-8" } });
    }
    if (ASSET_PATHS.has(path)) return env.ASSETS.fetch(request);

    const parts = path.split("/").slice(1);
    if (parts.at(-1) === "" && parts.length > 1) parts.pop(); // "/show/" is "/show"
    const show = parts[0];
    if (!SHOW_RE.test(show)) return notFound();

    // Page: /<show> or /<show>/<pin>
    if (parts.length === 1 || (parts.length === 2 && parts[1] !== "api")) {
      if (parts.length === 2 && !PIN_RE.test(parts[1])) return notFound();
      if (request.method !== "GET" && request.method !== "HEAD") return json({ error: "method not allowed" }, 405);
      return servePage(request, env);
    }
    if (parts.length !== 3 || parts[1] !== "api") return notFound();

    const action = parts[2];
    if (action === "publish") {
      if (request.method !== "POST") return json({ error: "method not allowed" }, 405, { allow: "POST" });
      return handlePublish(request, env, show);
    }
    if (action !== "state" && action !== "watch") return notFound();
    if (request.method !== "GET") return json({ error: "method not allowed" }, 405, { allow: "GET" });
    const pin = url.searchParams.get("pin") ?? "";
    if (!PIN_RE.test(pin)) return json({ error: "pin must be 1-8 digits" }, 400);
    if (await rateLimited(request, env)) return json({ error: "too many requests" }, 429, { "retry-after": "60" });

    const target = `https://tally-show/${action}?pin=${pin}`;
    // new Request(target, request) keeps the WebSocket upgrade headers.
    return stubFor(env, show).fetch(action === "watch" ? new Request(target, request) : new Request(target));
  },
};

// ---- Internal entrypoint: reachable only through a service binding --------------------------
//
// A named entrypoint is never bound to a route or custom domain: only a Worker in the same account
// with `"services": [{ "binding": …, "service": "corevideo-tally", "entrypoint": "TallyInternal" }]`
// can call it (CoreVideo Connect). The public default handler above never serves these paths.
export class TallyInternal extends WorkerEntrypoint {
  async fetch(request) {
    const r = routeInternal(request);
    if (r instanceof Response) return r;
    const target = `https://tally-show/${r.action}`;
    // new Request(target, request) keeps the WebSocket upgrade headers.
    return stubFor(this.env, r.show).fetch(r.action === "watch-all" ? new Request(target, request) : new Request(target));
  }
}

// ---- Durable Object: one per show ---------------------------------------------------------

function toStored(show) {
  return {
    session: show.session,
    seq: show.seq,
    status: show.status,
    program: [...show.program],
    preview: [...show.preview],
    known: [...show.known],
    receivedAtMs: show.receivedAtMs,
    superseded: [...show.superseded],
  };
}

function fromStored(s) {
  return {
    session: s.session,
    seq: s.seq,
    status: s.status,
    program: new Set(s.program),
    preview: new Set(s.preview),
    known: new Set(s.known),
    receivedAtMs: s.receivedAtMs,
    superseded: Array.isArray(s.superseded) ? s.superseded : [],
  };
}

// What counts as a change for storage: everything a viewer could see, plus who owns the
// show (a takeover is a change). seq and receivedAtMs move on every heartbeat and are not.
function contentKey(show) {
  if (!show) return "";
  const sorted = (set) => [...set].sort((a, b) => a - b);
  return JSON.stringify([
    show.session,
    show.status,
    sorted(show.program),
    sorted(show.preview),
    sorted(show.known),
    show.superseded,
  ]);
}

export class TallyShow {
  constructor(ctx, env) {
    this.ctx = ctx;
    this.env = env;
    this.show = undefined; // undefined = not loaded yet; null = nothing ever published
    this.storedKey = "";
    this.loading = null;
    // Page pings are answered by the runtime without waking the object.
    if (typeof WebSocketRequestResponsePair === "function" && typeof ctx.setWebSocketAutoResponse === "function") {
      ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
    }
  }

  async load() {
    if (this.show !== undefined) return this.show;
    this.loading ??= (async () => {
      const stored = await this.ctx.storage.get(STORAGE_KEY);
      this.show = stored ? fromStored(stored) : null;
      this.storedKey = contentKey(this.show);
    })();
    try {
      await this.loading;
    } catch (e) {
      this.loading = null; // a failed read is retried by the next request, never cached
      throw e;
    }
    return this.show;
  }

  async fetch(request) {
    const url = new URL(request.url);
    await this.load();
    switch (url.pathname) {
      case "/publish":
        return this.publish(request);
      case "/state":
        return json(this.stateFor(Number(url.searchParams.get("pin"))));
      case "/watch":
        return this.watch(request, Number(url.searchParams.get("pin")));
      case "/watch-all":
        return this.watchAll(request);
      case "/snapshot":
        return json(internalMessage(this.show, Date.now(), STALE_AFTER_MS));
      default:
        return notFound();
    }
  }

  stateFor(pin, nowMs = Date.now()) {
    return stateForPin(this.show, pin, nowMs, STALE_AFTER_MS);
  }

  async publish(request) {
    let body;
    try {
      body = await request.json();
    } catch {
      return json({ error: "body is not JSON" }, 400);
    }
    const v = validatePublish(body);
    if (!v.ok) return json({ error: v.error }, v.status);
    const nowMs = Date.now();
    const r = acceptPublish(this.show, v.value, nowMs);
    if (r.status === 409) return json({ error: "superseded" }, 409);
    if (!r.accept) return json({ viewers: this.pageSocketCount() });

    const key = contentKey(r.next);
    if (key !== this.storedKey) {
      await this.ctx.storage.put(STORAGE_KEY, toStored(r.next)); // persist first, then cache
      this.storedKey = key;
    }
    this.show = r.next;
    if (r.next.status !== "off") await this.ctx.storage.setAlarm(nowMs + STALE_AFTER_MS);
    this.broadcast(nowMs);
    return json({ viewers: this.pageSocketCount() });
  }

  // Page sockets and internal sockets have separate caps: internal ones carry the INTERNAL_TAG.
  pageSocketCount() {
    return this.ctx.getWebSockets().length - this.ctx.getWebSockets(INTERNAL_TAG).length;
  }

  watch(request, pin) {
    if ((request.headers.get("upgrade") ?? "").toLowerCase() !== "websocket") {
      return json({ error: "expected a WebSocket upgrade" }, 426);
    }
    if (this.pageSocketCount() >= MAX_SOCKETS_PER_SHOW) {
      return json({ error: "too many viewers for this show" }, 429, { "retry-after": "30" });
    }
    const pair = new WebSocketPair();
    const client = pair[0];
    const server = pair[1];
    this.ctx.acceptWebSocket(server);
    server.serializeAttachment({ pin });
    this.sendState(server, Date.now());
    return new Response(null, { status: 101, webSocket: client });
  }

  // Internal (binding-only) socket: the show's full lists, sent on connect, on every publish
  // (change or heartbeat) and on the stale alarm. Its own cap of 16, separate from the pages'.
  watchAll(request) {
    if ((request.headers.get("upgrade") ?? "").toLowerCase() !== "websocket") {
      return json({ error: "expected a WebSocket upgrade" }, 426);
    }
    if (this.ctx.getWebSockets(INTERNAL_TAG).length >= MAX_INTERNAL_SOCKETS_PER_SHOW) {
      return json({ error: "too many internal sockets for this show" }, 429, { "retry-after": "30" });
    }
    const pair = new WebSocketPair();
    const client = pair[0];
    const server = pair[1];
    this.ctx.acceptWebSocket(server, [INTERNAL_TAG]);
    server.serializeAttachment({ internal: true });
    this.sendState(server, Date.now());
    return new Response(null, { status: 101, webSocket: client });
  }

  sendState(ws, nowMs) {
    try {
      const attachment = ws.deserializeAttachment();
      if (attachment?.internal === true) {
        ws.send(JSON.stringify(internalMessage(this.show, nowMs, STALE_AFTER_MS)));
        return;
      }
      const pin = attachment?.pin;
      if (!Number.isInteger(pin)) return;
      ws.send(JSON.stringify(this.stateFor(pin, nowMs)));
    } catch {
      /* socket closing; the runtime cleans it up */
    }
  }

  broadcast(nowMs) {
    for (const ws of this.ctx.getWebSockets()) this.sendState(ws, nowMs);
  }

  async alarm() {
    await this.load();
    const show = this.show;
    if (!show || show.status === "off") return;
    const nowMs = Date.now();
    const dueAt = show.receivedAtMs + STALE_AFTER_MS;
    if (nowMs <= dueAt) {
      // Fired on or before the boundary (stale means strictly older than 5 s): check again.
      await this.ctx.storage.setAlarm(dueAt + 1);
      return;
    }
    this.broadcast(nowMs);
  }

  // The page asks for its state again after it resumes from the background.
  async webSocketMessage(ws, message) {
    if (message === "state") {
      await this.load();
      this.sendState(ws, Date.now());
    }
  }

  async webSocketClose(ws, code, reason) {
    try {
      ws.close(code === 1005 || code === 1006 ? 1000 : code, reason);
    } catch {
      /* already closed */
    }
  }

  async webSocketError(ws) {
    try {
      ws.close(1011, "error");
    } catch {
      /* already closed */
    }
  }
}
