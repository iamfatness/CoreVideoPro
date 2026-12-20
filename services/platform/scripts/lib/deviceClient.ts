// The protocol half of the test device client (scripts/device-client.mjs): a machine key, DPoP
// proofs (RFC 9449, C3), device sign-in (R37, R38), refresh (R40), lease renewal (R41), sign-out
// (R42), the JWKS (R1) and the offline lease check (C2, through src/verify). No Node or Worker
// APIs: only fetch (passed in as `io`) and WebCrypto, so test/e2e.test.ts runs this same code in the
// Workers runtime against the Worker, and the script runs it in Node against a real server.
//
// Secrets: the state holds the private key (`key.d`), the refresh credential and the access token.
// Nothing here logs; errors carry only the HTTP status and the contract's `error` code.

import { jwkThumbprint, TokenError, verifyLease, type Jwks, type LeaseClaims } from "../../src/verify";

/** The machine's P-256 key pair as a private JWK (the public half is `kty`, `crv`, `x`, `y`). */
export type PrivateJwk = { kty: "EC"; crv: "P-256"; x: string; y: string; d: string };

export type Product = "pro" | "edge" | "volt-server";
export type Kind = "venue" | "cloud";

/** Everything the client keeps between runs (the script writes it to the state file). */
export type DeviceState = {
  /** Platform origin, no trailing slash; every DPoP `htu` is this plus the path. */
  base: string;
  /** Expected lease `iss` (C1, C2). */
  issuer: string;
  product: Product;
  machine_id: string;
  org: { id: string; name: string };
  show: { id: string; name: string; slug: string } | null;
  kind: Kind;
  key: PrivateJwk;
  access: string;
  refresh: string;
  lease: string;
};

/** Network and time, injected: real fetch and setTimeout in the script, the Worker in tests. */
export type ClientIo = {
  fetch(url: string, init?: RequestInit): Promise<Response>;
  sleep(ms: number): Promise<void>;
  /** Called whenever the state changes (a rotated refresh credential must be saved at once). */
  save?(state: DeviceState): void | Promise<void>;
};

export type DeviceCode = { device_code: string; user_code: string; verification_uri: string; verification_uri_complete: string; expires_in: number; interval: number };
export type LeaseAnswer = { lease: string; renew_after: string; expires: string; tier: "licensed" | "trial"; reason?: string };

export type LeaseCheck =
  | { valid: true; tier: LeaseClaims["tier"]; product: LeaseClaims["product"]; kind: LeaseClaims["kind"]; machine: string; org: string; expires: string; claims: LeaseClaims }
  | { valid: false; reason: string };

export const DEFAULT_ISSUER = "https://manage.corevideo.io";
const DEVICE_GRANT = "urn:ietf:params:oauth:grant-type:device_code";
const ES256 = { name: "ECDSA", hash: "SHA-256" } as const;
const enc = new TextEncoder();

/** A platform answer that was not the expected one: status and the contract's error code only. */
export class ClientError extends Error {
  readonly status: number;
  readonly code: string;
  constructor(status: number, code: string) {
    super(`${status} ${code}`);
    this.name = "ClientError";
    this.status = status;
    this.code = code;
  }
}

function b64u(bytes: ArrayBuffer | Uint8Array | string): string {
  const buf = typeof bytes === "string" ? enc.encode(bytes) : bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let bin = "";
  for (const b of buf) bin += String.fromCharCode(b);
  return btoa(bin).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

function publicOf(key: PrivateJwk): { kty: "EC"; crv: "P-256"; x: string; y: string } {
  return { kty: "EC", crv: "P-256", x: key.x, y: key.y };
}

/** Origin without a trailing slash. */
export function normaliseBase(base: string): string {
  const u = new URL(base);
  return u.origin;
}

/** A new P-256 machine key (extractable, so the script can keep it in its state file). */
export async function createMachineKey(): Promise<PrivateJwk> {
  const pair = (await crypto.subtle.generateKey({ name: "ECDSA", namedCurve: "P-256" }, true, ["sign", "verify"])) as CryptoKeyPair;
  const jwk = (await crypto.subtle.exportKey("jwk", pair.privateKey)) as JsonWebKey;
  return { kty: "EC", crv: "P-256", x: jwk.x as string, y: jwk.y as string, d: jwk.d as string };
}

/** RFC 7638 thumbprint of the key's public half (the `jkt` a lease must carry). */
export function thumbprint(key: PrivateJwk): Promise<string> {
  return jwkThumbprint(publicOf(key));
}

/** A DPoP proof (C3): header `typ`, `alg`, `jwk`; claims `jti`, `htm`, `htu`, `iat`, and `ath` with an access token. */
export async function dpopProof(key: PrivateJwk, method: string, url: string, accessToken?: string): Promise<string> {
  const priv = await crypto.subtle.importKey("jwk", { ...key, ext: true }, { name: "ECDSA", namedCurve: "P-256" }, false, ["sign"]);
  const header = { typ: "dpop+jwt", alg: "ES256", jwk: publicOf(key) };
  const payload: Record<string, unknown> = { jti: b64u(crypto.getRandomValues(new Uint8Array(16))), htm: method, htu: url, iat: Math.floor(Date.now() / 1000) };
  if (accessToken !== undefined) payload.ath = b64u(await crypto.subtle.digest("SHA-256", enc.encode(accessToken)));
  const input = `${b64u(JSON.stringify(header))}.${b64u(JSON.stringify(payload))}`;
  return `${input}.${b64u(await crypto.subtle.sign(ES256, priv, enc.encode(input)))}`;
}

type Sent = { status: number; body: Record<string, unknown> | null };

/** One machine request: a DPoP proof for exactly this method and URL, the access token when given, JSON for POST. */
async function send(io: ClientIo, key: PrivateJwk, base: string, method: "GET" | "POST", path: string, o: { body?: unknown; access?: string } = {}): Promise<Sent> {
  const url = base + path;
  const headers: Record<string, string> = { DPoP: await dpopProof(key, method, url, o.access) };
  if (o.access) headers.authorization = `DPoP ${o.access}`;
  if (method === "POST") headers["content-type"] = "application/json";
  const res = await io.fetch(url, { method, headers, body: method === "POST" && o.body !== undefined ? JSON.stringify(o.body) : undefined });
  const text = await res.text();
  let body: Record<string, unknown> | null = null;
  if (text) {
    try {
      body = JSON.parse(text) as Record<string, unknown>;
    } catch {
      body = null;
    }
  }
  return { status: res.status, body };
}

function fail(r: Sent): never {
  throw new ClientError(r.status, typeof r.body?.error === "string" ? r.body.error : "unexpected-answer");
}

/** R37: asks for a device code bound to `key`. */
export async function requestDeviceCode(io: ClientIo, base: string, key: PrivateJwk, input: { product: Product; name: string; os: string; kind_hint: Kind | null }): Promise<DeviceCode> {
  const r = await send(io, key, normaliseBase(base), "POST", "/api/device/code", { body: { product: input.product, machine: { name: input.name, os: input.os, kind_hint: input.kind_hint } } });
  if (r.status !== 200 || !r.body) fail(r);
  return r.body as unknown as DeviceCode;
}

/**
 * R38: polls (waiting `interval` before each poll, RFC 8628 3.4) until the code is approved, then
 * returns the new device state. `slow_down` adds 5 s; denied, expired or consumed codes throw.
 */
export async function pollForGrant(io: ClientIo, base: string, key: PrivateJwk, code: DeviceCode, o: { issuer?: string; product?: Product } = {}): Promise<DeviceState> {
  const origin = normaliseBase(base);
  let interval = code.interval;
  let waited = 0;
  for (;;) {
    if (waited > code.expires_in) throw new ClientError(400, "expired_token");
    await io.sleep(interval * 1000);
    waited += interval;
    const r = await send(io, key, origin, "POST", "/api/device/token", { body: { grant_type: DEVICE_GRANT, device_code: code.device_code } });
    if (r.status === 200 && r.body) {
      const g = r.body as Record<string, unknown>;
      const state: DeviceState = {
        base: origin,
        issuer: o.issuer ?? DEFAULT_ISSUER,
        product: o.product ?? "pro",
        machine_id: g.machine_id as string,
        org: g.org as DeviceState["org"],
        show: (g.show ?? null) as DeviceState["show"],
        kind: g.kind as Kind,
        key,
        access: g.access_token as string,
        refresh: g.refresh_token as string,
        lease: g.lease as string,
      };
      await io.save?.(state);
      return state;
    }
    const err = r.body?.error;
    if (err === "authorization_pending") continue;
    if (err === "slow_down") {
      interval += 5;
      continue;
    }
    fail(r);
  }
}

/** R40: spends the refresh credential for a new access token and a rotated credential (saved at once). */
export async function refresh(io: ClientIo, state: DeviceState): Promise<void> {
  const r = await send(io, state.key, state.base, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token: state.refresh } });
  if (r.status !== 200 || !r.body) fail(r);
  state.access = r.body.access_token as string;
  state.refresh = r.body.refresh_token as string;
  await io.save?.(state);
}

/** A machine call (R41-R43); on 401 `invalid_token` (access token expired) it refreshes once and retries. */
async function machineCall(io: ClientIo, state: DeviceState, method: "GET" | "POST", path: string, body?: unknown): Promise<Sent> {
  let r = await send(io, state.key, state.base, method, path, { access: state.access, body });
  if (r.status === 401 && r.body?.error === "invalid_token") {
    await refresh(io, state);
    r = await send(io, state.key, state.base, method, path, { access: state.access, body });
  }
  return r;
}

/** R41: renews the lease (a fresh one from now) and stores it. */
export async function renewLease(io: ClientIo, state: DeviceState): Promise<LeaseAnswer> {
  const r = await machineCall(io, state, "POST", "/api/machine/lease", {});
  if (r.status !== 200 || !r.body) fail(r);
  const answer = r.body as unknown as LeaseAnswer;
  state.lease = answer.lease;
  await io.save?.(state);
  return answer;
}

/** R42: signs the machine out (seat freed, refresh revoked). */
export async function signOut(io: ClientIo, state: DeviceState): Promise<void> {
  const r = await machineCall(io, state, "POST", "/api/machine/sign-out");
  if (r.status !== 204) fail(r);
}

/** R1: the platform JWKS (C4), to be cached for offline checks. */
export async function fetchJwks(io: ClientIo, base: string): Promise<Jwks> {
  const res = await io.fetch(`${normaliseBase(base)}/.well-known/jwks.json`, { method: "GET" });
  if (res.status !== 200) throw new ClientError(res.status, "jwks-unavailable");
  const jwks = (await res.json()) as Jwks;
  if (!jwks || !Array.isArray(jwks.keys)) throw new ClientError(res.status, "jwks-malformed");
  return jwks;
}

/** C2, offline: the saved lease against the cached JWKS, the state's issuer and this key's thumbprint. No network. */
export async function checkLease(state: DeviceState, jwks: Jwks, nowS: number): Promise<LeaseCheck> {
  let jkt: string;
  try {
    jkt = await thumbprint(state.key);
  } catch {
    return { valid: false, reason: "bad-state" };
  }
  try {
    const c = await verifyLease(state.lease, { jwks, issuer: state.issuer, nowS, jkt });
    return { valid: true, tier: c.tier, product: c.product, kind: c.kind, machine: c.machine, org: c.org, expires: new Date(c.expires * 1000).toISOString(), claims: c };
  } catch (e) {
    if (e instanceof TokenError) return { valid: false, reason: e.reason };
    return { valid: false, reason: "malformed" };
  }
}
