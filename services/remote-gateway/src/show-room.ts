import { DurableObject } from "cloudflare:workers";
import { bearer, constantTimeEquals, randomToken, secretMatchesHash, sha256Hex } from "./crypto";
import { DIRECTORY_NAME } from "./directory";
import { json, log } from "./http";
import { RealtimeClient, RealtimeError, realtimeConfig, sdpMids, type TrackResult } from "./realtime";
import { auditKind, auditWindowMs, isRole, METER_ROLES, MONITOR_AUDIO_ROLES, roleMayInvoke, type Role } from "./roles";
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
/** A page pings every 2.5 s (a hidden tab about once a minute). A socket silent this long is dead (a sleeping iPad, a dropped
 * Wi-Fi link the server never saw close): the socket check closes it (CLOSE_STALE, not fatal: a live page reconnects). */
export const STALE_SOCKET_MS = 3 * 60_000;
export const CLOSE_STALE = 4008;
/** ADMIN_TOKEN shorter than this makes the provision endpoint refuse to run. */
export const MIN_ADMIN_TOKEN_LENGTH = 32;
/** A signed-in socket's role or show list no longer matches its account: reconnect (not fatal). */
export const CLOSE_ACCESS_CHANGED = 4005;
const MAX_REQUEST_ID_LENGTH = 128;
const ACTION_RE = /^[A-Za-z][A-Za-z0-9_-]*(\.[A-Za-z0-9_-]+)*$/;
const MAX_ACTION_LENGTH = 96;

// ---- Video (WHIP from CVP into Cloudflare Realtime, WHEP-style playback to browsers) ----------

/** After the last viewer leaves, CVP keeps publishing this long (a page reload costs nothing). */
export const VIDEO_GRACE_MS = 30_000;
/** A publish token opens new WHIP sessions for this long; an expired one triggers a fresh enable. */
export const PUBLISH_TOKEN_TTL_MS = 15 * 60_000;
/** At most one self-healing re-enable (expired token) per this interval. */
export const REENABLE_MIN_INTERVAL_MS = 10_000;
/** Crew monitoring video (owner ruling 2026-12-20): 30 fps saves encode, egress and the viewers'
 *  decode. 1080p30 at 4 Mbps also matches the SRT multiview profile, so both share one encode. */
export const VIDEO_FPS = 30;
export const VIDEO_KBPS = 4000;
/** Tracks CVP publishes (docs/reference/remote-video-whip.md): order is video, Program, monitor. */
export const VIDEO_TRACKS = ["multiview", "pgm-audio", "monitor-audio"] as const;
export type VideoTrack = (typeof VIDEO_TRACKS)[number];
/** The tracks a role may play (sent in the hello, enforced on /whep): monitor-audio only for MONITOR_AUDIO_ROLES. */
export function videoTracksFor(role: Role): VideoTrack[] {
  return VIDEO_TRACKS.filter((t) => t !== "monitor-audio" || MONITOR_AUDIO_ROLES.includes(role));
}
/** SDP bodies (WHIP offer, WHEP answer) larger than this are refused. */
export const MAX_SDP_BYTES = 64 * 1024;
/**
 * Playback sessions one browser socket may hold; a newer one retires the oldest (whose page is told
 * with {type:"video-evicted", resource}). Sessions belong to the socket that asked for them, so one
 * tab can never evict another, and they end with it.
 */
export const MAX_WHEP_PER_CONN = 2;
export const BROWSER_ICE_SERVERS = [{ urls: "stun:stun.cloudflare.com:3478" }];
const MID_RE = /^[A-Za-z0-9_-]{1,32}$/;
const RESOURCE_RE = /^[A-Za-z0-9_-]{1,64}$/;

export type VideoState = "unavailable" | "off" | "starting" | "live";
type PublisherRow = { resource_id: string; sfu_session: string; token_hash: string; tracks: string; epoch: number; created_at: number };
type WhepRow = { resource_id: string; sfu_session: string; client_id: string; conn_id: string; role: string; mids: string; created_at: number };

// Close codes (4000-4999 are application-defined).
export const CLOSE_REPLACED = 4000;
export const CLOSE_SECRET_ROTATED = 4001;
export const CLOSE_INVITE_REVOKED = 4003;
/** The invite is claimed by another device, or an admin released it from this one (fatal: the page shows "In use on another device"). */
export const CLOSE_INVITE_IN_USE = 4009;
/** An unclaimed invite's socket came without a device cookie (a page loaded before the lock existed): the page reloads once, which claims it. */
export const CLOSE_DEVICE_REQUIRED = 4010;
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
  /** The page asked for video ({type:"video", want:true}); counts as a viewer. */
  wantsVideo?: boolean;
  /** Its end was handled (stored on the socket, so it survives hibernation). */
  ended?: boolean;
};

type CvpAttachment = {
  kind: "cvp";
  showId: string;
  connId: string;
  connectedAt: number;
  /** Its end was handled (stored on the socket, so it survives hibernation). */
  ended?: boolean;
};

type Attachment = ClientAttachment | CvpAttachment;

type InviteRow = {
  id: string;
  role: string;
  name: string;
  created_at: number;
  expires_at: number;
  revoked_at: number | null;
  /** SHA-256 of the claiming device's cookie secret; null until the first device opens the invite. */
  device_hash: string | null;
  claimed_at: number | null;
};

/** One invite's claim check for a device: its own device, another one, or no device presented for an unclaimed invite. */
export type InviteClaim = "ok" | "in-use" | "no-device";

/**
 * SHA-256 of the browser's device cookie secret, set by the Worker from the __Host- cookie. The
 * Worker deletes every client-sent x-cvp-* header first, so a browser cannot forge it.
 */
export const DEVICE_HEADER = "x-cvp-device";

type Bucket = { tokens: number; last: number };

/**
 * Identity of a signed-in browser, resolved by the Worker from the session cookie and passed in
 * IDENTITY_HEADER. The Worker deletes any client-supplied x-cvp-* header before setting it, and the
 * ShowRoom is reachable only through the Worker, so a browser cannot forge it.
 */
export const IDENTITY_HEADER = "x-cvp-identity";
export type SessionIdentity = { accountId: string; name: string; role: Role; expiresAt: number; sessionTag: string };

export type ConnectedClient = { connId: string; id: string; name: string; role: Role; via: "account" | "invite"; connectedAt: number };

// ---- Helpers --------------------------------------------------------------------------------

const encoder = new TextEncoder();

/** Constant-time equality of two hex digests. */
function sameHex(a: string, b: string): boolean {
  const x = encoder.encode(a);
  const y = encoder.encode(b);
  return x.byteLength === y.byteLength && crypto.subtle.timingSafeEqual(x, y);
}

/** Accepts a WebSocket and closes it at once with an application code the remote pages understand. */
function refuseSocket(code: number, reason: string): Response {
  const pair = new WebSocketPair();
  const [client, server] = Object.values(pair) as [WebSocket, WebSocket];
  server.accept();
  server.close(code, reason);
  return new Response(null, { status: 101, webSocket: client });
}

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

/**
 * Reads an application/sdp body: refused up front when Content-Length says it is too big, and
 * streamed with a byte cap otherwise (a missing or lying Content-Length cannot make the gateway
 * buffer more than MAX_SDP_BYTES). Strict UTF-8.
 */
export async function readSdp(request: Request): Promise<{ ok: true; sdp: string } | { ok: false; status: 400 | 413; error: string }> {
  const declared = request.headers.get("content-length");
  if (declared !== null && (!/^\d{1,12}$/.test(declared) || Number(declared) > MAX_SDP_BYTES)) return { ok: false, status: 413, error: "too-large" };
  if (!request.body) return { ok: false, status: 400, error: "bad-sdp" };
  const reader = request.body.getReader();
  const chunks: Uint8Array[] = [];
  let total = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    total += value.byteLength;
    if (total > MAX_SDP_BYTES) {
      await reader.cancel().catch(() => {});
      return { ok: false, status: 413, error: "too-large" };
    }
    chunks.push(value);
  }
  if (total === 0) return { ok: false, status: 400, error: "bad-sdp" };
  const bytes = new Uint8Array(total);
  let at = 0;
  for (const c of chunks) {
    bytes.set(c, at);
    at += c.byteLength;
  }
  try {
    return { ok: true, sdp: new TextDecoder("utf-8", { fatal: true }).decode(bytes) };
  } catch {
    return { ok: false, status: 400, error: "bad-sdp" };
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
      CREATE TABLE IF NOT EXISTS video_publisher (
        id INTEGER PRIMARY KEY CHECK (id = 1),
        resource_id TEXT NOT NULL,
        sfu_session TEXT NOT NULL,
        token_hash TEXT NOT NULL,
        tracks TEXT NOT NULL,
        epoch INTEGER NOT NULL,
        created_at INTEGER NOT NULL
      );
      CREATE TABLE IF NOT EXISTS whep_sessions (
        resource_id TEXT PRIMARY KEY,
        sfu_session TEXT NOT NULL,
        client_id TEXT NOT NULL,
        conn_id TEXT NOT NULL,
        role TEXT NOT NULL,
        mids TEXT NOT NULL,
        created_at INTEGER NOT NULL
      );
    `);
    // Invite device lock (owner ruling 2026-12-23). Invites minted before it start unclaimed.
    this.addColumn("invites", "device_hash", "TEXT");
    this.addColumn("invites", "claimed_at", "INTEGER");
    // Keepalive pings are answered without waking the object.
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair('{"type":"ping"}', '{"type":"pong"}'));
  }

  // ---- storage ----

  private addColumn(table: string, column: string, decl: string): void {
    const cols = this.ctx.storage.sql.exec<{ name: string }>(`PRAGMA table_info(${table})`).toArray();
    if (!cols.some((c) => c.name === column)) this.ctx.storage.sql.exec(`ALTER TABLE ${table} ADD COLUMN ${column} ${decl}`);
  }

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

  private presence(): { id: string; name: string; role: Role; connId: string; via: "account" | "invite" }[] {
    return this.clients().map((ws) => {
      const a = ws.deserializeAttachment() as ClientAttachment;
      return { id: a.clientId, name: a.name, role: a.role, connId: a.connId, via: a.via };
    });
  }

  /** Who is connected, one entry per person (account or invite): several pages or devices are one person, with `pages` open.
   *  `via` says how they joined, so CVP offers Revoke (the show-secret invite API) only for an invite. */
  private presenceFrame(): string {
    const people = new Map<string, { id: string; name: string; role: Role; pages: number; via: "account" | "invite" }>();
    for (const c of this.presence()) {
      const p = people.get(c.id);
      if (p) p.pages += 1;
      else people.set(c.id, { id: c.id, name: c.name, role: c.role, pages: 1, via: c.via });
    }
    return JSON.stringify({ type: "presence", clients: [...people.values()] });
  }

  /** Tells CVP who is connected (additive; CVP may ignore it). */
  private pushPresence(): void {
    const cvp = this.openCvp();
    if (!cvp) return;
    safeSend(cvp, this.presenceFrame());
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
      if (route === "whip") return await this.whipPost(request, url, showId);
      if (route.startsWith("whip/")) return await this.whipResource(request, route.slice(5));
      if (route === "whep") return await this.whepPost(request, url, showId);
      if (route.startsWith("whep/")) return await this.whepResource(request, route.slice(5));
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
      // The old secret's CVP may no longer publish: its publish token dies with it, and so does the
      // publish. A CVP holding the new secret reconnects and gets a fresh enable while viewers remain.
      this.deleteMeta("video_token_hash", "video_token_expires");
      if (this.publisher()) {
        this.retirePublisher("secret-rotated");
        this.broadcast(this.videoFrame());
      }
      for (const ws of this.ctx.getWebSockets("cvp")) {
        try {
          ws.close(CLOSE_SECRET_ROTATED, "show-secret-rotated");
        } catch {
          /* already closing */
        }
        // webSocketClose is not guaranteed for a close we started: end the link here (once).
        this.cvpGone(ws);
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
  async closeTagged(tag: string, code: number, reason: string): Promise<number> {
    let closed = 0;
    for (const ws of this.ctx.getWebSockets(tag)) {
      const a = ws.deserializeAttachment() as Attachment | null;
      if (!a || a.kind !== "client") continue;
      if (await this.closeClient(ws, code, reason)) closed++;
    }
    if (closed > 0) log("sockets-closed", { showId: this.showIdFromName(), tagKind: tag.split(":")[0], code, closed });
    return closed;
  }

  /** Admin kick of one connection. Returns who it was, or null if not connected. */
  async kick(connId: string): Promise<{ name: string; role: Role } | null> {
    const ws = this.clients(`conn:${connId}`)[0];
    if (!ws) return null;
    const a = ws.deserializeAttachment() as ClientAttachment;
    await this.closeTagged(`conn:${connId}`, CLOSE_KICKED, "kicked-by-admin");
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
  async revokeInviteById(inviteId: string): Promise<number | null> {
    const row = this.ctx.storage.sql.exec<{ id: string }>("SELECT id FROM invites WHERE id = ?", inviteId).toArray()[0];
    if (!row) return null;
    this.ctx.storage.sql.exec("UPDATE invites SET revoked_at = COALESCE(revoked_at, ?) WHERE id = ?", Date.now(), inviteId);
    let closed = 0;
    for (const ws of this.ctx.getWebSockets(`invite:${inviteId}`)) {
      if (await this.closeClient(ws, CLOSE_INVITE_REVOKED, "invite-revoked")) closed++;
    }
    // Belt and braces: nothing this invite opened outlives the revocation.
    this.dropWhep("client_id = ?", inviteId, "invite-revoked");
    log("invite-revoked", { showId: this.showIdFromName(), inviteId, closedSockets: closed });
    return closed;
  }

  /**
   * Page load of an invite link (the Worker, before serving the page): the first device claims a
   * usable invite. `invalid` = unknown, revoked or expired (the page loads; its socket is refused).
   */
  async claimInvite(token: string, deviceHash: string): Promise<"claimed" | "ok" | "in-use" | "invalid"> {
    const invite = await this.inviteIdentity(token);
    if (!invite) return "invalid";
    const wasClaimed = invite.device_hash !== null;
    if (this.checkClaim(invite, deviceHash) !== "ok") return "in-use";
    return wasClaimed ? "ok" : "claimed";
  }

  /**
   * The invite's claim for `deviceHash`. An unclaimed invite is claimed for it in the same
   * synchronous step as the read, so two racing devices cannot both claim. Never claims without a device.
   */
  private checkClaim(invite: InviteRow, deviceHash: string | null): InviteClaim {
    if (invite.device_hash === null) {
      if (!deviceHash) return "no-device";
      const now = Date.now();
      this.ctx.storage.sql.exec("UPDATE invites SET device_hash = ?, claimed_at = ? WHERE id = ? AND device_hash IS NULL", deviceHash, now, invite.id);
      invite.device_hash = deviceHash;
      invite.claimed_at = now;
      log("invite-claimed", { showId: this.showIdFromName(), inviteId: invite.id });
      return "ok";
    }
    return deviceHash && sameHex(invite.device_hash, deviceHash) ? "ok" : "in-use";
  }

  /**
   * Clears an invite's device claim (not a revoke) and closes the claiming device's sockets and
   * playback, so the next device to open the link claims it. Returns the closed count, or null if unknown.
   */
  async releaseInviteById(inviteId: string): Promise<number | null> {
    const row = this.ctx.storage.sql.exec<{ id: string }>("SELECT id FROM invites WHERE id = ?", inviteId).toArray()[0];
    if (!row) return null;
    this.ctx.storage.sql.exec("UPDATE invites SET device_hash = NULL, claimed_at = NULL WHERE id = ?", inviteId);
    let closed = 0;
    for (const ws of this.ctx.getWebSockets(`invite:${inviteId}`)) {
      if (await this.closeClient(ws, CLOSE_INVITE_IN_USE, "invite-in-use")) closed++;
    }
    this.dropWhep("client_id = ?", inviteId, "invite-released");
    log("invite-released", { showId: this.showIdFromName(), inviteId, closedSockets: closed });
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

  /** Live connection count and device claim per invite id. */
  inviteLive(ids: string[]): Record<string, { connected: number; claimedAt: number | null }> {
    const out: Record<string, { connected: number; claimedAt: number | null }> = {};
    for (const id of ids.slice(0, 500)) {
      const row = this.ctx.storage.sql.exec<{ claimed_at: number | null }>("SELECT claimed_at FROM invites WHERE id = ?", id).toArray()[0];
      out[id] = { connected: this.clients(`invite:${id}`).length, claimedAt: row?.claimed_at ?? null };
    }
    return out;
  }

  private async listInvites(request: Request): Promise<Response> {
    if (!(await this.showSecretOk(bearer(request)))) return json({ error: "unauthorized" }, 401);
    const rows = this.ctx.storage.sql
      .exec<InviteRow>("SELECT id, role, name, created_at, expires_at, revoked_at, device_hash, claimed_at FROM invites ORDER BY created_at")
      .toArray();
    const invites = rows.map((r) => ({
      id: r.id,
      role: r.role,
      name: r.name,
      createdAt: r.created_at,
      expiresAt: r.expires_at,
      revokedAt: r.revoked_at,
      connected: this.clients(`invite:${r.id}`).length,
      claimed: r.claimed_at !== null,
      claimedAt: r.claimed_at,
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

    this.setLeaseRules(1); // a new CVP has advertised nothing yet: v1 until its first state says otherwise, never the previous CVP's
    this.forgetCachedLeaseRules(); // the cached state a new browser is greeted with must not carry them either
    this.broadcast(JSON.stringify({ type: "link", cvp: "up", leaseRules: 1 }));
    this.pushLink(true, showId);
    safeSend(server, this.presenceFrame());
    // Viewers are waiting (or watching through a CVP restart): enable again with a fresh token.
    if (this.videoEnabled() && realtimeConfig(this.env)) await this.sendVideoEnable(server, showId);
    // Nobody is watching but CVP may still be publishing from before it dropped: make sure it stops.
    else if (!this.videoEnabled() && this.getMeta("video_cvp_published") === "1") {
      safeSend(server, JSON.stringify({ type: "video", enabled: false }));
      this.deleteMeta("video_cvp_published");
    }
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
      const invite = await this.inviteIdentity(url.searchParams.get("invite"));
      if (!invite || !isRole(invite.role)) {
        log("client-auth-failed", { showId });
        return json({ error: "unauthorized" }, 401);
      }
      // Locked to the first device (owner ruling 2026-12-23). A browser cannot read a refused
      // upgrade's status, so the refusal is a close code the page renders.
      const claim = this.checkClaim(invite, request.headers.get(DEVICE_HEADER));
      if (claim !== "ok") {
        log("client-invite-refused", { showId, inviteId: invite.id, claim });
        return claim === "in-use" ? refuseSocket(CLOSE_INVITE_IN_USE, "invite-in-use") : refuseSocket(CLOSE_DEVICE_REQUIRED, "device-required");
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
    safeSend(
      server,
      JSON.stringify({ type: "hello", client: { id: who.clientId, name: who.name, role: who.role }, cvp: cvpUp ? "up" : "down", connId, videoTracks: videoTracksFor(who.role), leaseRules: cvpUp ? this.cvpLeaseRules() : 1 }),
    );
    const state = this.cachedState();
    if (state) safeSend(server, state);
    safeSend(server, JSON.stringify({ type: "link", cvp: cvpUp ? "up" : "down" }));
    safeSend(server, this.videoFrame());
    log("client-connected", { showId, connId, via: who.via, clientId: who.clientId, role: who.role });
    await this.armCheck(Math.min(now + SOCKET_CHECK_MS, who.expiresAt + 1));
    this.pushPresence();
    return new Response(null, { status: 101, webSocket: client });
  }

  // ---- Video: demand, CVP enable/disable, WHIP ingest, WHEP-style playback ----
  //
  // A viewer is a browser socket that sent {type:"video", want:true}. The first viewer enables CVP's
  // WHIP output (a fresh short-lived publish token each time); the last one leaving starts a
  // VIDEO_GRACE_MS grace, after which CVP is told {type:"video", enabled:false}. CVP publishes into
  // Cloudflare Realtime through POST /show/<id>/whip; browsers subscribe through POST
  // /show/<id>/whep. The Realtime app token never leaves the gateway.

  private viewers(): number {
    return this.clients().filter((ws) => (ws.deserializeAttachment() as ClientAttachment | null)?.wantsVideo === true).length;
  }

  private videoEnabled(): boolean {
    return this.getMeta("video_enabled") === "1";
  }

  private videoDisableAt(): number | null {
    const v = this.getMeta("video_disable_at");
    return v ? Number(v) : null;
  }

  private deleteMeta(...keys: string[]): void {
    for (const k of keys) this.ctx.storage.sql.exec("DELETE FROM meta WHERE k = ?", k);
  }

  private publisher(): PublisherRow | null {
    return this.ctx.storage.sql.exec<PublisherRow>("SELECT * FROM video_publisher WHERE id = 1").toArray()[0] ?? null;
  }

  private static tracksOf(row: PublisherRow): { mid: string; trackName: string }[] {
    try {
      const v = JSON.parse(row.tracks) as unknown;
      return Array.isArray(v) ? (v as { mid: string; trackName: string }[]) : [];
    } catch {
      return [];
    }
  }

  private static midsOf(row: WhepRow): string[] {
    try {
      const v = JSON.parse(row.mids) as unknown;
      return Array.isArray(v) ? v.filter((m): m is string => typeof m === "string") : [];
    } catch {
      return [];
    }
  }

  private videoState(): { state: VideoState; epoch: number } {
    const epoch = Number(this.getMeta("video_epoch") ?? "0");
    if (!realtimeConfig(this.env)) return { state: "unavailable", epoch };
    if (!this.videoEnabled()) return { state: "off", epoch };
    return { state: this.publisher() ? "live" : "starting", epoch };
  }

  /** Browser frame: {type:"video", state:"unavailable"|"off"|"starting"|"live", epoch}. */
  private videoFrame(): string {
    return JSON.stringify({ type: "video", ...this.videoState() });
  }

  private origin(): string {
    const o = this.env.PUBLIC_ORIGIN || "";
    let end = o.length;
    while (end > 0 && o.charCodeAt(end - 1) === 47 /* "/" */) end--;
    return o.slice(0, end);
  }

  /**
   * Mints a new publish token (the previous one stops opening sessions at once) and sends CVP
   * {type:"video", enabled:true, whipUrl, bearerToken, fps, videoKbps, tracks}.
   */
  private async sendVideoEnable(cvp: WebSocket, showId: string): Promise<void> {
    const token = randomToken(32); // 256 bits
    this.setMeta("video_token_hash", await sha256Hex(token));
    this.setMeta("video_token_expires", String(Date.now() + PUBLISH_TOKEN_TTL_MS));
    this.setMeta("video_last_enable_at", String(Date.now()));
    safeSend(
      cvp,
      JSON.stringify({
        type: "video",
        enabled: true,
        whipUrl: `${this.origin()}/show/${encodeURIComponent(showId)}/whip`,
        bearerToken: token,
        fps: VIDEO_FPS,
        videoKbps: VIDEO_KBPS,
        tracks: [...VIDEO_TRACKS],
      }),
    );
    log("video-enable-sent", { showId, viewers: this.viewers() });
  }

  /** Recounts viewers: enables on the first, starts the grace on the last. */
  private async videoDemandChanged(showId: string): Promise<void> {
    const viewers = this.viewers();
    if (viewers > 0) {
      this.deleteMeta("video_disable_at");
      if (!this.videoEnabled()) {
        if (!realtimeConfig(this.env)) {
          this.broadcast(this.videoFrame()); // "unavailable": the page says so
          return;
        }
        this.setMeta("video_enabled", "1");
        const cvp = this.openCvp();
        if (cvp) await this.sendVideoEnable(cvp, showId);
        else log("video-wanted-cvp-offline", { showId }); // sent when CVP connects
        this.broadcast(this.videoFrame());
      }
      return;
    }
    if (this.videoEnabled() && this.videoDisableAt() === null) {
      const at = Date.now() + VIDEO_GRACE_MS;
      this.setMeta("video_disable_at", String(at));
      await this.armCheck(at);
      log("video-grace-started", { showId, graceMs: VIDEO_GRACE_MS });
    }
  }

  /** Alarm part: the grace ran out with nobody watching -> disable. */
  private async videoAlarm(now: number): Promise<void> {
    const at = this.videoDisableAt();
    if (at === null || now < at) return;
    this.deleteMeta("video_disable_at");
    if (this.viewers() > 0 || !this.videoEnabled()) return;
    this.setMeta("video_enabled", "0");
    this.deleteMeta("video_token_hash", "video_token_expires"); // no new WHIP sessions from here on
    const cvp = this.openCvp();
    if (cvp) {
      safeSend(cvp, JSON.stringify({ type: "video", enabled: false }));
      this.deleteMeta("video_cvp_published");
    }
    // The publish is over for the gateway even before CVP's DELETE arrives (that gets 404), so the
    // next enable starts from "starting", never from a dead "live".
    this.retirePublisher("disabled");
    log("video-disabled", { showId: this.showIdFromName(), cvpUp: cvp !== null });
    this.broadcast(this.videoFrame());
  }

  private rt(): RealtimeClient | null {
    const cfg = realtimeConfig(this.env);
    return cfg ? new RealtimeClient(cfg) : null;
  }

  private closeOnSfu(rt: RealtimeClient, sessionId: string, mids: string[], what: string): void {
    this.ctx.waitUntil(
      rt.closeTracks(sessionId, mids).catch((err: unknown) => log("sfu-close-failed", { what, message: err instanceof Error ? err.message : String(err) })),
    );
  }

  /**
   * Closes playback sessions on the SFU and forgets them. `where` is a fixed SQL predicate over
   * whep_sessions ("1 = 1", "conn_id = ?", "client_id = ?"); its value is bound, never spliced.
   */
  private dropWhep(where: "1 = 1" | "conn_id = ?" | "client_id = ?", value: string | null, what: string): number {
    const args = where === "1 = 1" ? [] : [value];
    const rows = this.ctx.storage.sql.exec<WhepRow>(`SELECT * FROM whep_sessions WHERE ${where}`, ...args).toArray();
    if (rows.length === 0) return 0;
    const rt = this.rt();
    for (const r of rows) {
      if (rt) this.closeOnSfu(rt, r.sfu_session, ShowRoom.midsOf(r), what);
      this.ctx.storage.sql.exec("DELETE FROM whep_sessions WHERE resource_id = ?", r.resource_id);
    }
    log("whep-dropped", { showId: this.showIdFromName(), what, count: rows.length });
    return rows.length;
  }

  /** Forgets the current publish: its SFU tracks are closed and every playback session ends with it. */
  private retirePublisher(what: string): void {
    const row = this.publisher();
    const rt = this.rt();
    if (row) {
      if (rt) this.closeOnSfu(rt, row.sfu_session, ShowRoom.tracksOf(row).map((t) => t.mid), what);
      this.ctx.storage.sql.exec("DELETE FROM video_publisher WHERE id = 1");
      log("publisher-retired", { showId: this.showIdFromName(), what, epoch: row.epoch });
    }
    this.dropWhep("1 = 1", null, what);
  }

  /**
   * POST /show/<id>/whip (RFC 9725): CVP's SDP offer with Authorization: Bearer <publish token>.
   * The token comes only from the enable frame. The show secret is never accepted here, neither as
   * the bearer nor in the URL (any query string is refused before auth).
   */
  private async whipPost(request: Request, url: URL, showId: string): Promise<Response> {
    if (request.method !== "POST") return json({ error: "method-not-allowed" }, 405, { allow: "POST" });
    if (url.search !== "") {
      log("whip-query-refused", { showId });
      return json({ error: "no-query-allowed" }, 400);
    }
    const token = bearer(request);
    const stored = this.getMeta("video_token_hash");
    if (!token || !stored || !(await secretMatchesHash(token, stored))) {
      if (!token || !stored) await sha256Hex(token ?? ""); // comparable work either way
      log("whip-auth-failed", { showId });
      return json({ error: "unauthorized" }, 401);
    }
    if (Number(this.getMeta("video_token_expires") ?? "0") <= Date.now()) {
      // CVP parks on a 401; heal by enabling again with a fresh token while anyone is watching.
      const last = Number(this.getMeta("video_last_enable_at") ?? "0");
      const cvp = this.openCvp();
      if (cvp && this.videoEnabled() && this.viewers() > 0 && Date.now() - last >= REENABLE_MIN_INTERVAL_MS) await this.sendVideoEnable(cvp, showId);
      log("whip-token-expired", { showId });
      return json({ error: "token-expired" }, 401);
    }
    if (!request.headers.get("content-type")?.toLowerCase().startsWith("application/sdp")) return json({ error: "expected-sdp" }, 415);
    const rt = this.rt();
    if (!rt) return json({ error: "video-not-configured" }, 503);
    const body = await readSdp(request);
    if (!body.ok) return json({ error: body.error }, body.status);
    const offer = body.sdp;
    const mids = sdpMids(offer);
    if (mids.length === 0 || mids.length > VIDEO_TRACKS.length || new Set(mids).size !== mids.length || !mids.every((m) => MID_RE.test(m))) {
      return json({ error: "bad-sdp" }, 400);
    }
    if (!mids.includes("multiview")) return json({ error: "no-multiview-track" }, 400);
    // Track name = CVP's mid (multiview, pgm-audio, monitor-audio): the publication's stable name.
    const wanted = mids.map((mid) => ({ mid, trackName: mid }));

    // The SFU calls below yield, so other requests run meanwhile (a retried POST, a disable, a
    // rotation). Each POST takes a sequence number; after the awaits it commits only if the token
    // it used is still current and no later POST has committed. Otherwise its session is closed.
    const seq = Number(this.getMeta("video_whip_seq") ?? "0") + 1;
    this.setMeta("video_whip_seq", String(seq));

    let sessionId: string;
    let answer: string;
    let results: TrackResult[];
    try {
      sessionId = await rt.newSession();
      ({ answer, tracks: results } = await rt.publish(sessionId, offer, wanted));
    } catch (err) {
      log("whip-sfu-failed", { showId, step: err instanceof RealtimeError ? err.step : "?", status: err instanceof RealtimeError ? err.status : 0 });
      return json({ error: "sfu-unavailable" }, 502);
    }
    const refused = new Set(results.filter((t) => t.errorCode).map((t) => t.mid ?? t.trackName));
    const live = wanted.filter((t) => !refused.has(t.mid) && !refused.has(t.trackName));
    if (refused.size > 0) log("whip-tracks-refused", { showId, refused: [...refused] });
    if (!live.some((t) => t.trackName === "multiview")) {
      this.closeOnSfu(rt, sessionId, live.map((t) => t.mid), "whip-refused");
      return json({ error: "sfu-refused-video" }, 502);
    }
    const stillCurrent = this.videoEnabled() && this.getMeta("video_token_hash") === stored;
    if (!stillCurrent || Number(this.getMeta("video_pub_seq") ?? "0") > seq) {
      this.closeOnSfu(rt, sessionId, live.map((t) => t.mid), "whip-superseded");
      log("whip-superseded", { showId, seq, stillCurrent });
      return json({ error: "superseded" }, 409);
    }

    // A new publisher replaces the old one (CVP reconnected without a DELETE, or restarted).
    this.retirePublisher("whip-replaced");
    this.setMeta("video_pub_seq", String(seq));
    this.setMeta("video_cvp_published", "1");
    const epoch = Number(this.getMeta("video_epoch") ?? "0") + 1;
    this.setMeta("video_epoch", String(epoch));
    const resourceId = randomToken(16);
    this.ctx.storage.sql.exec(
      "INSERT INTO video_publisher (id, resource_id, sfu_session, token_hash, tracks, epoch, created_at) VALUES (1, ?, ?, ?, ?, ?, ?) " +
        "ON CONFLICT(id) DO UPDATE SET resource_id = excluded.resource_id, sfu_session = excluded.sfu_session, token_hash = excluded.token_hash, " +
        "tracks = excluded.tracks, epoch = excluded.epoch, created_at = excluded.created_at",
      resourceId,
      sessionId,
      stored, // the hash already verified above: no await between the commit check and this write
      JSON.stringify(live),
      epoch,
      Date.now(),
    );
    log("whip-published", { showId, epoch, tracks: live.map((t) => t.trackName) });
    this.broadcast(this.videoFrame());
    return new Response(answer, {
      status: 201,
      headers: {
        "content-type": "application/sdp",
        location: `${this.origin()}/show/${encodeURIComponent(showId)}/whip/${resourceId}`,
        "cache-control": "no-store",
      },
    });
  }

  /** DELETE /show/<id>/whip/<resource> with the token that created it. No trickle: anything else is 405. */
  private async whipResource(request: Request, resourceId: string): Promise<Response> {
    if (request.method !== "DELETE") return json({ error: "method-not-allowed" }, 405, { allow: "DELETE" });
    const row = this.publisher();
    const token = bearer(request);
    if (!RESOURCE_RE.test(resourceId) || !row || row.resource_id !== resourceId) return json({ error: "not-found" }, 404);
    if (!token || !(await secretMatchesHash(token, row.token_hash))) return json({ error: "unauthorized" }, 401);
    this.retirePublisher("whip-deleted");
    this.deleteMeta("video_cvp_published");
    log("whip-deleted", { showId: this.showIdFromName(), epoch: row.epoch });
    this.broadcast(this.videoFrame());
    return new Response(null, { status: 200 });
  }

  /** Invite token -> its row when usable (not revoked, not expired), else null. */
  private async inviteIdentity(token: string | null): Promise<InviteRow | null> {
    if (!token) return null;
    const invite = this.ctx.storage.sql
      .exec<InviteRow>("SELECT id, role, name, created_at, expires_at, revoked_at, device_hash, claimed_at FROM invites WHERE token_hash = ?", await sha256Hex(token))
      .toArray()[0];
    if (!invite || invite.revoked_at !== null || invite.expires_at <= Date.now() || !isRole(invite.role)) return null;
    return invite;
  }

  /**
   * A playback request's identity: signed in (the Worker resolved the cookie) or an invite bearer
   * from the invite's claiming device ("in-use" otherwise; playback never claims).
   */
  private async browserIdentity(request: Request): Promise<{ clientId: string; role: Role } | "in-use" | null> {
    const identity = request.headers.get(IDENTITY_HEADER);
    if (identity) {
      const id = JSON.parse(identity) as SessionIdentity;
      return isRole(id.role) && id.expiresAt > Date.now() ? { clientId: id.accountId, role: id.role } : null;
    }
    const invite = await this.inviteIdentity(bearer(request));
    if (!invite) return null;
    const device = request.headers.get(DEVICE_HEADER);
    if (invite.device_hash === null || !device || !sameHex(invite.device_hash, device)) return "in-use";
    return { clientId: invite.id, role: invite.role as Role };
  }

  /** The caller's own open socket for `connId`, or null (unknown, closed, or someone else's). */
  private ownSocket(connId: string | null, clientId: string): WebSocket | null {
    if (!connId || !RESOURCE_RE.test(connId)) return null;
    const ws = this.clients(`conn:${connId}`)[0];
    const a = ws?.deserializeAttachment() as ClientAttachment | null | undefined;
    return ws && a?.kind === "client" && a.clientId === clientId ? ws : null;
  }

  /**
   * POST /show/<id>/whep?conn=<connId>&tracks=multiview[,pgm-audio][,monitor-audio], empty body.
   * Server-offer playback: the gateway subscribes a new Realtime session to the published tracks
   * and returns the SFU's offer; the page answers with PATCH /show/<id>/whep/<resource>.
   * Every role may view; monitor-audio only for MONITOR_AUDIO_ROLES. `conn` is the page's own open
   * socket (from its hello): the session lives only as long as that socket, so revoking, kicking,
   * a role change, sign-out or expiry (which all close it) also end the playback.
   */
  private async whepPost(request: Request, url: URL, showId: string): Promise<Response> {
    if (request.method !== "POST") return json({ error: "method-not-allowed" }, 405, { allow: "POST" });
    const who = await this.browserIdentity(request);
    if (who === "in-use") return json({ error: "invite-in-use" }, 403);
    if (!who) {
      log("whep-auth-failed", { showId });
      return json({ error: "unauthorized" }, 401);
    }
    if (!this.takeToken(`whep:${who.clientId}`)) return json({ error: "rate-limited" }, 429);
    const connId = url.searchParams.get("conn");
    if (!this.ownSocket(connId, who.clientId)) return json({ error: "no-socket" }, 409);
    const asked = (url.searchParams.get("tracks") ?? "multiview").split(",").filter(Boolean);
    if (
      asked.length === 0 ||
      asked.length > VIDEO_TRACKS.length ||
      new Set(asked).size !== asked.length ||
      !asked.every((t) => (VIDEO_TRACKS as readonly string[]).includes(t))
    ) {
      return json({ error: "bad-tracks", allowed: VIDEO_TRACKS }, 400);
    }
    if (!asked.every((t) => (videoTracksFor(who.role) as string[]).includes(t))) {
      log("whep-track-forbidden", { showId, role: who.role, track: "monitor-audio" });
      return json({ error: "track-not-allowed" }, 403);
    }
    const rt = this.rt();
    if (!rt) return json({ error: "video-not-configured", state: "unavailable" }, 503);
    const pub = this.publisher();
    if (!this.videoEnabled() || !pub) return json({ error: "not-live", ...this.videoState() }, 409);
    const published = new Set(ShowRoom.tracksOf(pub).map((t) => t.trackName));
    if (asked.includes("multiview") && !published.has("multiview")) return json({ error: "not-live", ...this.videoState() }, 409);
    const want = asked.filter((t) => published.has(t));
    if (want.length === 0) return json({ error: "track-not-published" }, 409);

    let sessionId: string;
    let offer: string;
    let results: TrackResult[];
    try {
      sessionId = await rt.newSession();
      ({ offer, tracks: results } = await rt.subscribe(sessionId, want.map((trackName) => ({ sessionId: pub.sfu_session, trackName }))));
    } catch (err) {
      log("whep-sfu-failed", { showId, step: err instanceof RealtimeError ? err.step : "?", status: err instanceof RealtimeError ? err.status : 0 });
      return json({ error: "sfu-unavailable" }, 502);
    }
    const tracks = results
      .filter((t) => !t.errorCode && typeof t.mid === "string" && typeof t.trackName === "string")
      .map((t) => ({ trackName: t.trackName as string, mid: t.mid as string }));
    if (tracks.length === 0) return json({ error: "sfu-refused" }, 502);
    // The awaits above yield: the socket may have closed or the publisher changed meanwhile.
    const sock = this.ownSocket(connId, who.clientId);
    const pubNow = this.publisher();
    if (!sock || !pubNow || pubNow.resource_id !== pub.resource_id) {
      this.closeOnSfu(rt, sessionId, tracks.map((t) => t.mid), "whep-stale");
      return json({ error: sock ? "not-live" : "no-socket", ...this.videoState() }, 409);
    }

    // Bounded per socket: the page's own older session goes first, and the page is told which.
    const mine = this.ctx.storage.sql.exec<WhepRow>("SELECT * FROM whep_sessions WHERE conn_id = ? ORDER BY created_at", connId).toArray();
    const resourceOf = (rid: string) => `/show/${encodeURIComponent(showId)}/whep/${rid}`;
    for (const r of mine.slice(0, Math.max(0, mine.length - (MAX_WHEP_PER_CONN - 1)))) {
      this.closeOnSfu(rt, r.sfu_session, ShowRoom.midsOf(r), "whep-evicted");
      this.ctx.storage.sql.exec("DELETE FROM whep_sessions WHERE resource_id = ?", r.resource_id);
      safeSend(sock, JSON.stringify({ type: "video-evicted", resource: resourceOf(r.resource_id) }));
    }
    const resourceId = randomToken(16);
    this.ctx.storage.sql.exec(
      "INSERT INTO whep_sessions (resource_id, sfu_session, client_id, conn_id, role, mids, created_at) VALUES (?, ?, ?, ?, ?, ?, ?)",
      resourceId,
      sessionId,
      who.clientId,
      connId as string,
      who.role,
      JSON.stringify(tracks.map((t) => t.mid)),
      Date.now(),
    );
    const resource = resourceOf(resourceId);
    log("whep-offered", { showId, role: who.role, tracks: tracks.map((t) => t.trackName) });
    return json({ type: "offer", sdp: offer, tracks, resource, epoch: pub.epoch, iceServers: BROWSER_ICE_SERVERS }, 201, { location: resource });
  }

  /** PATCH (the page's SDP answer) or DELETE (leave) of a playback session. Its owner only. */
  private async whepResource(request: Request, resourceId: string): Promise<Response> {
    const method = request.method;
    if (method !== "PATCH" && method !== "DELETE") return json({ error: "method-not-allowed" }, 405, { allow: "PATCH, DELETE" });
    const who = await this.browserIdentity(request);
    if (who === "in-use") return json({ error: "invite-in-use" }, 403);
    if (!who) return json({ error: "unauthorized" }, 401);
    if (!this.takeToken(`whep:${who.clientId}`)) return json({ error: "rate-limited" }, 429);
    const row = RESOURCE_RE.test(resourceId)
      ? this.ctx.storage.sql.exec<WhepRow>("SELECT * FROM whep_sessions WHERE resource_id = ?", resourceId).toArray()[0]
      : undefined;
    if (!row || row.client_id !== who.clientId) return json({ error: "not-found" }, 404);
    const rt = this.rt();
    if (method === "DELETE") {
      // The row goes even if Realtime is not configured (then there is nothing to close there).
      if (rt) this.closeOnSfu(rt, row.sfu_session, ShowRoom.midsOf(row), "whep-deleted");
      this.ctx.storage.sql.exec("DELETE FROM whep_sessions WHERE resource_id = ?", resourceId);
      return new Response(null, { status: 204 });
    }
    if (!rt) return json({ error: "video-not-configured" }, 503);
    if (!request.headers.get("content-type")?.toLowerCase().startsWith("application/sdp")) return json({ error: "expected-sdp" }, 415);
    const body = await readSdp(request);
    if (!body.ok) return json({ error: body.error }, body.status);
    const answer = body.sdp;
    try {
      await rt.renegotiate(row.sfu_session, answer);
    } catch (err) {
      log("whep-answer-failed", { showId: this.showIdFromName(), status: err instanceof RealtimeError ? err.status : 0 });
      return json({ error: "sfu-unavailable" }, 502);
    }
    return new Response(null, { status: 204 });
  }

  // ---- Hibernatable WebSocket handlers ----

  async webSocketMessage(ws: WebSocket, message: string | ArrayBuffer): Promise<void> {
    const att = ws.deserializeAttachment() as Attachment | null;
    if (!att) return;
    if (att.kind === "cvp") this.onCvpMessage(ws, att, message);
    else await this.onClientMessage(ws, att, message);
  }

  private async onClientMessage(ws: WebSocket, att: ClientAttachment, message: string | ArrayBuffer): Promise<void> {
    if (exceeds(message, MAX_CLIENT_FRAME_BYTES)) {
      log("client-frame-too-large", { showId: att.showId, connId: att.connId, bytes: frameBytes(message) });
      await this.closeClient(ws, CLOSE_TOO_BIG, "frame-too-large");
      return;
    }
    if (typeof message !== "string") {
      await this.closeClient(ws, CLOSE_UNSUPPORTED, "text-frames-only");
      return;
    }
    if (Date.now() >= att.expiresAt) {
      if (att.via === "account") await this.closeClient(ws, CLOSE_SESSION_EXPIRED, "session-expired");
      else await this.closeClient(ws, CLOSE_INVITE_REVOKED, "invite-expired");
      return;
    }

    let msg: { type?: unknown; requestId?: unknown; action?: unknown; args?: unknown };
    try {
      msg = JSON.parse(message);
    } catch {
      safeSend(ws, JSON.stringify({ type: "error", error: "bad-json" }));
      return;
    }
    if (msg && typeof msg === "object" && msg.type === "video") {
      if (!this.takeToken(att.connId)) return void safeSend(ws, JSON.stringify({ type: "error", error: "rate-limited" }));
      const want = (msg as { want?: unknown }).want === true;
      if (want !== (att.wantsVideo === true)) {
        ws.serializeAttachment({ ...att, wantsVideo: want } satisfies ClientAttachment);
        await this.videoDemandChanged(att.showId);
      }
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
    if (!roleMayInvoke(att.role, action, args)) {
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

  /** Audit row for lease invokes and every invoke that changes the show except audio (auditKind): action, who, show, time. Never the args. */
  private auditInvoke(att: ClientAttachment, action: string): void {
    const kind = auditKind(action);
    if (!kind) return;
    const key = `${att.connId}|${action}`;
    const now = Date.now();
    const last = this.lastAudit.get(key);
    if (last !== undefined && now - last < auditWindowMs(action)) return;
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
        this.setLeaseRules(leaseRulesOf((msg as { state?: unknown }).state));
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

  /** The lease rules the connected CVP advertises in its state (leaseRules); 1 when it has not (v1.5.0 and older, or a new CVP
   *  connection before its first state). Its own persisted field, so a woken object knows it without the last state frame. */
  private leaseRules: number | null = null;

  private setLeaseRules(rules: number): void {
    if (this.leaseRules === rules) return;
    this.leaseRules = rules;
    this.setMeta("lease_rules", String(rules));
  }

  /** Strips leaseRules from the cached latest state (and its persisted copy): it belongs to the CVP that sent it. */
  private forgetCachedLeaseRules(): void {
    const cached = this.cachedState();
    if (!cached) return;
    try {
      const frame = JSON.parse(cached) as { state?: Record<string, unknown> };
      if (!frame.state || typeof frame.state !== "object" || !("leaseRules" in frame.state)) return;
      delete frame.state.leaseRules;
      this.latestState = JSON.stringify(frame);
      this.setMeta("latest_state", this.latestState);
    } catch {
      // Unreadable: drop it from memory and storage, so cachedState() cannot fall back to the stored copy.
      this.latestState = null;
      this.ctx.storage.sql.exec("DELETE FROM meta WHERE k = ?", "latest_state");
    }
  }

  private cvpLeaseRules(): number {
    if (this.leaseRules === null) {
      const stored = Number(this.getMeta("lease_rules"));
      this.leaseRules = Number.isInteger(stored) && stored >= 1 ? stored : 1;
    }
    return this.leaseRules;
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
    await this.onSocketGone(ws);
  }

  async webSocketError(ws: WebSocket, _error: unknown): Promise<void> {
    await this.onSocketGone(ws);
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
    await this.videoAlarm(now);
    const accounts: { ws: WebSocket; att: ClientAttachment }[] = [];
    const invites: { ws: WebSocket; att: ClientAttachment }[] = [];
    for (const ws of this.clients()) {
      const att = ws.deserializeAttachment() as ClientAttachment;
      const lastPing = this.ctx.getWebSocketAutoResponseTimestamp(ws)?.getTime() ?? att.connectedAt;
      if (now - Math.max(lastPing, att.connectedAt) > STALE_SOCKET_MS) {
        await this.closeClient(ws, CLOSE_STALE, "stale");
        continue;
      }
      if (att.expiresAt <= now) {
        if (att.via === "account") await this.closeClient(ws, CLOSE_SESSION_EXPIRED, "session-expired");
        else await this.closeClient(ws, CLOSE_INVITE_REVOKED, "invite-expired");
        continue;
      }
      (att.via === "account" ? accounts : invites).push({ ws, att });
    }

    const remaining: ClientAttachment[] = [];
    for (const { ws, att } of invites) {
      const row = this.ctx.storage.sql.exec<{ revoked_at: number | null }>("SELECT revoked_at FROM invites WHERE id = ?", att.clientId).toArray()[0];
      if (!row || row.revoked_at !== null) await this.closeClient(ws, CLOSE_INVITE_REVOKED, "invite-revoked");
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
        await this.ctx.storage.setAlarm(Math.min(now + 60_000, this.videoDisableAt() ?? Infinity));
        return;
      }
      for (const { ws, att } of accounts) {
        const a = att.sessionTag ? access[att.sessionTag] : undefined;
        if (!a) await this.closeClient(ws, CLOSE_SESSION_EXPIRED, "session-ended");
        else if (a.role !== att.role || (a.shows !== null && !a.shows.includes(att.showId))) await this.closeClient(ws, CLOSE_ACCESS_CHANGED, "access-changed");
        else remaining.push(att);
      }
    }

    const next = Math.min(
      remaining.length > 0 ? Math.min(now + SOCKET_CHECK_MS, ...remaining.map((a) => a.expiresAt + 1)) : Infinity,
      this.videoDisableAt() ?? Infinity,
    );
    if (Number.isFinite(next)) await this.ctx.storage.setAlarm(next);
  }

  /**
   * Closes a browser socket from the gateway's side and ends its access at once: its playback
   * sessions, its share of video demand, presence. webSocketClose is not guaranteed to run for a
   * close the server started (it runs when the peer's Close frame arrives, if it does), so nothing
   * here waits for it; when it does run, clientGone is a no-op the second time.
   */
  private async closeClient(ws: WebSocket, code: number, reason: string): Promise<boolean> {
    let ok = true;
    try {
      ws.close(code, reason);
    } catch {
      ok = false; // already closing
    }
    const att = ws.deserializeAttachment() as Attachment | null;
    if (att?.kind === "client") await this.clientGone(ws);
    return ok;
  }

  /**
   * Marks a socket's end as handled, on the socket itself (its attachment survives hibernation).
   * Returns the attachment the first time, null after.
   */
  private markEnded<T extends Attachment>(ws: WebSocket): T | null {
    const att = ws.deserializeAttachment() as T | null;
    if (!att || att.ended) return null;
    try {
      ws.serializeAttachment({ ...att, ended: true });
    } catch (err) {
      // Cannot store the flag: the cleanup below is safe to repeat, so run it anyway.
      log("end-flag-failed", { connId: att.connId, message: err instanceof Error ? err.message : String(err) });
    }
    return att;
  }

  /** A browser connection ended (either side). Runs once per socket. */
  private async clientGone(ws: WebSocket): Promise<void> {
    const att = this.markEnded<ClientAttachment>(ws);
    if (!att || att.kind !== "client") return;
    this.buckets.delete(att.connId);
    for (const k of [...this.lastAudit.keys()]) if (k.startsWith(`${att.connId}|`)) this.lastAudit.delete(k);
    log("client-disconnected", { showId: att.showId, connId: att.connId, role: att.role });
    this.dropWhep("conn_id = ?", att.connId, "client-gone");
    const stillHere = this.clients().some((w) => (w.deserializeAttachment() as ClientAttachment | null)?.clientId === att.clientId);
    if (!stillHere) this.buckets.delete(`whep:${att.clientId}`);
    this.pushPresence();
    if (att.wantsVideo) await this.videoDemandChanged(att.showId);
  }

  /**
   * The CVP link ended (not replaced): tell browsers, and drop the publish. This coupling is by
   * design: the CVP shell disables video when its gateway link drops (#1487), and a reconnect gets a
   * fresh enable while viewers remain, so it republishes under a new epoch. Runs once per socket.
   */
  private cvpGone(ws: WebSocket): void {
    const att = this.markEnded<CvpAttachment>(ws);
    if (!att || att.kind !== "cvp") return;
    if (this.openCvp(ws)) return; // replaced: the link never went down
    log("cvp-disconnected", { showId: att.showId, connId: att.connId });
    this.broadcast(JSON.stringify({ type: "link", cvp: "down" }));
    this.pushLink(false, att.showId);
    // A reconnecting CVP gets a fresh enable (while viewers remain) and publishes again; until then
    // browsers see "starting", never a "live" that may be dead.
    if (this.publisher()) {
      this.retirePublisher("cvp-gone");
      this.broadcast(this.videoFrame());
    }
  }

  private async onSocketGone(ws: WebSocket): Promise<void> {
    const att = ws.deserializeAttachment() as Attachment | null;
    if (!att) return;
    if (att.kind === "cvp") this.cvpGone(ws);
    else await this.clientGone(ws);
  }
}

/** CVP's advertised lease rules (ControlState.LeaseRules); 1 when absent or malformed. */
function leaseRulesOf(state: unknown): number {
  const rules = state && typeof state === "object" ? (state as { leaseRules?: unknown }).leaseRules : undefined;
  return typeof rules === "number" && Number.isInteger(rules) && rules >= 1 ? rules : 1;
}
