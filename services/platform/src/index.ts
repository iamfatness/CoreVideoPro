// CoreVideo platform (manage.corevideo.io): accounts, organisations, licences.
// Routes live in the registry (src/router.ts); the contract is docs/reference/platform-api.md.

import { ACTIVATE_ROUTES } from "./activate/routes";
import { AUTH_ROUTES } from "./auth/routes";
import { CONNECT_ROUTES } from "./connect/routes";
import { json } from "./lib/http";
import { LEASE_ROUTES } from "./leases/routes";
import { MACHINE_ROUTES } from "./machines/routes";
import { dispatch, register } from "./router";
import { AUDIT_ROUTE } from "./orgs/auditRoute";
import { ORG_ROUTES } from "./orgs/routes";
import { PAGE_ROUTES } from "./pages/routes";
import { PLATFORM_ROUTES } from "./platform/routes";
import { SHOW_ROUTES } from "./shows/routes";
import { SSO_ROUTES } from "./sso/authorize";
import { sweep } from "./sweep";
import { JWKS_ROUTE } from "./tokens/jwksRoute";

export { PlatformRpc } from "./rpc";
export { PlatformSso } from "./sso/entrypoint";

register([JWKS_ROUTE, { id: "R2", method: "GET", pattern: "/healthz", auth: "public", handler: () => json({ ok: true }) }]);
register(AUTH_ROUTES);
register(PAGE_ROUTES);
register(ORG_ROUTES);
register([...SHOW_ROUTES, AUDIT_ROUTE]);
register(PLATFORM_ROUTES);
register([...ACTIVATE_ROUTES, ...MACHINE_ROUTES, ...LEASE_ROUTES]);
register(CONNECT_ROUTES);
register(SSO_ROUTES);

export default {
  fetch(request: Request, env: Env, ectx: ExecutionContext): Promise<Response> {
    return dispatch(request, env, ectx);
  },
  // Housekeeping (src/sweep.ts): expired rows, abandoned pending machines.
  async scheduled(_controller: ScheduledController, env: Env): Promise<void> {
    await sweep(env.DB, Date.now());
  },
} satisfies ExportedHandler<Env>;
