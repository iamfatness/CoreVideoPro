// A fake Google and a fake Microsoft for the sign-in tests (generalised from the remote gateway's
// FakeGoogle): real RSA keys per provider, each provider's JWKS endpoint, and token endpoints that
// check the client id, client secret, PKCE verifier and redirect URI. Served by spying on the global
// fetch the Worker uses. None of the ids or secrets here is real.
import { env } from "cloudflare:test";
import { vi } from "vitest";
import { base64url, pkceChallenge } from "../src/lib/crypto";
import { PROVIDERS, type ProviderId } from "../src/auth/providers";
import { mg, ORIGIN } from "./helpers";

export const CLIENT_IDS: Record<ProviderId, string> = {
  google: "test-google-client.apps.googleusercontent.com",
  microsoft: "11111111-2222-4333-8444-555555555555",
};

/** BOOTSTRAP_OWNER_EMAIL in vitest.config.ts, as a provider reports it (the config has spaces and capitals). */
export const BOOTSTRAP_EMAIL = "owner@example.com";

const enc = new TextEncoder();
const RSA = { name: "RSASSA-PKCS1-v1_5", modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: "SHA-256" };

type Claims = Record<string, unknown>;
type Issued = { provider: ProviderId; idToken: string; challenge: string };

let ipCounter = 0;
/** A fresh client IP per sign-in, so the auth rate limiter only trips where a test wants it to. */
export function freshIp(): string {
  ipCounter += 1;
  return `198.51.${Math.floor(ipCounter / 250) % 250}.${ipCounter % 250}`;
}

/** A random lower-case GUID (Microsoft tid / oid). */
export function guid(): string {
  return crypto.randomUUID();
}

export class FakeIdp {
  kid: Record<ProviderId, string> = { google: `g-${crypto.randomUUID()}`, microsoft: `m-${crypto.randomUUID()}` };
  keys!: Record<ProviderId, CryptoKeyPair>;
  /** A key no provider publishes (bad signature tests). */
  otherKeys!: CryptoKeyPair;
  private publicJwk!: Record<ProviderId, JsonWebKey>;
  private codes = new Map<string, Issued>();
  tokenCalls = 0;

  async init(): Promise<this> {
    const gen = async () => (await crypto.subtle.generateKey(RSA, true, ["sign", "verify"])) as CryptoKeyPair;
    this.keys = { google: await gen(), microsoft: await gen() };
    this.otherKeys = await gen();
    this.publicJwk = {
      google: (await crypto.subtle.exportKey("jwk", this.keys.google.publicKey)) as JsonWebKey,
      microsoft: (await crypto.subtle.exportKey("jwk", this.keys.microsoft.publicKey)) as JsonWebKey,
    };
    return this;
  }

  install(): void {
    const real = globalThis.fetch;
    vi.spyOn(globalThis, "fetch").mockImplementation(async (input: RequestInfo | URL, init?: RequestInit) => {
      const req = new Request(input, init);
      for (const p of ["google", "microsoft"] as const) {
        if (req.url === PROVIDERS[p].jwksUrl) {
          return Response.json(
            { keys: [{ ...this.publicJwk[p], kid: this.kid[p], alg: "RS256", use: "sig" }] },
            { headers: { "cache-control": "public, max-age=3600" } },
          );
        }
        if (req.url === PROVIDERS[p].tokenUrl) return this.token(p, req);
      }
      return real(input, init);
    });
  }

  private async token(p: ProviderId, req: Request): Promise<Response> {
    this.tokenCalls++;
    const form = new URLSearchParams(await req.text());
    const issued = this.codes.get(form.get("code") ?? "");
    const secret = p === "google" ? env.GOOGLE_CLIENT_SECRET : env.MICROSOFT_CLIENT_SECRET;
    if (
      !issued ||
      issued.provider !== p ||
      form.get("client_id") !== CLIENT_IDS[p] ||
      form.get("client_secret") !== secret ||
      form.get("grant_type") !== "authorization_code"
    ) {
      return Response.json({ error: "invalid_grant" }, { status: 400 });
    }
    if ((await pkceChallenge(form.get("code_verifier") ?? "")) !== issued.challenge) {
      return Response.json({ error: "invalid_grant", error_description: "pkce" }, { status: 400 });
    }
    if (form.get("redirect_uri") !== `${ORIGIN}/auth/${p}/callback`) return Response.json({ error: "redirect_uri_mismatch" }, { status: 400 });
    this.codes.delete(form.get("code") as string);
    return Response.json({ access_token: "fake-access", id_token: issued.idToken, token_type: "Bearer", expires_in: 3599 });
  }

  async sign(p: ProviderId, claims: Claims, opts: { key?: CryptoKey; kid?: string } = {}): Promise<string> {
    const header = base64url(enc.encode(JSON.stringify({ alg: "RS256", kid: opts.kid ?? this.kid[p], typ: "JWT" })));
    const payload = base64url(enc.encode(JSON.stringify(claims)));
    const sig = await crypto.subtle.sign("RSASSA-PKCS1-v1_5", opts.key ?? this.keys[p].privateKey, enc.encode(`${header}.${payload}`));
    return `${header}.${payload}.${base64url(sig)}`;
  }

  issue(p: ProviderId, code: string, idToken: string, challenge: string): void {
    this.codes.set(code, { provider: p, idToken, challenge });
  }
}

let shared: Promise<FakeIdp> | null = null;
/** One FakeIdp per test file (module), initialised and installed on first use. */
export function sharedIdp(): Promise<FakeIdp> {
  shared ??= new FakeIdp().init().then((idp) => {
    idp.install();
    return idp;
  });
  return shared;
}

/**
 * Who signs in. Google: `sub`, `email`, `verified` (default true). Microsoft: `tid`, `oid`, and
 * `email` (sent as the `email` claim) or `username` (sent as `preferred_username`).
 */
export type Who = { sub?: string; tid?: string; oid?: string; email?: string; username?: string; name?: string; verified?: boolean };

let whoCounter = 0;
/** A new, unique identity for provider `p`. */
export function freshWho(p: ProviderId, label = "person"): Who {
  whoCounter += 1;
  const id = `${label}${whoCounter}-${Date.now().toString(36)}`;
  return p === "google" ? { sub: `gsub-${id}`, email: `${id}@example.com`, name: label } : { tid: guid(), oid: guid(), email: `${id}@example.com`, name: label };
}

/** Default ID token claims for `who`, as each provider sends them. */
export function claimsFor(p: ProviderId, who: Who, nonce: string): Claims {
  const now = Math.floor(Date.now() / 1000);
  if (p === "google") {
    return {
      iss: "https://accounts.google.com",
      azp: CLIENT_IDS.google,
      aud: CLIENT_IDS.google,
      sub: who.sub,
      email: who.email,
      email_verified: who.verified ?? true,
      name: who.name ?? "",
      nonce,
      iat: now,
      exp: now + 3600,
    };
  }
  const c: Claims = {
    ver: "2.0",
    iss: `https://login.microsoftonline.com/${who.tid}/v2.0`,
    aud: CLIENT_IDS.microsoft,
    tid: who.tid,
    oid: who.oid,
    sub: `pairwise-${who.oid}`,
    name: who.name ?? "",
    nonce,
    iat: now,
    nbf: now,
    exp: now + 3600,
  };
  if (who.email !== undefined) c.email = who.email;
  if (who.username !== undefined) c.preferred_username = who.username;
  return c;
}

export type SignInOutcome = {
  login: Response;
  res: Response;
  /** "__Host-cvm_session=<id>", ready for a Cookie header, or null when no session was set. */
  cookie: string | null;
  setCookies: string[];
  state: string | null;
};

/**
 * Full browser round trip: /auth/<p>/login -> (fake provider) -> /auth/<p>/callback.
 * `claims` override the ID token claims; `signWith` signs with another key (bad signature).
 */
export async function signIn(
  idp: FakeIdp,
  p: ProviderId,
  who: Who,
  opts: { claims?: Claims; signWith?: CryptoKey; ip?: string; next?: string; existingSession?: string; loginCookie?: string | null } = {},
): Promise<SignInOutcome> {
  const ip = opts.ip ?? freshIp();
  const login = await mg(`/auth/${p}/login${opts.next ? `?next=${encodeURIComponent(opts.next)}` : ""}`, { headers: { "cf-connecting-ip": ip } });
  if (login.status !== 302) return { login, res: login, cookie: null, setCookies: login.headers.getSetCookie(), state: null };
  const authUrl = new URL(login.headers.get("location") as string);
  const state = authUrl.searchParams.get("state") as string;
  const nonce = authUrl.searchParams.get("nonce") as string;
  const challenge = authUrl.searchParams.get("code_challenge") as string;

  const claims = { ...claimsFor(p, who, nonce), ...opts.claims };
  const code = `code-${crypto.randomUUID()}`;
  idp.issue(p, code, await idp.sign(p, claims, { key: opts.signWith }), challenge);

  const loginCookie = opts.loginCookie === undefined ? `__Host-cvm_login=${state}` : opts.loginCookie;
  const res = await mg(`/auth/${p}/callback?${new URLSearchParams({ code, state })}`, {
    headers: { cookie: [loginCookie, opts.existingSession].filter(Boolean).join("; "), "cf-connecting-ip": ip },
  });
  const setCookies = res.headers.getSetCookie();
  const session = setCookies.find((c) => c.startsWith("__Host-cvm_session=") && !c.includes("Max-Age=0"));
  return { login, res, cookie: session ? session.split(";")[0] : null, setCookies, state };
}

/** Signs in and fails the test if no session was created. */
export async function mustSignIn(idp: FakeIdp, p: ProviderId, who: Who): Promise<string> {
  const r = await signIn(idp, p, who);
  if (!r.cookie) throw new Error(`sign-in failed (${p}): ${r.res.status} ${await r.res.text()}`);
  return r.cookie;
}

export type Me = {
  person: { id: string; email: string | null; email_verified: boolean; name: string };
  platform_roles: string[];
  orgs: { id: string; name: string; org_role: string }[];
  current_org: string | null;
  acting: boolean;
  join_requests: unknown[];
  csrf: string;
};

/** GET /api/me for a session cookie (throws unless 200). */
export async function me(cookie: string): Promise<Me> {
  const res = await mg("/api/me", { headers: { cookie } });
  if (res.status !== 200) throw new Error(`/api/me: ${res.status}`);
  return (await res.json()) as Me;
}
