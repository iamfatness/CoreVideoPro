// DPoP check for machine requests (docs/reference/platform-api.md C3): verify the proof against
// this request, then remember its jti so it is accepted once. Every failure is the same
// `401 {"error":"invalid_dpop_proof"}` with a Date header (so a client can correct its clock).

import { json, log } from "../lib/http";
import type { Ctx } from "../router";
import { DpopError, DPOP_MAX_SKEW_S, verifyDpop } from "../verify";

/**
 * How long a jti is remembered: a proof is acceptable from iat - skew until iat + skew, and iat is
 * whole seconds while the clock is not, so 2 s of margin closes the sub-second edge where a proof
 * could outlive its jti row.
 */
export const DPOP_JTI_TTL_MS = (2 * DPOP_MAX_SKEW_S + 2) * 1000;

export function invalidDpop(ctx: Ctx): Response {
  return json({ error: "invalid_dpop_proof" }, 401, {
    date: new Date(ctx.now).toUTCString(),
    "www-authenticate": 'DPoP algs="ES256", error="invalid_dpop_proof"',
  });
}

/**
 * Checks the request's `DPoP` header: method, `PUBLIC_ORIGIN` + path (never the query), `iat`
 * within 300 s, `ath` when an access token is sent, and the key thumbprint when one is expected.
 * The jti is stored only after the proof verifies (`INSERT ... ON CONFLICT DO NOTHING`; 0 rows
 * written = replay), scoped by key thumbprint so one machine cannot spend another's jti.
 */
export async function checkDpop(ctx: Ctx, o: { accessToken?: string; expectedJkt?: string }): Promise<{ jkt: string; jwk: JsonWebKey } | Response> {
  const proof = ctx.req.headers.get("DPoP");
  if (!proof) return invalidDpop(ctx);
  let r: Awaited<ReturnType<typeof verifyDpop>>;
  try {
    r = await verifyDpop(proof, {
      method: ctx.req.method,
      htu: ctx.env.PUBLIC_ORIGIN + ctx.url.pathname,
      nowS: Math.floor(ctx.now / 1000),
      ...(o.accessToken !== undefined ? { accessToken: o.accessToken } : {}),
      ...(o.expectedJkt !== undefined ? { expectedJkt: o.expectedJkt } : {}),
    });
  } catch (err) {
    if (!(err instanceof DpopError)) throw err;
    // The route id and reason only: never the path (it carries ids), the proof, its jti or its key.
    log("dpop-refused", { route: ctx.route ?? null, reason: err.reason });
    return invalidDpop(ctx);
  }
  // The jkt is a fixed 43 characters, so `<jkt>.<jti>` is unambiguous.
  const res = await ctx.env.DB.prepare("INSERT INTO dpop_jtis (jti, expires_at) VALUES (?, ?) ON CONFLICT (jti) DO NOTHING")
    .bind(`${r.jkt}.${r.jti}`, ctx.now + DPOP_JTI_TTL_MS)
    .run();
  if (res.meta.changes !== 1) {
    log("dpop-refused", { route: ctx.route ?? null, reason: "replay" });
    return invalidDpop(ctx);
  }
  return { jkt: r.jkt, jwk: r.jwk };
}
