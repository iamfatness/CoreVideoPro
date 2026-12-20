// CoreVideo platform (manage.corevideo.io): accounts, organisations, licences.
// Routes live in the registry (src/router.ts); the contract is docs/reference/platform-api.md.

import { json } from "./lib/http";
import { dispatch, register } from "./router";
import { JWKS_ROUTE } from "./tokens/jwksRoute";

export { PlatformRpc } from "./rpc";

register([JWKS_ROUTE, { id: "R2", method: "GET", pattern: "/healthz", auth: "public", handler: () => json({ ok: true }) }]);

export default {
  fetch(request: Request, env: Env, ectx: ExecutionContext): Promise<Response> {
    return dispatch(request, env, ectx);
  },
  // Housekeeping. Each table's sweep arrives with the table (sessions and login states later).
  async scheduled(_controller: ScheduledController, env: Env): Promise<void> {
    await env.DB.prepare("DELETE FROM dpop_jtis WHERE expires_at < ?").bind(Date.now()).run();
  },
} satisfies ExportedHandler<Env>;
