import { DurableObject } from "cloudflare:workers";
import { bearer, constantTimeEquals, randomToken, secretMatchesHash, sha256Hex } from "./crypto";
import { isRole, METER_ROLES, roleMayInvoke, type Role } from "./roles";

// ---- Limits ---------------------------------------------------------------------------------

/** Largest frame a browser may send. Bigger frames close the socket with 1009. */
export const MAX_CLIENT_FRAME_BYTES = 256 * 1024;
/** Largest frame CVP may send (full state snapshots). Bigger frames are dropped and logged. */
export const MAX_CVP_FRAME_BYTES = 1024 * 1024;
/** Per-connection invoke token bucket: burst size and refill per second. */
export const INVOKE_BURST = 30;
export const INVOKE_REFILL_PER_SEC = 30;

const DEFAULT_INVITE_TTL_HOURS = 24 * 7;
const MAX_INVITE_TTL_HOURS = 24 * 90;
const MAX_NAME_LENGTH = 64;
const MAX_REQUEST_ID_LENGTH = 128;
const ACTION_RE = /^[A-Za-z][A-Za-z0-9_-]*(\.[A-Za-z0-9_-]+)*$/;
const MAX_ACTION_LENGTH = 96;

// Close codes (4000-4999 are application-defined).
export const CLOSE_REPLACED = 4000;
export const CLOSE_SECRET_ROTATED = 4001;
export const CLOSE_INVITE_REVOKED = 4003;
export const CLOSE_TOO_BIG = 1009;
export const CLOSE_UNSUPPORTED = 1003;

// ---- Types ----------------------------------------------------------------------------------

type ClientAttachment = {
  kind: "client";
  showId: string;
  connId: string;
  inviteId: string;
  name: string;
  role: Role;
  expiresAt: number;
  connectedAt: number;
};

type CvpAttachment = {
  kind: "cvp";
  showId: string;
  connId: string;
  connectedAt: number;
};

type Attachment = ClientAttachment | CvpAttachment;

type InviteRow = {
  id: string;
  role: string;
  name: string;
  created_at: number;
  expires_at: number;
  revoked_at: number | null;
};

type Bucket = { tokens: number; last: number };

// ---- Helpers --------------------------------------------------------------------------------

const encoder = new TextEncoder();

function frameBytes(message: string | ArrayBuffer): number {
  return typeof message === "string" ? encoder.encode(message).byteLength : message.byteLength;
}

/** Cheap upper/lower bounds first so 25 Hz meters do not pay for an encode every frame. */
function exceeds(message: string | ArrayBuffer, limit: number): boolean {
  if (typeof message !== "string") return message.byteLength > limit;
  if (message.length > limit) return true; // every UTF-16 unit is at least one UTF-8 byte
  if (message.length * 3 <= limit) return false; // every UTF-16 unit is at most three UTF-8 bytes
  return frameBytes(message) > limit;
}

function json(body: unknown, status = 200): Response {
  return new Response(JSON.stringify(body), {
    status,
    headers: { "content-type": "application/json; charset=utf-8", "cache-control": "no-store" },
  });
}

function log(event: string, fields: Record<string, unknown> = {}): void {
  // Structured logs. Callers never pass secrets, tokens or token hashes.
  console.log(JSON.stringify({ event, ...fields }));
}

function safeSend(ws: WebSocket, data: string): boolean {
  try {
    ws.send(data);
    return true;
  } catch {
    return false;
  }
}

function sanitizeName(value: unknown): string | null {
  if (typeof value !== "string") return null;
  // Strip control characters, collapse whitespace.
  const cleaned = value.replace(/[\u0000-\u001f\u007f]/g, "").replace(/\s+/g, " ").trim();
  if (cleaned.length === 0 || cleaned.length > MAX_NAME_LENGTH) return null;
  return cleaned;
}

function sendableCloseCode(code: number): boolean {
  return code >= 1000 && code <= 4999 && ![1004, 1005, 1006, 1015].includes(code);
}

// ---- Durable Object -------------------------------------------------------------------------

/**
 * One instance per show. Relays between the single CVP connection and the crew's browsers.
 * Uses the Hibernatable WebSockets API: per-socket identity lives in tags + attachments, durable
 * state (secret hash, invites, latest state frame) lives in SQLite. In-memory fields are caches.
 */
export class ShowRoom extends DurableObject<Env> {
  private latestState: string | null | undefined = undefined; // undefined = not loaded yet
  private buckets = new Map<string, Bucket>();

  constructor(ctx: DurableObjectState, env: Env) {
    super(ctx, env);
    ctx.storage.sql.exec(`
      CREATE TABLE IF NOT EXISTS meta (k TEXT PRIMARY KEY, v TEXT NOT NULL);
      CREATE TABLE IF NOT EXISTS invites (
        id TEXT PRIMARY KEY,
        token_hash TEXT NOT NULL UNIQUE,
        role TEXT NOT NULL,
        name TEXT NOT NULL,
        created_at INTEGER NOT NULL,
        expires_at INTEGER NOT NULL,
        revoked_at INTEGER
      );
    `);
    // Keepalive pings are answered without waking the object.
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair('{"type":"ping"}', '{"type":"pong"}'));
  }

  // ---- storage ----

  private getMeta(k: string): string | null {
    const row = this.ctx.storage.sql.exec<{ v: string }>("SELECT v FROM meta WHERE k = ?", k).toArray()[0];
    return row ? row.v : null;
  }

  private setMeta(k: string, v: string): void {
    this.ctx.storage.sql.exec("INSERT INTO meta (k, v) VALUES (?, ?) ON CONFLICT(k) DO UPDATE SET v = excluded.v", k, v);
  }

  private cachedState(): string | null {
    if (this.latestState === undefined) this.latestState = this.getMeta("latest_state");
    return this.latestState;
  }

  private async showSecretOk(presented: string | null): Promise<boolean> {
    const stored = this.getMeta("secret_hash");
    if (!stored || !presented) {
      // Burn a comparable amount of work so "not provisioned" and "wrong key" look alike.
      await sha256Hex(presented ?? "");
      return false;
    }
    return secretMatchesHash(presented, stored);
  }

  // ---- sockets ----

  private openCvp(exclude?: WebSocket): WebSocket | null {
    for (const ws of this.ctx.getWebSockets("cvp")) {
      if (ws !== exclude && ws.readyState === WebSocket.OPEN) return ws;
    }
    return null;
  }

  private clients(tag = "client"): WebSocket[] {
    return this.ctx.getWebSockets(tag).filter((ws) => ws.readyState === WebSocket.OPEN);
  }

  private broadcast(data: string, tag = "client"): void {
    for (const ws of this.clients(tag)) safeSend(ws, data);
  }

  private presence(): { id: string; name: string; role: Role; connId: string }[] {
    return this.clients().map((ws) => {
      const a = ws.deserializeAttachment() as ClientAttachment;
      return { id: a.inviteId, name: a.name, role: a.role, connId: a.connId };
    });
  }

  /** Tells CVP who is connected (additive; CVP may ignore it). */
  private pushPresence(): void {
    const cvp = this.openCvp();
    if (!cvp) return;
    safeSend(cvp, JSON.stringify({ type: "presence", clients: this.presence().map(({ id, name, role }) => ({ id, name, role })) }));
  }

  // ---- HTTP entry (from the Worker) ----

  async fetch(request: Request): Promise<Response> {
    const url = new URL(request.url);
    const showId = request.headers.get("x-cvp-show-id") ?? "";
    const route = request.headers.get("x-cvp-route") ?? "";
    const method = request.method.toUpperCase();

    try {
      if (route === "cvp") return await this.connectCvp(request, url, showId);
      if (route === "client") return await this.connectClient(request, url, showId);
      if (route === "provision" && method === "POST") return await this.provision(request, showId);
      if (route === "invites" && method === "POST") return await this.mintInvite(request, showId);
      if (route === "invites" && method === "GET") return await this.listInvites(request);
      if (route.startsWith("invites/") && method === "DELETE") return await this.revokeInvite(request, route.slice(8), showId);
      if (route === "health" && method === "GET") return await this.health(request, showId);
      return json({ error: "not-found" }, 404);
    } catch (err) {
      log("error", { showId, route, message: err instanceof Error ? err.message : String(err) });
      return json({ error: "internal" }, 500);
    }
  }

  private async provision(request: Request, showId: string): Promise<Response> {
    const admin = this.env.ADMIN_TOKEN;
    if (!admin) return json({ error: "admin-disabled" }, 503);
    const presented = bearer(request);
    if (!presented || !(await constantTimeEquals(presented, admin))) return json({ error: "unauthorized" }, 401);

    let rotate = false;
    if (request.headers.get("content-type")?.includes("application/json")) {
      const body = (await request.json().catch(() => ({}))) as { rotate?: unknown };
      rotate = body.rotate === true;
    }
    const existing = this.getMeta("secret_hash");
    if (existing && !rotate) return json({ error: "already-provisioned" }, 409);

    const showSecret = randomToken(32); // 256 bits
    this.setMeta("secret_hash", await sha256Hex(showSecret));
    if (existing) {
      for (const ws of this.ctx.getWebSockets("cvp")) {
        try {
          ws.close(CLOSE_SECRET_ROTATED, "show-secret-rotated");
        } catch {
          /* already closing */
        }
      }
    }
    log(existing ? "show-secret-rotated" : "show-provisioned", { showId });
    return json({ showId, showSecret }, 201);
  }

  private async mintInvite(request: Request, showId: string): Promise<Response> {
    if (!(await this.showSecretOk(bearer(request)))) return json({ error: "unauthorized" }, 401);
    const body = (await request.json().catch(() => null)) as { role?: unknown; name?: unknown; ttlHours?: unknown } | null;
    if (!body || !isRole(body.role)) return json({ error: "bad-role", allowed: ["td", "a1", "a2", "gfx", "producer"] }, 400);
    const name = sanitizeName(body.name);
    if (!name) return json({ error: "bad-name" }, 400);
    let ttlHours = DEFAULT_INVITE_TTL_HOURS;
    if (body.ttlHours !== undefined) {
      if (typeof body.ttlHours !== "number" || !Number.isFinite(body.ttlHours) || body.ttlHours <= 0 || body.ttlHours > MAX_INVITE_TTL_HOURS) {
        return json({ error: "bad-ttl", maxHours: MAX_INVITE_TTL_HOURS }, 400);
      }
      ttlHours = body.ttlHours;
    }

    const id = randomToken(9);
    const token = randomToken(24); // 192 bits
    const now = Date.now();
    const expiresAt = now + Math.round(ttlHours * 3600_000);
    this.ctx.storage.sql.exec(
      "INSERT INTO invites (id, token_hash, role, name, created_at, expires_at, revoked_at) VALUES (?, ?, ?, ?, ?, ?, NULL)",
      id,
      await sha256Hex(token),
      body.role,
      name,
      now,
      expiresAt,
    );
    log("invite-minted", { showId, inviteId: id, role: body.role });
    return json(
      {
        id,
        token,
        role: body.role,
        name,
        createdAt: now,
        expiresAt,
        clientPath: `/show/${encodeURIComponent(showId)}/client?invite=${token}`,
      },
      201,
    );
  }

  private async listInvites(request: Request): Promise<Response> {
    if (!(await this.showSecretOk(bearer(request)))) return json({ error: "unauthorized" }, 401);
    const rows = this.ctx.storage.sql
      .exec<InviteRow>("SELECT id, role, name, created_at, expires_at, revoked_at FROM invites ORDER BY created_at")
      .toArray();
    const invites = rows.map((r) => ({
      id: r.id,
      role: r.role,
      name: r.name,
      createdAt: r.created_at,
      expiresAt: r.expires_at,
      revokedAt: r.revoked_at,
      connected: this.clients(`invite:${r.id}`).length,
    }));
    return json({ invites });
  }

  private async revokeInvite(request: Request, inviteId: string, showId: string): Promise<Response> {
    if (!(await this.showSecretOk(bearer(request)))) return json({ error: "unauthorized" }, 401);
    const row = this.ctx.storage.sql.exec<{ id: string }>("SELECT id FROM invites WHERE id = ?", inviteId).toArray()[0];
    if (!row) return json({ error: "not-found" }, 404);
    this.ctx.storage.sql.exec("UPDATE invites SET revoked_at = COALESCE(revoked_at, ?) WHERE id = ?", Date.now(), inviteId);
    let closed = 0;
    for (const ws of this.ctx.getWebSockets(`invite:${inviteId}`)) {
      try {
        ws.close(CLOSE_INVITE_REVOKED, "invite-revoked");
        closed++;
      } catch {
        /* already closing */
      }
    }
    log("invite-revoked", { showId, inviteId, closedSockets: closed });
    return json({ id: inviteId, revoked: true, closedSockets: closed });
  }

  private async health(request: Request, showId: string): Promise<Response> {
    const provisioned = this.getMeta("secret_hash") !== null;
    const base = { ok: true, showId, provisioned, cvp: this.openCvp() ? "up" : "down" };
    if (!(await this.showSecretOk(bearer(request)))) return json(base);
    const byRole: Record<string, number> = {};
    for (const c of this.presence()) byRole[c.role] = (byRole[c.role] ?? 0) + 1;
    let stateSeq: number | null = null;
    const state = this.cachedState();
    if (state) {
      try {
        const seq = (JSON.parse(state) as { seq?: unknown }).seq;
        stateSeq = typeof seq === "number" ? seq : null;
      } catch {
        /* ignore */
      }
    }
    return json({ ...base, clients: byRole, stateSeq });
  }

  private async connectCvp(request: Request, url: URL, showId: string): Promise<Response> {
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") return json({ error: "expected-websocket" }, 426);
    const key = url.searchParams.get("key") ?? bearer(request);
    if (!(await this.showSecretOk(key))) {
      log("cvp-auth-failed", { showId });
      return json({ error: "unauthorized" }, 401);
    }

    const pair = new WebSocketPair();
    const [client, server] = Object.values(pair) as [WebSocket, WebSocket];
    const connId = randomToken(9);
    const previous = this.ctx.getWebSockets("cvp");
    this.ctx.acceptWebSocket(server, ["cvp", `conn:${connId}`]);
    server.serializeAttachment({ kind: "cvp", showId, connId, connectedAt: Date.now() } satisfies CvpAttachment);

    // One CVP per show: the newest connection wins; the old one is told why.
    for (const old of previous) {
      try {
        old.close(CLOSE_REPLACED, "replaced-by-new-cvp-connection");
      } catch {
        /* already closing */
      }
    }
    log(previous.length > 0 ? "cvp-replaced" : "cvp-connected", { showId, connId, replaced: previous.length });

    this.broadcast(JSON.stringify({ type: "link", cvp: "up" }));
    safeSend(
      server,
      JSON.stringify({ type: "presence", clients: this.presence().map(({ id, name, role }) => ({ id, name, role })) }),
    );
    return new Response(null, { status: 101, webSocket: client });
  }

  private async connectClient(request: Request, url: URL, showId: string): Promise<Response> {
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") return json({ error: "expected-websocket" }, 426);
    const token = url.searchParams.get("invite");
    const invite = token
      ? this.ctx.storage.sql
          .exec<InviteRow>(
            "SELECT id, role, name, created_at, expires_at, revoked_at FROM invites WHERE token_hash = ?",
            await sha256Hex(token),
          )
          .toArray()[0]
      : undefined;
    const now = Date.now();
    if (!invite || invite.revoked_at !== null || invite.expires_at <= now || !isRole(invite.role)) {
      log("client-auth-failed", { showId });
      return json({ error: "unauthorized" }, 401);
    }

    const pair = new WebSocketPair();
    const [client, server] = Object.values(pair) as [WebSocket, WebSocket];
    const connId = randomToken(9);
    const att: ClientAttachment = {
      kind: "client",
      showId,
      connId,
      inviteId: invite.id,
      name: invite.name,
      role: invite.role,
      expiresAt: invite.expires_at,
      connectedAt: now,
    };
    this.ctx.acceptWebSocket(server, ["client", `conn:${connId}`, `role:${invite.role}`, `invite:${invite.id}`]);
    server.serializeAttachment(att);

    const cvpUp = this.openCvp() !== null;
    safeSend(server, JSON.stringify({ type: "hello", client: { id: invite.id, name: invite.name, role: invite.role }, cvp: cvpUp ? "up" : "down" }));
    const state = this.cachedState();
    if (state) safeSend(server, state);
    safeSend(server, JSON.stringify({ type: "link", cvp: cvpUp ? "up" : "down" }));
    log("client-connected", { showId, connId, inviteId: invite.id, role: invite.role });
    this.pushPresence();
    return new Response(null, { status: 101, webSocket: client });
  }

  // ---- Hibernatable WebSocket handlers ----

  async webSocketMessage(ws: WebSocket, message: string | ArrayBuffer): Promise<void> {
    const att = ws.deserializeAttachment() as Attachment | null;
    if (!att) return;
    if (att.kind === "cvp") this.onCvpMessage(ws, att, message);
    else this.onClientMessage(ws, att, message);
  }

  private onClientMessage(ws: WebSocket, att: ClientAttachment, message: string | ArrayBuffer): void {
    if (exceeds(message, MAX_CLIENT_FRAME_BYTES)) {
      log("client-frame-too-large", { showId: att.showId, connId: att.connId, bytes: frameBytes(message) });
      ws.close(CLOSE_TOO_BIG, "frame-too-large");
      return;
    }
    if (typeof message !== "string") {
      ws.close(CLOSE_UNSUPPORTED, "text-frames-only");
      return;
    }
    if (Date.now() >= att.expiresAt) {
      ws.close(CLOSE_INVITE_REVOKED, "invite-expired");
      return;
    }

    let msg: { type?: unknown; requestId?: unknown; action?: unknown; args?: unknown };
    try {
      msg = JSON.parse(message);
    } catch {
      safeSend(ws, JSON.stringify({ type: "error", error: "bad-json" }));
      return;
    }
    if (!msg || typeof msg !== "object" || msg.type !== "invoke") {
      safeSend(ws, JSON.stringify({ type: "error", error: "unknown-type" }));
      return;
    }

    const requestId = msg.requestId;
    const fail = (error: string) =>
      safeSend(ws, JSON.stringify({ type: "result", requestId: typeof requestId === "string" ? requestId : null, ok: false, error }));

    if (typeof requestId !== "string" || requestId.length === 0 || requestId.length > MAX_REQUEST_ID_LENGTH) return void fail("bad-request");
    const action = msg.action;
    if (typeof action !== "string" || action.length > MAX_ACTION_LENGTH || !ACTION_RE.test(action)) return void fail("bad-request");
    const args = msg.args === undefined ? [] : msg.args;
    if (!Array.isArray(args)) return void fail("bad-request");

    if (!this.takeToken(att.connId)) return void fail("rate-limited");
    if (!roleMayInvoke(att.role, action)) {
      log("invoke-forbidden", { showId: att.showId, connId: att.connId, role: att.role, action });
      return void fail("forbidden");
    }
    const cvp = this.openCvp();
    if (!cvp) return void fail("cvp-offline"); // never queued, never replayed

    // The connection id is folded into the requestId CVP sees, so results route back without any
    // in-memory map (survives hibernation) and two browsers may reuse the same requestId.
    const forwarded = {
      type: "invoke",
      requestId: `${att.connId}.${requestId}`,
      action,
      args,
      client: { id: att.inviteId, name: att.name, role: att.role },
    };
    if (!safeSend(cvp, JSON.stringify(forwarded))) fail("cvp-offline");
  }

  private onCvpMessage(ws: WebSocket, att: CvpAttachment, message: string | ArrayBuffer): void {
    if (typeof message !== "string") return;
    if (exceeds(message, MAX_CVP_FRAME_BYTES)) {
      log("cvp-frame-too-large", { showId: att.showId, bytes: frameBytes(message) });
      return;
    }
    // Ignore a replaced CVP that is still draining.
    if (this.openCvp() !== ws) return;

    let msg: { type?: unknown; requestId?: unknown; seq?: unknown };
    try {
      msg = JSON.parse(message);
    } catch {
      log("cvp-bad-json", { showId: att.showId });
      return;
    }
    if (!msg || typeof msg !== "object") return;

    switch (msg.type) {
      case "result": {
        const rid = msg.requestId;
        if (typeof rid !== "string") return;
        const dot = rid.indexOf(".");
        if (dot <= 0) return;
        const connId = rid.slice(0, dot);
        const target = this.clients(`conn:${connId}`)[0];
        if (!target) return; // requester left; drop
        safeSend(target, JSON.stringify({ ...msg, requestId: rid.slice(dot + 1) }));
        return;
      }
      case "state": {
        if (typeof msg.seq !== "number") return;
        this.latestState = message;
        this.setMeta("latest_state", message); // persisted so a woken/restarted object can still greet browsers
        this.broadcast(message);
        return;
      }
      case "meters": {
        for (const role of METER_ROLES) this.broadcast(message, `role:${role}`);
        return;
      }
      default:
        return;
    }
  }

  private takeToken(connId: string): boolean {
    const now = Date.now();
    let b = this.buckets.get(connId);
    if (!b) {
      b = { tokens: INVOKE_BURST, last: now };
      this.buckets.set(connId, b);
    }
    b.tokens = Math.min(INVOKE_BURST, b.tokens + ((now - b.last) / 1000) * INVOKE_REFILL_PER_SEC);
    b.last = now;
    if (b.tokens < 1) return false;
    b.tokens -= 1;
    return true;
  }

  async webSocketClose(ws: WebSocket, code: number, reason: string, _wasClean: boolean): Promise<void> {
    try {
      if (sendableCloseCode(code)) ws.close(code, reason);
      else ws.close();
    } catch {
      /* already closed */
    }
    this.onSocketGone(ws);
  }

  async webSocketError(ws: WebSocket, _error: unknown): Promise<void> {
    this.onSocketGone(ws);
  }

  private onSocketGone(ws: WebSocket): void {
    const att = ws.deserializeAttachment() as Attachment | null;
    if (!att) return;
    if (att.kind === "cvp") {
      if (this.openCvp(ws)) return; // replaced: the link never went down
      log("cvp-disconnected", { showId: att.showId, connId: att.connId });
      this.broadcast(JSON.stringify({ type: "link", cvp: "down" }));
    } else {
      this.buckets.delete(att.connId);
      log("client-disconnected", { showId: att.showId, connId: att.connId, role: att.role });
      this.pushPresence();
    }
  }
}
