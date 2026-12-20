// CoreVideo platform (manage.corevideo.io): accounts, organisations, licences.
// Routes live in the registry (src/router.ts); the contract is docs/reference/platform-api.md.

import { ACTIVATE_ROUTES } from "./activate/routes";
import { AUTH_ROUTES } from "./auth/routes";
import { SESSION_IDLE_MS } from "./auth/session";
import { json } from "./lib/http";
import { LEASE_ROUTES } from "./leases/routes";
import { MACHINE_ROUTES } from "./machines/routes";
import { dispatch, register } from "./router";
import { AUDIT_ROUTE } from "./orgs/auditRoute";
import { ORG_ROUTES } from "./orgs/routes";
import { PLATFORM_ROUTES } from "./platform/routes";
import { SHOW_ROUTES } from "./shows/routes";
import { JWKS_ROUTE } from "./tokens/jwksRoute";

export { PlatformRpc } from "./rpc";

/** Device codes are deleted this long after they expire, whatever their status. */
const DEVICE_CODE_SWEEP_AFTER_MS = 3600_000;

register([JWKS_ROUTE, { id: "R2", method: "GET", pattern: "/healthz", auth: "public", handler: () => json({ ok: true }) }]);
register(AUTH_ROUTES);
register(ORG_ROUTES);
register([...SHOW_ROUTES, AUDIT_ROUTE]);
register(PLATFORM_ROUTES);
register([...ACTIVATE_ROUTES, ...MACHINE_ROUTES, ...LEASE_ROUTES]);

export default {
  fetch(request: Request, env: Env, ectx: ExecutionContext): Promise<Response> {
    return dispatch(request, env, ectx);
  },
  // Housekeeping. Each table's sweep arrives with the table.
  async scheduled(_controller: ScheduledController, env: Env): Promise<void> {
    const now = Date.now();
    await env.DB.batch([
      env.DB.prepare("DELETE FROM dpop_jtis WHERE expires_at < ?").bind(now),
      env.DB.prepare("DELETE FROM sessions WHERE expires_at <= ? OR last_seen_at <= ?").bind(now, now - SESSION_IDLE_MS),
      env.DB.prepare("DELETE FROM login_states WHERE expires_at <= ?").bind(now),
      // Device codes of any status an hour past expiry (R37 is reachable without an account).
      env.DB.prepare("DELETE FROM device_codes WHERE expires_at < ?").bind(now - DEVICE_CODE_SWEEP_AFTER_MS),
      // Revocation entries past their window (contract C5).
      env.DB.prepare("DELETE FROM revocations WHERE expires_at < ?").bind(now),
    ]);
  },
} satisfies ExportedHandler<Env>;
