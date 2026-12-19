import { DurableObject } from "cloudflare:workers";
import { randomToken } from "./crypto";
import { log } from "./http";
import { isRole, type Role } from "./roles";

/** The one Directory instance. Its traffic is sign-ins, page loads, socket connects and admin work. */
export const DIRECTORY_NAME = "global";

/** Sessions: 12 h idle, 7 days absolute. */
export const SESSION_IDLE_MS = 12 * 3600_000;
export const SESSION_ABSOLUTE_MS = 7 * 24 * 3600_000;
/** Last-seen is written at most this often per session. */
const TOUCH_EVERY_MS = 5 * 60_000;
/** A login (state + nonce + PKCE verifier) must complete within this. */
export const LOGIN_TTL_MS = 10 * 60_000;
/** Audit rows kept (oldest dropped). */
const AUDIT_KEEP = 50_000;

export const SHOW_ID_RE = /^[A-Za-z0-9_-]{3,64}$/;
const EMAIL_RE = /^[^\s@<>"']{1,64}@[^\s@<>"']{1,255}$/;
const MAX_NAME = 64;
const MAX_SHOWS_PER_ACCOUNT = 200;

// Close codes sent to live show sockets by the Directory. 4401 and 4403 are fatal for the remote
// pages (no auto-reconnect); 4005 is not, so a page reconnects and picks up its new role.
export const CLOSE_SIGNED_OUT = 4401;
export const CLOSE_ACCESS_REVOKED = 4403;
export const CLOSE_ACCESS_CHANGED = 4005;

// ---- Types ----

export type Actor = { id: string; email: string };

export type AccountView = {
  id: string;
  email: string;
  name: string;
  role: Role;
  shows: string[] | null; // null = every show
  admin: boolean;
  status: "active" | "suspended";
  createdAt: number;
  lastSignInAt: number | null;
  bound: boolean; // a Google account has signed in and is bound to this entry
};

export type SessionView = { account: AccountView; csrf: string; expiresAt: number };

export type SignInResult = { ok: true; account: AccountView } | { ok: false; reason: string };

export type AuditEntry = {
  kind: string;
  outcome?: "ok" | "denied" | "failed";
  actorId?: string | null;
  actor?: string | null;
  role?: string | null;
  showId?: string | null;
  target?: string | null;
  detail?: string | null;
};

export type AuditRow = AuditEntry & { id: number; at: number };

export type ShowRow = { id: string; name: string; createdAt: number; createdBy: string | null };

export type InviteIndexRow = {
  id: string;
  showId: string;
  role: string;
  name: string;
  createdAt: number;
  expiresAt: number;
  revokedAt: number | null;
  createdBy: string | null;
};

type AccountRow = {
  id: string;
  email: string;
  google_sub: string | null;
  name: string;
  role: string;
  shows: string | null;
  is_admin: number;
  status: string;
  created_at: number;
  last_sign_in_at: number | null;
};

type Fail = { ok: false; error: string; status?: number };
type Ok<T> = { ok: true } & T;

function fail(error: string, status = 400): Fail {
  return { ok: false, error, status };
}

function toView(r: AccountRow): AccountView {
  return {
    id: r.id,
    email: r.email,
    name: r.name,
    role: isRole(r.role) ? r.role : "producer",
    shows: r.shows === null ? null : (JSON.parse(r.shows) as string[]),
    admin: r.is_admin === 1,
    status: r.status === "suspended" ? "suspended" : "active",
    createdAt: r.created_at,
    lastSignInAt: r.last_sign_in_at,
    bound: r.google_sub !== null,
  };
}

export function cleanName(value: unknown, allowEmpty = false): string | null {
  if (typeof value !== "string") return allowEmpty && value === undefined ? "" : null;
  const v = value.replace(/[\u0000-\u001f\u007f]/g, "").replace(/\s+/g, " ").trim();
  if (v.length > MAX_NAME) return null;
  if (v.length === 0 && !allowEmpty) return null;
  return v;
}

export function cleanEmail(value: unknown): string | null {
  if (typeof value !== "string") return null;
  const v = value.trim().toLowerCase();
  return EMAIL_RE.test(v) ? v : null;
}

/** undefined = leave alone; null = every show; array = allow-list. Returns "bad" on invalid input. */
function cleanShows(value: unknown): string[] | null | undefined | "bad" {
  if (value === undefined) return undefined;
  if (value === null) return null;
  if (!Array.isArray(value) || value.length > MAX_SHOWS_PER_ACCOUNT) return "bad";
  const out: string[] = [];
  for (const s of value) {
    if (typeof s !== "string" || !SHOW_ID_RE.test(s)) return "bad";
    if (!out.includes(s)) out.push(s);
  }
  return out;
}

export function accountMayUseShow(account: AccountView, showId: string): boolean {
  return account.shows === null || account.shows.includes(showId);
}

/** Display name the crew and CVP see for an account. */
export function displayName(account: AccountView): string {
  return account.name || account.email;
}

/**
 * Global directory: accounts, sessions, pending logins, shows, the invites index and the audit log.
 * Everything is in SQLite; nothing important lives only in memory.
 */
export class Directory extends DurableObject<Env> {
  private auditInserts = 0;

  constructor(ctx: DurableObjectState, env: Env) {
    super(ctx, env);
    ctx.storage.sql.exec(`
      CREATE TABLE IF NOT EXISTS accounts (
        id TEXT PRIMARY KEY,
        email TEXT NOT NULL UNIQUE,
        google_sub TEXT UNIQUE,
        name TEXT NOT NULL DEFAULT '',
        role TEXT NOT NULL,
        shows TEXT,
        is_admin INTEGER NOT NULL DEFAULT 0,
        status TEXT NOT NULL DEFAULT 'active',
        created_at INTEGER NOT NULL,
        created_by TEXT,
        last_sign_in_at INTEGER
      );
      CREATE TABLE IF NOT EXISTS sessions (
        id_hash TEXT PRIMARY KEY,
        account_id TEXT NOT NULL,
        csrf TEXT NOT NULL,
        created_at INTEGER NOT NULL,
        last_seen_at INTEGER NOT NULL,
        expires_at INTEGER NOT NULL
      );
      CREATE INDEX IF NOT EXISTS sessions_by_account ON sessions(account_id);
      CREATE TABLE IF NOT EXISTS login_states (
        state_hash TEXT PRIMARY KEY,
        verifier TEXT NOT NULL,
        nonce TEXT NOT NULL,
        return_to TEXT NOT NULL,
        expires_at INTEGER NOT NULL
      );
      CREATE TABLE IF NOT EXISTS shows (
        id TEXT PRIMARY KEY,
        name TEXT NOT NULL,
        created_at INTEGER NOT NULL,
        created_by TEXT
      );
      CREATE TABLE IF NOT EXISTS invites (
        id TEXT PRIMARY KEY,
        show_id TEXT NOT NULL,
        role TEXT NOT NULL,
        name TEXT NOT NULL,
        created_at INTEGER NOT NULL,
        expires_at INTEGER NOT NULL,
        revoked_at INTEGER,
        created_by TEXT
      );
      CREATE TABLE IF NOT EXISTS audit (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        at INTEGER NOT NULL,
        kind TEXT NOT NULL,
        outcome TEXT NOT NULL DEFAULT 'ok',
        actor_id TEXT,
        actor TEXT,
        role TEXT,
        show_id TEXT,
        target TEXT,
        detail TEXT
      );
    `);
  }

  // ---- helpers ----

  private sql<T extends Record<string, SqlStorageValue>>(query: string, ...bindings: unknown[]): T[] {
    return this.ctx.storage.sql.exec<T>(query, ...bindings).toArray();
  }

  private accountById(id: string): AccountRow | undefined {
    return this.sql<AccountRow>("SELECT * FROM accounts WHERE id = ?", id)[0];
  }

  private activeAdminCount(): number {
    return this.sql<{ n: number }>("SELECT COUNT(*) AS n FROM accounts WHERE is_admin = 1 AND status = 'active'")[0].n;
  }

  private showIds(): string[] {
    return this.sql<{ id: string }>("SELECT id FROM shows").map((r) => r.id);
  }

  /** Closes live show sockets carrying `tag` on every show. Returns how many closed. */
  private async closeSockets(tag: string, code: number, reason: string): Promise<number> {
    const counts = await Promise.all(
      this.showIds().map((id) =>
        this.env.SHOW_ROOM.getByName(id)
          .closeTagged(tag, code, reason)
          .catch((err: unknown) => {
            log("close-sockets-failed", { showId: id, message: err instanceof Error ? err.message : String(err) });
            return 0;
          }),
      ),
    );
    return counts.reduce((a, b) => a + b, 0);
  }

  // ---- audit ----

  audit(entry: AuditEntry): void {
    this.ctx.storage.sql.exec(
      "INSERT INTO audit (at, kind, outcome, actor_id, actor, role, show_id, target, detail) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
      Date.now(),
      entry.kind,
      entry.outcome ?? "ok",
      entry.actorId ?? null,
      entry.actor ?? null,
      entry.role ?? null,
      entry.showId ?? null,
      entry.target ?? null,
      entry.detail ?? null,
    );
    if (++this.auditInserts % 500 === 0) {
      this.ctx.storage.sql.exec("DELETE FROM audit WHERE id <= (SELECT MAX(id) FROM audit) - ?", AUDIT_KEEP);
    }
  }

  listAudit(before: number | null, limit: number): { entries: AuditRow[]; nextBefore: number | null } {
    const n = Math.max(1, Math.min(200, Math.floor(limit) || 50));
    const rows = this.sql<{
      id: number;
      at: number;
      kind: string;
      outcome: string;
      actor_id: string | null;
      actor: string | null;
      role: string | null;
      show_id: string | null;
      target: string | null;
      detail: string | null;
    }>(
      `SELECT * FROM audit ${before ? "WHERE id < ?" : ""} ORDER BY id DESC LIMIT ?`,
      ...(before ? [before, n + 1] : [n + 1]),
    );
    const more = rows.length > n;
    const entries = rows.slice(0, n).map((r) => ({
      id: r.id,
      at: r.at,
      kind: r.kind,
      outcome: r.outcome as AuditEntry["outcome"],
      actorId: r.actor_id,
      actor: r.actor,
      role: r.role,
      showId: r.show_id,
      target: r.target,
      detail: r.detail,
    }));
    return { entries, nextBefore: more ? entries[entries.length - 1].id : null };
  }

  // ---- login (OIDC state) ----

  saveLoginState(stateHash: string, verifier: string, nonce: string, returnTo: string): void {
    const now = Date.now();
    this.ctx.storage.sql.exec("DELETE FROM login_states WHERE expires_at <= ?", now);
    this.ctx.storage.sql.exec(
      "INSERT INTO login_states (state_hash, verifier, nonce, return_to, expires_at) VALUES (?, ?, ?, ?, ?)",
      stateHash,
      verifier,
      nonce,
      returnTo,
      now + LOGIN_TTL_MS,
    );
  }

  /** Single use: the state row is deleted whether or not it is still valid. */
  takeLoginState(stateHash: string): { verifier: string; nonce: string; returnTo: string } | null {
    const row = this.sql<{ verifier: string; nonce: string; return_to: string; expires_at: number }>(
      "SELECT verifier, nonce, return_to, expires_at FROM login_states WHERE state_hash = ?",
      stateHash,
    )[0];
    this.ctx.storage.sql.exec("DELETE FROM login_states WHERE state_hash = ?", stateHash);
    if (!row || row.expires_at <= Date.now()) return null;
    return { verifier: row.verifier, nonce: row.nonce, returnTo: row.return_to };
  }

  /**
   * Called only with a verified Google identity. Matches on the bound Google `sub` first; an
   * authorized email binds its `sub` on first sign-in. Creates the session on success.
   */
  completeSignIn(p: { sub: string; email: string; name: string; sessionHash: string; csrf: string; bootstrap: string[] }): SignInResult {
    const now = Date.now();
    let row = this.sql<AccountRow>("SELECT * FROM accounts WHERE google_sub = ?", p.sub)[0];
    const denied = (reason: string, accountId: string | null = null): SignInResult => {
      this.audit({ kind: "sign-in", outcome: "denied", actorId: accountId, actor: p.email, detail: reason });
      return { ok: false, reason };
    };

    if (!row) {
      const byEmail = this.sql<AccountRow>("SELECT * FROM accounts WHERE email = ?", p.email)[0];
      if (byEmail) {
        // The email is authorized but bound to a different Google account: refuse.
        if (byEmail.google_sub !== null) return denied("sub-mismatch", byEmail.id);
        this.ctx.storage.sql.exec("UPDATE accounts SET google_sub = ? WHERE id = ?", p.sub, byEmail.id);
        row = { ...byEmail, google_sub: p.sub };
        this.audit({ kind: "account.bind", actorId: byEmail.id, actor: p.email, target: byEmail.id });
      } else if (p.bootstrap.includes(p.email)) {
        const id = randomToken(9);
        this.ctx.storage.sql.exec(
          `INSERT INTO accounts (id, email, google_sub, name, role, shows, is_admin, status, created_at, created_by)
           VALUES (?, ?, ?, ?, 'producer', NULL, 1, 'active', ?, 'bootstrap')`,
          id,
          p.email,
          p.sub,
          cleanName(p.name, true) ?? "",
          now,
        );
        row = this.accountById(id) as AccountRow;
        this.audit({ kind: "account.bootstrap-admin", actorId: id, actor: p.email, target: id });
      } else {
        return denied("not-authorized");
      }
    }

    if (row.status !== "active") return denied("suspended", row.id);

    const name = cleanName(p.name, true);
    this.ctx.storage.sql.exec(
      "UPDATE accounts SET last_sign_in_at = ?, name = CASE WHEN name = '' AND ? <> '' THEN ? ELSE name END WHERE id = ?",
      now,
      name ?? "",
      name ?? "",
      row.id,
    );
    this.ctx.storage.sql.exec(
      "INSERT INTO sessions (id_hash, account_id, csrf, created_at, last_seen_at, expires_at) VALUES (?, ?, ?, ?, ?, ?)",
      p.sessionHash,
      row.id,
      p.csrf,
      now,
      now,
      now + SESSION_ABSOLUTE_MS,
    );
    this.audit({ kind: "sign-in", actorId: row.id, actor: row.email });
    return { ok: true, account: toView(this.accountById(row.id) as AccountRow) };
  }

  recordSignInFailure(reason: string): void {
    this.audit({ kind: "sign-in", outcome: "failed", detail: reason });
  }

  // ---- sessions ----

  getSession(sessionHash: string): SessionView | null {
    const now = Date.now();
    const s = this.sql<{ account_id: string; csrf: string; last_seen_at: number; expires_at: number }>(
      "SELECT account_id, csrf, last_seen_at, expires_at FROM sessions WHERE id_hash = ?",
      sessionHash,
    )[0];
    if (!s) return null;
    if (s.expires_at <= now || s.last_seen_at + SESSION_IDLE_MS <= now) {
      this.ctx.storage.sql.exec("DELETE FROM sessions WHERE id_hash = ?", sessionHash);
      return null;
    }
    const row = this.accountById(s.account_id);
    if (!row || row.status !== "active") {
      this.ctx.storage.sql.exec("DELETE FROM sessions WHERE id_hash = ?", sessionHash);
      return null;
    }
    if (now - s.last_seen_at > TOUCH_EVERY_MS) {
      this.ctx.storage.sql.exec("UPDATE sessions SET last_seen_at = ? WHERE id_hash = ?", now, sessionHash);
    }
    return { account: toView(row), csrf: s.csrf, expiresAt: s.expires_at };
  }

  /** Logout: deletes the session and closes the show sockets it opened. */
  async endSession(sessionHash: string, socketTag: string): Promise<boolean> {
    const s = this.sql<{ account_id: string }>("SELECT account_id FROM sessions WHERE id_hash = ?", sessionHash)[0];
    this.ctx.storage.sql.exec("DELETE FROM sessions WHERE id_hash = ?", sessionHash);
    if (!s) return false;
    const row = this.accountById(s.account_id);
    this.audit({ kind: "sign-out", actorId: s.account_id, actor: row?.email ?? null });
    await this.closeSockets(socketTag, CLOSE_SIGNED_OUT, "signed-out");
    return true;
  }

  // ---- accounts (admin) ----

  listAccounts(): AccountView[] {
    return this.sql<AccountRow>("SELECT * FROM accounts ORDER BY email").map(toView);
  }

  addAccount(actor: Actor, input: { email?: unknown; role?: unknown; shows?: unknown; admin?: unknown; name?: unknown }): Ok<{ account: AccountView }> | Fail {
    const email = cleanEmail(input.email);
    if (!email) return fail("bad-email");
    if (!isRole(input.role)) return fail("bad-role");
    const shows = cleanShows(input.shows);
    if (shows === "bad") return fail("bad-shows");
    const name = cleanName(input.name, true);
    if (name === null) return fail("bad-name");
    if (this.sql("SELECT id FROM accounts WHERE email = ?", email).length > 0) return fail("exists", 409);
    const id = randomToken(9);
    this.ctx.storage.sql.exec(
      `INSERT INTO accounts (id, email, google_sub, name, role, shows, is_admin, status, created_at, created_by)
       VALUES (?, ?, NULL, ?, ?, ?, ?, 'active', ?, ?)`,
      id,
      email,
      name,
      input.role,
      shows === undefined || shows === null ? null : JSON.stringify(shows),
      input.admin === true ? 1 : 0,
      Date.now(),
      actor.id,
    );
    this.audit({
      kind: "account.add",
      actorId: actor.id,
      actor: actor.email,
      target: email,
      role: input.role,
      detail: JSON.stringify({ shows: shows ?? null, admin: input.admin === true }),
    });
    return { ok: true, account: toView(this.accountById(id) as AccountRow) };
  }

  async updateAccount(
    actor: Actor,
    id: string,
    patch: { role?: unknown; shows?: unknown; admin?: unknown; status?: unknown; name?: unknown },
  ): Promise<Ok<{ account: AccountView; closedSockets: number }> | Fail> {
    const row = this.accountById(id);
    if (!row) return fail("not-found", 404);
    const sets: string[] = [];
    const vals: unknown[] = [];
    const changes: Record<string, unknown> = {};

    if (patch.role !== undefined) {
      if (!isRole(patch.role)) return fail("bad-role");
      if (patch.role !== row.role) {
        sets.push("role = ?");
        vals.push(patch.role);
        changes.role = patch.role;
      }
    }
    const shows = cleanShows(patch.shows);
    if (shows === "bad") return fail("bad-shows");
    if (shows !== undefined) {
      const v = shows === null ? null : JSON.stringify(shows);
      if (v !== row.shows) {
        sets.push("shows = ?");
        vals.push(v);
        changes.shows = shows;
      }
    }
    if (patch.name !== undefined) {
      const name = cleanName(patch.name, true);
      if (name === null) return fail("bad-name");
      if (name !== row.name) {
        sets.push("name = ?");
        vals.push(name);
        changes.name = name;
      }
    }
    if (patch.admin !== undefined) {
      if (typeof patch.admin !== "boolean") return fail("bad-admin");
      const now = row.is_admin === 1;
      if (patch.admin !== now) {
        if (!patch.admin && id === actor.id) return fail("cannot-demote-self", 409);
        if (!patch.admin && row.status === "active" && this.activeAdminCount() <= 1) return fail("last-admin", 409);
        sets.push("is_admin = ?");
        vals.push(patch.admin ? 1 : 0);
        changes.admin = patch.admin;
      }
    }
    if (patch.status !== undefined) {
      if (patch.status !== "active" && patch.status !== "suspended") return fail("bad-status");
      if (patch.status !== row.status) {
        if (patch.status === "suspended" && id === actor.id) return fail("cannot-suspend-self", 409);
        if (patch.status === "suspended" && row.is_admin === 1 && this.activeAdminCount() <= 1) return fail("last-admin", 409);
        sets.push("status = ?");
        vals.push(patch.status);
        changes.status = patch.status;
      }
    }
    if (sets.length === 0) return { ok: true, account: toView(row), closedSockets: 0 };

    this.ctx.storage.sql.exec(`UPDATE accounts SET ${sets.join(", ")} WHERE id = ?`, ...vals, id);
    let closedSockets = 0;
    if (changes.status === "suspended") {
      // Persist first: sessions are gone before any socket is told.
      this.ctx.storage.sql.exec("DELETE FROM sessions WHERE account_id = ?", id);
      closedSockets = await this.closeSockets(`acct:${id}`, CLOSE_ACCESS_REVOKED, "account-suspended");
    } else if (changes.role !== undefined || changes.shows !== undefined || changes.name !== undefined) {
      // Live sockets carry the old role / allow-list: make them reconnect and re-authorize.
      closedSockets = await this.closeSockets(`acct:${id}`, CLOSE_ACCESS_CHANGED, "access-changed");
    }
    this.audit({ kind: "account.update", actorId: actor.id, actor: actor.email, target: row.email, detail: JSON.stringify(changes) });
    return { ok: true, account: toView(this.accountById(id) as AccountRow), closedSockets };
  }

  async removeAccount(actor: Actor, id: string): Promise<Ok<{ closedSockets: number }> | Fail> {
    const row = this.accountById(id);
    if (!row) return fail("not-found", 404);
    if (id === actor.id) return fail("cannot-remove-self", 409);
    if (row.is_admin === 1 && row.status === "active" && this.activeAdminCount() <= 1) return fail("last-admin", 409);
    this.ctx.storage.sql.exec("DELETE FROM sessions WHERE account_id = ?", id);
    this.ctx.storage.sql.exec("DELETE FROM accounts WHERE id = ?", id);
    const closedSockets = await this.closeSockets(`acct:${id}`, CLOSE_ACCESS_REVOKED, "account-removed");
    this.audit({ kind: "account.remove", actorId: actor.id, actor: actor.email, target: row.email });
    return { ok: true, closedSockets };
  }

  // ---- shows ----

  listShows(): ShowRow[] {
    return this.sql<{ id: string; name: string; created_at: number; created_by: string | null }>(
      "SELECT id, name, created_at, created_by FROM shows ORDER BY name, id",
    ).map((r) => ({ id: r.id, name: r.name, createdAt: r.created_at, createdBy: r.created_by }));
  }

  hasShow(id: string): boolean {
    return this.sql("SELECT id FROM shows WHERE id = ?", id).length > 0;
  }

  /** Records a show provisioned through the ADMIN_TOKEN endpoint so the admin page and sign-in see it. */
  registerShow(id: string): void {
    if (!SHOW_ID_RE.test(id)) return;
    this.ctx.storage.sql.exec("INSERT OR IGNORE INTO shows (id, name, created_at, created_by) VALUES (?, ?, ?, 'admin-token')", id, id, Date.now());
  }

  async createShow(actor: Actor, idIn: unknown, nameIn: unknown): Promise<Ok<{ showId: string; name: string; showSecret: string }> | Fail> {
    if (typeof idIn !== "string" || !SHOW_ID_RE.test(idIn)) return fail("bad-show-id");
    const name = nameIn === undefined || nameIn === "" ? idIn : cleanName(nameIn);
    if (!name) return fail("bad-name");
    if (this.hasShow(idIn)) return fail("exists", 409);
    const secret = await this.env.SHOW_ROOM.getByName(idIn).provisionSecret(false);
    if (secret === null) {
      // Provisioned earlier through the ADMIN_TOKEN endpoint: adopt it, but its secret is not ours to show.
      this.registerShow(idIn);
      return fail("already-provisioned-rotate-to-get-a-secret", 409);
    }
    this.ctx.storage.sql.exec("INSERT INTO shows (id, name, created_at, created_by) VALUES (?, ?, ?, ?)", idIn, name, Date.now(), actor.id);
    this.audit({ kind: "show.create", actorId: actor.id, actor: actor.email, showId: idIn, target: name });
    return { ok: true, showId: idIn, name, showSecret: secret };
  }

  async rotateShowSecret(actor: Actor, showId: string): Promise<Ok<{ showId: string; showSecret: string }> | Fail> {
    if (!this.hasShow(showId)) return fail("not-found", 404);
    const secret = await this.env.SHOW_ROOM.getByName(showId).provisionSecret(true);
    if (secret === null) return fail("rotate-failed", 500);
    this.audit({ kind: "show.rotate-secret", actorId: actor.id, actor: actor.email, showId });
    return { ok: true, showId, showSecret: secret };
  }

  async kick(actor: Actor, showId: string, connId: unknown): Promise<Ok<{ kicked: boolean }> | Fail> {
    if (!this.hasShow(showId)) return fail("not-found", 404);
    if (typeof connId !== "string" || !/^[A-Za-z0-9_-]{1,32}$/.test(connId)) return fail("bad-conn");
    const who = await this.env.SHOW_ROOM.getByName(showId).kick(connId);
    if (!who) return fail("not-connected", 404);
    this.audit({ kind: "show.kick", actorId: actor.id, actor: actor.email, showId, target: `${who.name} (${who.role})` });
    return { ok: true, kicked: true };
  }

  // ---- invites (index; tokens live hashed in each ShowRoom) ----

  async mintInvite(
    actor: Actor,
    input: { showId?: unknown; role?: unknown; name?: unknown; ttlHours?: unknown },
  ): Promise<Ok<{ invite: InviteIndexRow; token: string }> | Fail> {
    if (typeof input.showId !== "string" || !this.hasShow(input.showId)) return fail("bad-show");
    if (!isRole(input.role)) return fail("bad-role");
    const name = cleanName(input.name);
    if (!name) return fail("bad-name");
    const ttl = input.ttlHours === undefined ? undefined : input.ttlHours;
    const minted = await this.env.SHOW_ROOM.getByName(input.showId).mintInviteFor(input.role, name, ttl);
    if (!minted.ok) return fail(minted.error);
    const row: InviteIndexRow = {
      id: minted.id,
      showId: input.showId,
      role: input.role,
      name,
      createdAt: minted.createdAt,
      expiresAt: minted.expiresAt,
      revokedAt: null,
      createdBy: actor.id,
    };
    this.ctx.storage.sql.exec(
      "INSERT INTO invites (id, show_id, role, name, created_at, expires_at, revoked_at, created_by) VALUES (?, ?, ?, ?, ?, ?, NULL, ?)",
      row.id,
      row.showId,
      row.role,
      row.name,
      row.createdAt,
      row.expiresAt,
      actor.id,
    );
    this.audit({ kind: "invite.mint", actorId: actor.id, actor: actor.email, showId: row.showId, role: row.role, target: `${name} (${row.id})` });
    return { ok: true, invite: row, token: minted.token };
  }

  listInvites(): InviteIndexRow[] {
    return this.sql<{
      id: string;
      show_id: string;
      role: string;
      name: string;
      created_at: number;
      expires_at: number;
      revoked_at: number | null;
      created_by: string | null;
    }>("SELECT * FROM invites ORDER BY created_at DESC LIMIT 500").map((r) => ({
      id: r.id,
      showId: r.show_id,
      role: r.role,
      name: r.name,
      createdAt: r.created_at,
      expiresAt: r.expires_at,
      revokedAt: r.revoked_at,
      createdBy: r.created_by,
    }));
  }

  async revokeInvite(actor: Actor, id: string): Promise<Ok<{ closedSockets: number }> | Fail> {
    const row = this.sql<{ show_id: string; name: string }>("SELECT show_id, name FROM invites WHERE id = ?", id)[0];
    if (!row) return fail("not-found", 404);
    this.ctx.storage.sql.exec("UPDATE invites SET revoked_at = COALESCE(revoked_at, ?) WHERE id = ?", Date.now(), id);
    const closedSockets = await this.env.SHOW_ROOM.getByName(row.show_id).revokeInviteById(id);
    this.audit({ kind: "invite.revoke", actorId: actor.id, actor: actor.email, showId: row.show_id, target: `${row.name} (${id})` });
    return { ok: true, closedSockets: closedSockets ?? 0 };
  }
}
