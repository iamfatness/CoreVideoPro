// Machine auth kinds (docs/reference/platform-api.md C3, C6).
//
// `dpop`: a valid DPoP proof for this request (checkDpop); the route then checks the key against
// what it is bound to (a device code's key, a refresh credential's machine).
//
// `machine`: `Authorization: DPoP <access token>` plus a proof. The token must verify against our own
// JWKS (verifyAccessToken) as a machine token, the proof must carry its `ath` and be made with the
// key the token names (`cnf.jkt`), the machine must still be `active` in the token's org and not on
// the revocation list, and the org must be active. Then MACHINE_LIMITER (30 per machine per minute).
// The machine's last_seen_at is written at most every 5 minutes. Every 401 carries a Date header
// (Review Focus 5); nothing here logs a token, proof, key or id.

import { dpopAuthorization } from "../lib/crypto";
import { json, log } from "../lib/http";
import { overLimit } from "../lib/ratelimit";
import type { Ctx, Guard } from "../router";
import { checkDpop } from "../tokens/checkDpop";
import { loadSigningKeys } from "../tokens/keys";
import { TokenError, verifyAccessToken } from "../verify";

export type DpopCtx = { jkt: string; jwk: JsonWebKey };

/** The authenticated machine on a `machine` route. */
export type MachineCtx = { machine_id: string; org_id: string; product: string; jkt: string; shows: string[] | "*" };

/** last_seen_at is written at most this often per machine. */
const TOUCH_EVERY_MS = 5 * 60_000;

function invalidToken(ctx: Ctx): Response {
  return json({ error: "invalid_token" }, 401, {
    date: new Date(ctx.now).toUTCString(),
    "www-authenticate": 'DPoP algs="ES256", error="invalid_token"',
  });
}

export function rateLimited(): Response {
  return json({ error: "rate-limited" }, 429, { "retry-after": "60" });
}

export const dpopGuard: Guard = async (ctx) => {
  const r = await checkDpop(ctx, {});
  if (r instanceof Response) return r;
  ctx.dpop = r;
  return null;
};

export const machineGuard: Guard = async (ctx) => {
  const token = dpopAuthorization(ctx.req);
  if (!token) return invalidToken(ctx);
  const keys = await loadSigningKeys(ctx.env);
  if (!keys) return json({ error: "not-configured" }, 503);
  let claims: Awaited<ReturnType<typeof verifyAccessToken>>;
  try {
    claims = await verifyAccessToken(token, { jwks: keys.jwks(ctx.now), issuer: keys.issuer, nowS: Math.floor(ctx.now / 1000) });
  } catch (err) {
    if (!(err instanceof TokenError)) throw err;
    log("access-token-refused", { route: ctx.route ?? null, reason: err.reason });
    return invalidToken(ctx);
  }
  if (claims.kind !== "machine" || !claims.cnf) return invalidToken(ctx);
  const proof = await checkDpop(ctx, { accessToken: token, expectedJkt: claims.cnf.jkt });
  if (proof instanceof Response) return proof;
  const db = ctx.env.DB;
  const m = await db
    .prepare(
      `SELECT m.status, m.jkt, m.product, m.last_seen_at, o.status AS org_status,
         EXISTS (SELECT 1 FROM revocations r WHERE r.kind = 'machine' AND r.value = m.id) AS revoked
       FROM machines m JOIN orgs o ON o.id = m.org_id WHERE m.org_id = ? AND m.id = ?`,
    )
    .bind(claims.org, claims.sub)
    .first<{ status: string; jkt: string; product: string; last_seen_at: number | null; org_status: string; revoked: number }>();
  if (!m || m.jkt !== claims.cnf.jkt) return invalidToken(ctx);
  if (m.revoked === 1 || m.status !== "active") return json({ error: "machine-revoked" }, 403);
  if (m.org_status !== "active") return json({ error: "org-suspended" }, 403);
  if (await overLimit(ctx.env.MACHINE_LIMITER, `m:${claims.sub}`)) return rateLimited();
  if (m.last_seen_at === null || ctx.now - m.last_seen_at >= TOUCH_EVERY_MS) {
    await db.prepare("UPDATE machines SET last_seen_at = ? WHERE org_id = ? AND id = ?").bind(ctx.now, claims.org, claims.sub).run();
  }
  ctx.dpop = proof;
  ctx.machine = { machine_id: claims.sub, org_id: claims.org, product: m.product, jkt: m.jkt, shows: claims.shows };
  return null;
};

/** The guarded machine on a route whose auth kind is `machine`. */
export function machineOf(ctx: Ctx): MachineCtx {
  if (!ctx.machine) throw new Error("route has no machine guard");
  return ctx.machine;
}

/** The verified proof's key on a route whose auth kind is `dpop` (or `machine`). */
export function dpopOf(ctx: Ctx): DpopCtx {
  if (!ctx.dpop) throw new Error("route has no dpop guard");
  return ctx.dpop;
}
