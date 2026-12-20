import { DurableObject } from "cloudflare:workers";
import { bearer, constantTimeEquals, randomToken, secretMatchesHash, sha256Hex } from "./crypto";
import { DIRECTORY_NAME } from "./directory";
import { json, log } from "./http";
import { auditKind, isRole, METER_ROLES, roleMayInvoke, type Role } from "./roles";
import { cleanName, inviteTtlHours } from "./validate";

// ---- Limits ---------------------------------------------------------------------------------

/** Largest frame a browser may send. Bigger frames close the socket with 1009. */
export const MAX_CLIENT_FRAME_BYTES = 256 * 1024;
/** Largest frame CVP may send (full state snapshots). Bigger frames are dropped and logged. */
export const MAX_CVP_FRAME_BYTES = 1024 * 1024;
/** Per-connection invoke token bucket: burst size and refill per second. */
export const INVOKE_BURST = 30;
export const INVOKE_REFILL_PER_SEC = 30;

/**
 * How often live browser sockets are re-checked: invites (expiry, revocation) and signed-in
 * sessions (expiry, deleted, suspended, role or show list changed). Each check also refreshes the
 * session's last-seen: a connected page is active. An expiry sooner than this is checked on time.
 */
export const SOCKET_CHECK_MS = 5 * 60_000;
/** ADMIN_TOKEN shorter than this makes the provision endpoint refuse to run. */
export const MIN_ADMIN_TOKEN_LENGTH = 32;
/** A signed-in socket's role or show list no longer matches its account: reconnect (not fatal). */
export const CLOSE_ACCESS_CHANGED = 4005;
const MAX_REQUEST_ID_LENGTH = 128;
const ACTION_RE = /^[A-Za-z][A-Za-z0-9_-]*(\.[A-Za-z0-9_-]+)*$/;
const MAX_ACTION_LENGTH = 96;

// Close codes (4000-4999 are application-defined).
export const CLOSE_REPLACED = 4000;
export const CLOSE_SECRET_ROTATED = 4001;
export const CLOSE_INVITE_REVOKED = 4003;
/** An admin kicked this connection (fatal for the remote pages: no auto-reconnect). */
export const CLOSE_KICKED = 4403;
/** A signed-in session's absolute expiry passed (fatal: sign in again). */
export const CLOSE_SESSION_EXPIRED = 4401;
export const CLOSE_TOO_BIG = 1009;
export const CLOSE_UNSUPPORTED = 1003;

// ---- Types ----------------------------------------------------------------------------------

type ClientAttachment = {
  kind: "client";
  showId: string;
  connId: string;
  /** client.id CVP sees: the account id for signed-in users, else the invite id. */
  clientId: string;
  via: "account" | "invite";
  /** Signed-in sockets: prefix of the session's keyed hash, used to re-check the session. */
  sessionTag?: string;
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

/**
 * Identity of a signed-in browser, resolved by the Worker from the session cookie and passed in
 * IDENTITY_HEADER. The Worker deletes any client-supplied x-cvp-* header before setting it, and the
 * ShowRoom is reachable only through the Worker, so a browser cannot forge it.
 */
export const IDENTITY_HEADER = "x-cvp-identity";
export type SessionIdentity = { accountId: string; name: string; role: Role; expiresAt: number; sessionTag: string };

/** Repeats of one action from one connection within this window make one audit row (joystick drags). */
const AUDIT_COALESCE_MS = 2000;

export type ConnectedClient = { connId: string; id: string; name: string; role: Role; via: "account" | "invite"; connectedAt: number };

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

function safeSend(ws: WebSocket, data: string): boolean {
  try {
    ws.send(data);
    return true;
  } catch {
    return false;
  }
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
  private lastAudit = new Map<string, number>();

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
      return { id: a.clientId, name: a.name, role: a.role, connId: a.connId };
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
      // Minting and revoking go through the Worker and the Directory (one invite store).
      if (route === "invites" && method === "GET") return await this.listInvites(request);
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
    if (admin.length < MIN_ADMIN_TOKEN_LENGTH) {
      // Loud, not silent: a weak token must never guard show secrets.
      console.error(JSON.stringify({ event: "admin-token-too-short", minLength: MIN_ADMIN_TOKEN_LENGTH }));
      return json({ error: "admin-token-misconfigured" }, 503);
    }
    const presented = bearer(request);
    if (!presented || !(await constantTimeEquals(presented, admin))) return json({ error: "unauthorized" }, 401);

    let rotate = false;
    if (request.headers.get("content-type")?.includes("application/json")) {
      const body = (await request.json().catch(() => ({}))) as { rotate?: unknown };
      rotate = body.rotate === true;
    }
    const showSecret = await this.provisionSecret(rotate, showId);
    if (showSecret === null) return json({ error: "already-provisioned" }, 409);
    return json({ showId, showSecret }, 201);
  }

  // ---- RPC (called by the Worker / Directory only; never reachable from a browser) ----

  /**
   * Creates the show secret, or replaces it when rotate is true (closing CVP with 4001).
   * Returns the new secret once, or null when the show exists and rotate is false.
   */
  async provisionSecret(rotate: boolean, showId = this.showIdFromName()): Promise<string | null> {
    const existing = this.getMeta("secret_hash");
    if (existing && !rotate) return null;
    const showSecret = randomToken(32); // 256 bits
    this.setMeta("secret_hash", await sha256Hex(showSecret));
    if (showId) this.setMeta("show_id", showId);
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
    return showSecret;
  }

  private showIdFromName(): string {
    return this.ctx.id.name ?? this.getMeta("show_id") ?? "";
  }

  /** Checks a presented show secret (constant time). The Worker uses it for the legacy invite API. */
  async verifySecret(presented: string | null): Promise<boolean> {
    return this.showSecretOk(presented);
  }

  /** Tells the Directory whether CVP is connected, so the landing page never has to wake this object. */
  private pushLink(up: boolean, showId: string): void {
    if (!showId) return;
    this.ctx.waitUntil(
      this.env.DIRECTORY.getByName(DIRECTORY_NAME)
        .setLink(showId, up)
        .catch((err: unknown) => log("link-push-failed", { showId, message: err instanceof Error ? err.message : String(err) })),
    );
  }

  /** CVP link and who is connected now. */
  status(): { provisioned: boolean; cvp: "up" | "down"; clients: ConnectedClient[] } {
    const clients = this.clients().map((ws) => {
      const a = ws.deserializeAttachment() as ClientAttachment;
      return { connId: a.connId, id: a.clientId, name: a.name, role: a.role, via: a.via, connectedAt: a.connectedAt };
    });
    return { provisioned: this.getMeta("secret_hash") !== null, cvp: this.openCvp() ? "up" : "down", clients };
  }

  /** Closes every browser socket carrying `tag` (acct:<id>, sess:<tag>, invite:<id>, conn:<id>). */
  closeTagged(tag: string, code: number, reason: string): number {
    let closed = 0;
    for (const ws of this.ctx.getWebSockets(tag)) {
      const a = ws.deserializeAttachment() as Attachment | null;
      if (!a || a.kind !== "client") continue;
      try {
        ws.close(code, reason);
        closed++;
      } catch {
        /* already closing */
      }
    }
    if (closed > 0) log("sockets-closed", { showId: this.showIdFromName(), tagKind: tag.split(":")[0], code, closed });
    return closed;
  }

  /** Admin kick of one connection. Returns who it was, or null if not connected. */
  kick(connId: string): { name: string; role: Role } | null {
    const ws = this.clients(`conn:${connId}`)[0];
    if (!ws) return null;
    const a = ws.deserializeAttachment() as ClientAttachment;
    this.closeTagged(`conn:${connId}`, CLOSE_KICKED, "kicked-by-admin");
    return { name: a.name, role: a.role };
  }

  /** Mints an invite token (stored hashed here). Called only by the Directory, which indexes it. */
  async mintInviteFor(
    role: Role,
    name: unknown,
    ttlHours?: unknown,
  ): Promise<{ ok: true; id: string; token: string; name: string; createdAt: number; expiresAt: number } | { ok: false; error: string }> {
    if (!isRole(role)) return { ok: false, error: "bad-role" };
    const clean = cleanName(name);
    if (!clean) return { ok: false, error: "bad-name" };
    const ttl = inviteTtlHours(ttlHours);
    if (ttl === null) return { ok: false, error: "bad-ttl" };
    const id = randomToken(9);
    const token = randomToken(24); // 192 bits
    const now = Date.now();
    const expiresAt = now + Math.round(ttl * 3600_000);
    this.ctx.storage.sql.exec(
      "INSERT INTO invites (id, token_hash, role, name, created_at, expires_at, revoked_at) VALUES (?, ?, ?, ?, ?, ?, NULL)",
      id,
      await sha256Hex(token),
      role,
      clean,
      now,
      expiresAt,
    );
    log("invite-minted", { showId: this.showIdFromName(), inviteId: id, role });
    return { ok: true, id, token, name: clean, createdAt: now, expiresAt };
  }

  /** Revokes an invite and closes its sockets. Returns the closed count, or null if unknown. */
  revokeInviteById(inviteId: string): number | null {
    const row = this.ctx.storage.sql.exec<{ id: string }>("SELECT id FROM invites WHERE id = ?", inviteId).toArray()[0];
    if (!row) return null;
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
    log("invite-revoked", { showId: this.showIdFromName(), inviteId, closedSockets: closed });
    return closed;
  }

  /** Every invite stored here (never tokens or hashes), for the Directory's one-time backfill. */
  exportInvites(): { id: string; role: string; name: string; createdAt: number; expiresAt: number; revokedAt: number | null }[] {
    return this.ctx.storage.sql
      .exec<InviteRow>("SELECT id, role, name, created_at, expires_at, revoked_at FROM invites")
      .toArray()
      .map((r) => ({ id: r.id, role: r.role, name: r.name, createdAt: r.created_at, expiresAt: r.expires_at, revokedAt: r.revoked_at }));
  }

  /** Arms the socket-check alarm for `at`, unless one is already due sooner. */
  private async armCheck(at: number): Promise<void> {
    const current = await this.ctx.storage.getAlarm();
    if (current === null || at < current) await this.ctx.storage.setAlarm(at);
  }

  /** Live connection count per invite id. */
  inviteConnections(ids: string[]): Record<string, number> {
    const out: Record<string, number> = {};
    for (const id of ids.slice(0, 500)) out[id] = this.clients(`invite:${id}`).length;
    return out;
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
    this.pushLink(true, showId);
    safeSend(
      server,
      JSON.stringify({ type: "presence", clients: this.presence().map(({ id, name, role }) => ({ id, name, role })) }),
    );
    return new Response(null, { status: 101, webSocket: client });
  }

  private async connectClient(request: Request, url: URL, showId: string): Promise<Response> {
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") return json({ error: "expected-websocket" }, 426);
    const now = Date.now();
    let who: { clientId: string; via: "account" | "invite"; name: string; role: Role; expiresAt: number; tags: string[]; sessionTag?: string };

    const identity = request.headers.get(IDENTITY_HEADER);
    if (identity) {
      // Signed-in browser: the Worker already checked the session, the account and its show allow-list.
      const id = JSON.parse(identity) as SessionIdentity;
      if (!isRole(id.role)) return json({ error: "unauthorized" }, 401);
      who = {
        clientId: id.accountId,
        via: "account",
        name: id.name,
        role: id.role,
        expiresAt: id.expiresAt,
        tags: [`acct:${id.accountId}`, `sess:${id.sessionTag}`],
        sessionTag: id.sessionTag,
      };
    } else {
      const token = url.searchParams.get("invite");
      const invite = token
        ? this.ctx.storage.sql
            .exec<InviteRow>(
              "SELECT id, role, name, created_at, expires_at, revoked_at FROM invites WHERE token_hash = ?",
              await sha256Hex(token),
            )
            .toArray()[0]
        : undefined;
      if (!invite || invite.revoked_at !== null || invite.expires_at <= now || !isRole(invite.role)) {
        log("client-auth-failed", { showId });
        return json({ error: "unauthorized" }, 401);
      }
      who = { clientId: invite.id, via: "invite", name: invite.name, role: invite.role, expiresAt: invite.expires_at, tags: [`invite:${invite.id}`] };
    }

    const pair = new WebSocketPair();
    const [client, server] = Object.values(pair) as [WebSocket, WebSocket];
    const connId = randomToken(9);
    const att: ClientAttachment = {
      kind: "client",
      showId,
      connId,
      clientId: who.clientId,
      via: who.via,
      sessionTag: who.sessionTag,
      name: who.name,
      role: who.role,
      expiresAt: who.expiresAt,
      connectedAt: now,
    };
    this.ctx.acceptWebSocket(server, ["client", `conn:${connId}`, `role:${who.role}`, ...who.tags]);
    server.serializeAttachment(att);

    const cvpUp = this.openCvp() !== null;
    safeSend(server, JSON.stringify({ type: "hello", client: { id: who.clientId, name: who.name, role: who.role }, cvp: cvpUp ? "up" : "down" }));
    const state = this.cachedState();
    if (state) safeSend(server, state);
    safeSend(server, JSON.stringify({ type: "link", cvp: cvpUp ? "up" : "down" }));
    log("client-connected", { showId, connId, via: who.via, clientId: who.clientId, role: who.role });
    await this.armCheck(Math.min(now + SOCKET_CHECK_MS, who.expiresAt + 1));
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
      if (att.via === "account") ws.close(CLOSE_SESSION_EXPIRED, "session-expired");
      else ws.close(CLOSE_INVITE_REVOKED, "invite-expired");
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
      client: { id: att.clientId, name: att.name, role: att.role },
    };
    if (!safeSend(cvp, JSON.stringify(forwarded))) return void fail("cvp-offline");
    this.auditInvoke(att, action);
  }

  /** Audit row for switcher and lease invokes: action, who, show, time. Never the args. */
  private auditInvoke(att: ClientAttachment, action: string): void {
    const kind = auditKind(action);
    if (!kind) return;
    const key = `${att.connId}|${action}`;
    const now = Date.now();
    const last = this.lastAudit.get(key);
    if (last !== undefined && now - last < AUDIT_COALESCE_MS) return;
    this.lastAudit.set(key, now);
    if (this.lastAudit.size > 2000) this.lastAudit.clear();
    const entry = {
      kind,
      actorId: att.clientId,
      actor: att.via === "invite" ? `${att.name} (invite)` : att.name,
      role: att.role,
      showId: att.showId,
      target: action,
    };
    this.ctx.waitUntil(
      this.env.DIRECTORY.getByName(DIRECTORY_NAME)
        .audit(entry)
        .catch((err: unknown) => log("audit-failed", { showId: att.showId, message: err instanceof Error ? err.message : String(err) })),
    );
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

  /**
   * Re-checks every live browser socket. Invites: expired or revoked -> 4003. Signed-in: absolute
   * expiry here, then the Directory confirms each session (refreshing its last-seen, since a
   * connected page is in use) and returns the account's current role and show list: a missing or
   * invalid session -> 4401, a changed role or show list -> 4005 (the page reconnects and is
   * re-authorized). Re-arms while sockets remain, at the next check or the next expiry.
   */
  async alarm(): Promise<void> {
    const now = Date.now();
    const accounts: { ws: WebSocket; att: ClientAttachment }[] = [];
    const invites: { ws: WebSocket; att: ClientAttachment }[] = [];
    for (const ws of this.clients()) {
      const att = ws.deserializeAttachment() as ClientAttachment;
      if (att.expiresAt <= now) {
        if (att.via === "account") this.closeQuietly(ws, CLOSE_SESSION_EXPIRED, "session-expired");
        else this.closeQuietly(ws, CLOSE_INVITE_REVOKED, "invite-expired");
        continue;
      }
      (att.via === "account" ? accounts : invites).push({ ws, att });
    }

    const remaining: ClientAttachment[] = [];
    for (const { ws, att } of invites) {
      const row = this.ctx.storage.sql.exec<{ revoked_at: number | null }>("SELECT revoked_at FROM invites WHERE id = ?", att.clientId).toArray()[0];
      if (!row || row.revoked_at !== null) this.closeQuietly(ws, CLOSE_INVITE_REVOKED, "invite-revoked");
      else remaining.push(att);
    }

    if (accounts.length > 0) {
      const tags = [...new Set(accounts.map((l) => l.att.sessionTag).filter((t): t is string => typeof t === "string"))];
      let access: Record<string, { role: Role; shows: string[] | null }>;
      try {
        access = await this.env.DIRECTORY.getByName(DIRECTORY_NAME).touchSessions(tags);
      } catch (err) {
        // Directory unreachable: keep the sockets (the show holds) and try again soon.
        log("session-check-failed", { message: err instanceof Error ? err.message : String(err) });
        await this.ctx.storage.setAlarm(now + 60_000);
        return;
      }
      for (const { ws, att } of accounts) {
        const a = att.sessionTag ? access[att.sessionTag] : undefined;
        if (!a) this.closeQuietly(ws, CLOSE_SESSION_EXPIRED, "session-ended");
        else if (a.role !== att.role || (a.shows !== null && !a.shows.includes(att.showId))) this.closeQuietly(ws, CLOSE_ACCESS_CHANGED, "access-changed");
        else remaining.push(att);
      }
    }

    if (remaining.length > 0) {
      const soonest = Math.min(...remaining.map((a) => a.expiresAt + 1));
      await this.ctx.storage.setAlarm(Math.min(now + SOCKET_CHECK_MS, soonest));
    }
  }

  private closeQuietly(ws: WebSocket, code: number, reason: string): void {
    try {
      ws.close(code, reason);
    } catch {
      /* already closing */
    }
  }

  private onSocketGone(ws: WebSocket): void {
    const att = ws.deserializeAttachment() as Attachment | null;
    if (!att) return;
    if (att.kind === "cvp") {
      if (this.openCvp(ws)) return; // replaced: the link never went down
      log("cvp-disconnected", { showId: att.showId, connId: att.connId });
      this.broadcast(JSON.stringify({ type: "link", cvp: "down" }));
      this.pushLink(false, att.showId);
    } else {
      this.buckets.delete(att.connId);
      for (const k of [...this.lastAudit.keys()]) if (k.startsWith(`${att.connId}|`)) this.lastAudit.delete(k);
      log("client-disconnected", { showId: att.showId, connId: att.connId, role: att.role });
      this.pushPresence();
    }
  }
}
