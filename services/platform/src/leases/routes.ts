// Machine lease routes (docs/reference/platform-api.md C7; spec 7.2, 8.1-8.6).
//
// R41 POST /api/machine/lease     machine  {}   MACHINE_LIMITER 30/machine (guard)
// R42 POST /api/machine/sign-out  machine       MACHINE_LIMITER 30/machine (guard)
//
// The machine and its org come from the verified access token (the machine guard), never from the
// request. R41 renews the guard's machine with its current kind: `licensed` while it holds or can
// take a seat, else a `trial` lease (Pro and Edge), never a shortened live lease. R42 signs the
// machine out: status `signed_out`, refresh credentials revoked, revocation entry, seat freed now.
// Nothing here logs a lease, token, key or id.

import { isoTime, json } from "../lib/http";
import { machineOf } from "../machines/guard";
import { machineActor, machineInOrg, revokeMachine } from "../machines/machines";
import type { Ctx, RouteDef } from "../router";
import { signingKeysOr503 } from "../tokens/keys";
import { renewLease } from "./leases";

async function leaseRoute(ctx: Ctx): Promise<Response> {
  const mc = machineOf(ctx);
  const keys = await signingKeysOr503(ctx.env);
  if (keys instanceof Response) return keys;
  const m = await machineInOrg(ctx.env.DB, mc.org_id, mc.machine_id);
  if (!m) return json({ error: "machine-revoked" }, 403);
  const r = await renewLease(ctx.env.DB, keys, m, ctx.now);
  if ("error" in r) return json({ error: r.error }, r.error === "volt-off" ? 409 : 403);
  return json({
    lease: r.lease,
    renew_after: isoTime(r.renew_after * 1000),
    expires: isoTime(r.expires * 1000),
    tier: r.tier,
    ...(r.reason ? { reason: r.reason } : {}),
  });
}

async function signOutRoute(ctx: Ctx): Promise<Response> {
  const mc = machineOf(ctx);
  const m = await machineInOrg(ctx.env.DB, mc.org_id, mc.machine_id);
  if (m) await revokeMachine(ctx.env.DB, m.org_id, m.id, "signed_out", machineActor(m), ctx.now);
  return new Response(null, { status: 204 });
}

export const LEASE_ROUTES: RouteDef[] = [
  { id: "R41", method: "POST", pattern: "/api/machine/lease", auth: "machine", handler: leaseRoute },
  { id: "R42", method: "POST", pattern: "/api/machine/sign-out", auth: "machine", handler: signOutRoute },
];
