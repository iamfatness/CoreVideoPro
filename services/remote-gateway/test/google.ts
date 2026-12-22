// A fake Google for the OIDC tests: real RSA keys, a JWKS endpoint and a token endpoint that checks
// the PKCE verifier, served by spying on the global fetch the Worker uses.
import { vi } from "vitest";
import { base64url, pkceChallenge } from "../src/crypto";
import { GOOGLE_JWKS_URL, GOOGLE_TOKEN_URL } from "../src/oidc";
import { gw, Sock } from "./helpers";

export const CLIENT_ID = "test-client.apps.googleusercontent.com";
export const ORIGIN = "https://gateway.test";

const enc = new TextEncoder();
const RSA = { name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: "SHA-256" };

type Claims = Record<string, unknown>;
type Issued = { idToken: string; challenge: string };

let ipCounter = 0;
/** A fresh client IP per sign-in so the auth rate limiter only trips where a test wants it to. */
export function freshIp(): string {
  ipCounter += 1;
  return `198.51.${Math.floor(ipCounter / 250)}.${ipCounter % 250}`;
}

export class FakeGoogle {
  kid = `kid-${crypto.randomUUID()}`;
  keys!: CryptoKeyPair;
  otherKeys!: CryptoKeyPair;
  private publicJwk!: JsonWebKey;
  private codes = new Map<string, Issued>();
  tokenCalls = 0;

  async init(): Promise<this> {
    this.keys = (await crypto.subtle.generateKey(RSA, true, ["sign", "verify"])) as CryptoKeyPair;
    this.otherKeys = (await crypto.subtle.generateKey(RSA, true, ["sign", "verify"])) as CryptoKeyPair;
    this.publicJwk = (await crypto.subtle.exportKey("jwk", this.keys.publicKey)) as JsonWebKey;
    return this;
  }

  install(): void {
    const real = globalThis.fetch;
    vi.spyOn(globalThis, "fetch").mockImplementation(async (input: RequestInfo | URL, init?: RequestInit) => {
      const req = new Request(input, init);
      if (req.url === GOOGLE_JWKS_URL) {
        return Response.json(
          { keys: [{ ...this.publicJwk, kid: this.kid, alg: "RS256", use: "sig" }] },
          { headers: { "cache-control": "public, max-age=3600" } },
        );
      }
      if (req.url === GOOGLE_TOKEN_URL) {
        this.tokenCalls++;
        const form = new URLSearchParams(await req.text());
        const issued = this.codes.get(form.get("code") ?? "");
        if (!issued || form.get("client_id") !== CLIENT_ID || form.get("grant_type") !== "authorization_code") {
          return Response.json({ error: "invalid_grant" }, { status: 400 });
        }
        if ((await pkceChallenge(form.get("code_verifier") ?? "")) !== issued.challenge) {
          return Response.json({ error: "invalid_grant", error_description: "pkce" }, { status: 400 });
        }
        if (form.get("redirect_uri") !== `${ORIGIN}/auth/callback`) return Response.json({ error: "redirect_uri_mismatch" }, { status: 400 });
        this.codes.delete(form.get("code") as string);
        return Response.json({ access_token: "ya29.fake", id_token: issued.idToken, token_type: "Bearer", expires_in: 3599 });
      }
      return real(input, init);
    });
  }

  async sign(claims: Claims, opts: { key?: CryptoKey; kid?: string } = {}): Promise<string> {
    const header = base64url(enc.encode(JSON.stringify({ alg: "RS256", kid: opts.kid ?? this.kid, typ: "JWT" })));
    const payload = base64url(enc.encode(JSON.stringify(claims)));
    const sig = await crypto.subtle.sign("RSASSA-PKCS1-v1_5", opts.key ?? this.keys.privateKey, enc.encode(`${header}.${payload}`));
    return `${header}.${payload}.${base64url(sig)}`;
  }

  issue(code: string, idToken: string, challenge: string): void {
    this.codes.set(code, { idToken, challenge });
  }
}

export type SignInOutcome = {
  login: Response;
  res: Response;
  cookie: string | null; // "__Host-cvp_session=<id>" ready for a Cookie header
  setCookies: string[];
};

/**
 * Full browser round trip: /auth/login -> (fake Google) -> /auth/callback.
 * `claims` override the ID token claims; `signWith` signs with another key (bad signature).
 */
export async function signIn(
  google: FakeGoogle,
  who: { email: string; sub: string; name?: string },
  opts: { claims?: Claims; signWith?: CryptoKey; ip?: string; next?: string; existingSession?: string } = {},
): Promise<SignInOutcome> {
  const ip = opts.ip ?? freshIp();
  const login = await gw(`/auth/login${opts.next ? `?next=${encodeURIComponent(opts.next)}` : ""}`, { headers: { "cf-connecting-ip": ip } });
  if (login.status !== 302) return { login, res: login, cookie: null, setCookies: login.headers.getSetCookie() };
  const authUrl = new URL(login.headers.get("location") as string);
  const state = authUrl.searchParams.get("state") as string;
  const nonce = authUrl.searchParams.get("nonce") as string;
  const challenge = authUrl.searchParams.get("code_challenge") as string;

  const now = Math.floor(Date.now() / 1000);
  const claims: Claims = {
    iss: "https://accounts.google.com",
    azp: CLIENT_ID,
    aud: CLIENT_ID,
    sub: who.sub,
    email: who.email,
    email_verified: true,
    name: who.name ?? who.email.split("@")[0],
    nonce,
    iat: now,
    exp: now + 3600,
    ...opts.claims,
  };
  const code = `code-${crypto.randomUUID()}`;
  google.issue(code, await google.sign(claims, { key: opts.signWith }), challenge);

  const res = await gw(`/auth/callback?${new URLSearchParams({ code, state })}`, {
    headers: { cookie: [`__Host-cvp_login=${state}`, opts.existingSession].filter(Boolean).join("; "), "cf-connecting-ip": ip },
  });
  const setCookies = res.headers.getSetCookie();
  const session = setCookies.find((c) => c.startsWith("__Host-cvp_session=") && !c.includes("Max-Age=0"));
  return { login, res, cookie: session ? session.split(";")[0] : null, setCookies };
}

/** Signs in and fails the test if it did not work. */
export async function mustSignIn(google: FakeGoogle, who: { email: string; sub: string; name?: string }): Promise<string> {
  const r = await signIn(google, who);
  if (!r.cookie) throw new Error(`sign-in failed for ${who.email}: ${r.res.status} ${await r.res.text()}`);
  return r.cookie;
}

/** The session's CSRF token, read from the page the way admin.js does. */
export async function csrfOf(cookie: string): Promise<string> {
  const page = await (await gw("/", { headers: { cookie } })).text();
  const m = /name="csrf" value="([^"]+)"/.exec(page);
  if (!m) throw new Error("no csrf on landing page");
  return m[1];
}

export type Admin = { cookie: string; csrf: string };

export const BOSS = { email: "boss@example.com", sub: "google-sub-boss" };

/** The bootstrap admin (BOOTSTRAP_ADMIN_EMAILS in vitest.config.ts). */
export async function bossSession(google: FakeGoogle): Promise<Admin> {
  const cookie = await mustSignIn(google, BOSS);
  return { cookie, csrf: await csrfOf(cookie) };
}

/** Admin API call with the right Origin and CSRF token unless overridden. */
export function adminCall(admin: Admin, method: "GET" | "POST", path: string, body?: unknown, headers: Record<string, string> = {}): Promise<Response> {
  const h: Record<string, string> = { cookie: admin.cookie };
  if (method === "POST") {
    h.origin = ORIGIN;
    h["x-csrf-token"] = admin.csrf;
    if (body !== undefined) h["content-type"] = "application/json";
  }
  return gw(`/admin/api/${path}`, { method, headers: { ...h, ...headers }, body: body === undefined ? undefined : JSON.stringify(body) });
}

let personCounter = 0;
export function freshPerson(prefix = "crew"): { email: string; sub: string } {
  personCounter += 1;
  const id = `${prefix}${personCounter}-${Date.now().toString(36)}`;
  return { email: `${id}@example.com`, sub: `google-sub-${id}` };
}

/** Adds an account through the admin API and returns its id. */
export async function addPerson(admin: Admin, email: string, role: string, extra: Record<string, unknown> = {}): Promise<string> {
  const res = await adminCall(admin, "POST", "people", { email, role, ...extra });
  if (res.status !== 201) throw new Error(`add person failed: ${res.status} ${await res.text()}`);
  return ((await res.json()) as { account: { id: string } }).account.id;
}

/** Creates a show through the admin API; returns its CVP secret (shown once). */
export async function createShow(admin: Admin, id: string): Promise<string> {
  const res = await adminCall(admin, "POST", "shows", { id, name: `Show ${id}` });
  if (res.status !== 201) throw new Error(`create show failed: ${res.status} ${await res.text()}`);
  return ((await res.json()) as { showSecret: string }).showSecret;
}

/** Browser socket authenticated by the session cookie (same-origin page). */
export async function sessionSocket(showId: string, cookie: string | null, origin = ORIGIN): Promise<{ res: Response; sock?: Sock }> {
  const headers: Record<string, string> = { Upgrade: "websocket", origin };
  if (cookie) headers.cookie = cookie;
  const res = await gw(`/show/${showId}/client`, { headers });
  if (res.status !== 101 || !res.webSocket) return { res };
  return { res, sock: new Sock(res.webSocket) };
}

/** Audit rows, newest first. */
export async function auditRows(admin: Admin): Promise<Record<string, unknown>[]> {
  const res = await adminCall(admin, "GET", "audit?limit=200");
  return ((await res.json()) as { entries: Record<string, unknown>[] }).entries;
}
