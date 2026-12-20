// Machine routes (docs/reference/platform-api.md C7). OAuth-shaped answers (RFC 6749/8628 codes).
//
// R37 POST /api/device/code   dpop     {product, machine:{name, os, kind_hint}}   STRICT_LIMITER 10/IP
// R38 POST /api/device/token  dpop     {grant_type: device_code, device_code}    DEVICE_LIMITER 30/device code + MACHINE_IP_LIMITER 120/IP
// R39 POST /api/machine/enrol dpop     {enrolment_token, machine:{name, os, kind_hint}} STRICT_LIMITER 10/IP
// R40 POST /api/machine/token dpop     {grant_type: refresh_token, refresh_token} MACHINE_LIMITER 30/machine key + MACHINE_IP_LIMITER 120/IP
//
// Per-IP keys are ipLimitKey (IPv4 address, IPv6 /64).
// R43 GET  /api/machine/me    machine                                             MACHINE_LIMITER 30/machine (guard)
//
// The org is never taken from the request: R38, R39 and R40 reach it through the code, token or credential
// bound to the presenting key, R43 through the verified access token. A key other than the one a
// code or credential is bound to is 401 invalid_dpop_proof (with a Date header) and spends nothing.

import { publicOrigin } from "../auth/session";
import { sha256Hex } from "../lib/crypto";
import { ipLimitKey, json, readJson } from "../lib/http";
import { overLimit } from "../lib/ratelimit";
import type { Ctx, RouteDef } from "../router";
import { invalidDpop } from "../tokens/checkDpop";
import { signingKeysOr503 } from "../tokens/keys";
import { DEVICE_CODE_TTL_S, parseDeviceInput, parseMachineInfo, pollToken, POLL_INTERVAL_S, startDevice } from "./device";
import { enrol } from "./enrolment";
import { dpopOf, machineOf, rateLimited } from "./guard";
import { liveLease } from "../leases/leases";
import { isoTime } from "../lib/http";
import { machineAccessToken, machineInOrg, showOf } from "./machines";
import { rotate } from "./refresh";

export const DEVICE_GRANT_TYPE = "urn:ietf:params:oauth:grant-type:device_code";

function oauthError(error: string, status = 400): Response {
  return json({ error }, status);
}

/** The grant body: 400 invalid_request when unreadable or missing a field, unsupported_grant_type for another grant. */
async function grantBody(ctx: Ctx, grant_type: string, field: string): Promise<string | Response> {
  const body = await readJson(ctx.req);
  if (!body || typeof body.grant_type !== "string") return oauthError("invalid_request");
  if (body.grant_type !== grant_type) return oauthError("unsupported_grant_type");
  const v = body[field];
  if (typeof v !== "string" || v.length === 0 || v.length > 256) return oauthError("invalid_request");
  return v;
}

async function deviceCodeRoute(ctx: Ctx): Promise<Response> {
  if (await overLimit(ctx.env.STRICT_LIMITER, `device-ip:${ipLimitKey(ctx.req)}`)) return rateLimited();
  const body = await readJson(ctx.req);
  const input = body && parseDeviceInput(body);
  if (!input) return oauthError("invalid_request");
  const proof = dpopOf(ctx);
  const { device_code, user_code } = await startDevice(ctx.env.DB, input, proof.jwk, proof.jkt, ctx.now);
  const uri = `${publicOrigin(ctx.env)}/activate`;
  return json({
    device_code,
    user_code,
    verification_uri: uri,
    verification_uri_complete: `${uri}?code=${user_code}`,
    expires_in: DEVICE_CODE_TTL_S,
    interval: POLL_INTERVAL_S,
  });
}

async function deviceTokenRoute(ctx: Ctx): Promise<Response> {
  if (await overLimit(ctx.env.MACHINE_IP_LIMITER, `poll-ip:${ipLimitKey(ctx.req)}`)) return rateLimited();
  const device_code = await grantBody(ctx, DEVICE_GRANT_TYPE, "device_code");
  if (device_code instanceof Response) return device_code;
  if (await overLimit(ctx.env.DEVICE_LIMITER, `dc:${await sha256Hex(device_code)}`)) return rateLimited();
  const keys = await signingKeysOr503(ctx.env);
  if (keys instanceof Response) return keys;
  const r = await pollToken(ctx.env.DB, keys, device_code, dpopOf(ctx).jkt, ctx.now);
  if (!("error" in r)) return json(r);
  if (r.error === "invalid_dpop_proof") return invalidDpop(ctx);
  if (r.error === "volt-off") return json({ error: "volt-off" }, 409);
  return oauthError(r.error);
}

/**
 * R39. The enrolment token is the credential: whoever holds it enrols a machine (bound to the
 * proof's key) into the token's org. invalid_grant is 401 (contract C7); nothing about the token is
 * logged.
 */
async function enrolRoute(ctx: Ctx): Promise<Response> {
  if (await overLimit(ctx.env.STRICT_LIMITER, `enrol-ip:${ipLimitKey(ctx.req)}`)) return rateLimited();
  const body = await readJson(ctx.req);
  const token = body?.enrolment_token;
  const machine = body && parseMachineInfo(body.machine);
  if (typeof token !== "string" || token.length === 0 || token.length > 256 || !machine) return oauthError("invalid_request");
  const keys = await signingKeysOr503(ctx.env);
  if (keys instanceof Response) return keys;
  const proof = dpopOf(ctx);
  const r = await enrol(ctx.env.DB, keys, token, machine, proof.jwk, proof.jkt, ctx.now);
  if (!("error" in r)) return json(r);
  if (r.error === "volt-off") return json({ error: "volt-off" }, 409);
  return oauthError("invalid_grant", 401);
}

async function machineTokenRoute(ctx: Ctx): Promise<Response> {
  const proof = dpopOf(ctx);
  if (await overLimit(ctx.env.MACHINE_IP_LIMITER, `refresh-ip:${ipLimitKey(ctx.req)}`)) return rateLimited();
  if (await overLimit(ctx.env.MACHINE_LIMITER, `mk:${proof.jkt}`)) return rateLimited();
  const refresh_token = await grantBody(ctx, "refresh_token", "refresh_token");
  if (refresh_token instanceof Response) return refresh_token;
  // Keys first: never spend a credential and then fail to sign its access token.
  const keys = await signingKeysOr503(ctx.env);
  if (keys instanceof Response) return keys;
  const r = await rotate(ctx.env.DB, refresh_token, proof.jkt, ctx.now);
  if ("error" in r) {
    if (r.error === "invalid_dpop_proof") return invalidDpop(ctx);
    if (r.error === "machine-revoked" || r.error === "org-suspended") return json({ error: r.error }, 403);
    return oauthError(r.error);
  }
  return json({ access_token: await machineAccessToken(keys, r.machine, ctx.now), token_type: "DPoP", expires_in: 3600, refresh_token: r.refresh });
}

async function meRoute(ctx: Ctx): Promise<Response> {
  const mc = machineOf(ctx);
  const db = ctx.env.DB;
  const m = await machineInOrg(db, mc.org_id, mc.machine_id);
  const org = await db.prepare("SELECT id, name FROM orgs WHERE id = ?").bind(mc.org_id).first<{ id: string; name: string }>();
  if (!m || !org) return json({ error: "invalid_token" }, 401, { date: new Date(ctx.now).toUTCString() });
  // The live licensed lease; null for a trial machine (a trial holds no seat and has no row).
  const l = await liveLease(db, m.org_id, m.id, ctx.now);
  const lease = l ? { expires: isoTime(l.expires_at), renew_after: isoTime(l.renew_after) } : null;
  return json({ machine: { id: m.id, name: m.name, product: m.product, kind: m.kind, show: await showOf(db, m) }, org, lease });
}

export const MACHINE_ROUTES: RouteDef[] = [
  { id: "R37", method: "POST", pattern: "/api/device/code", auth: "dpop", handler: deviceCodeRoute },
  { id: "R38", method: "POST", pattern: "/api/device/token", auth: "dpop", handler: deviceTokenRoute },
  { id: "R39", method: "POST", pattern: "/api/machine/enrol", auth: "dpop", handler: enrolRoute },
  { id: "R40", method: "POST", pattern: "/api/machine/token", auth: "dpop", handler: machineTokenRoute },
  { id: "R43", method: "GET", pattern: "/api/machine/me", auth: "machine", handler: meRoute },
];
