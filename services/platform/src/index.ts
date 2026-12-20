// CoreVideo platform (manage.corevideo.io): accounts, organisations, licences.
// Routes live in the registry (src/router.ts); the contract is docs/reference/platform-api.md.

import { json } from "./lib/http";
import { dispatch, register } from "./router";

export { PlatformRpc } from "./rpc";

register([{ id: "R2", method: "GET", pattern: "/healthz", auth: "public", handler: () => json({ ok: true }) }]);

export default {
  fetch(request: Request, env: Env, ectx: ExecutionContext): Promise<Response> {
    return dispatch(request, env, ectx);
  },
  // Housekeeping (expired sessions, login states, DPoP jtis) arrives with the tables it cleans.
  async scheduled(): Promise<void> {},
} satisfies ExportedHandler<Env>;
