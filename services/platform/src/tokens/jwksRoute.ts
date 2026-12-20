// R1 `GET /.well-known/jwks.json` (docs/reference/platform-api.md C4): the public halves of every
// signing key not yet past its retire_after. 503 when SIGNING_KEYS is missing or invalid.

import { json } from "../lib/http";
import type { RouteDef } from "../router";
import { signingKeysOr503 } from "./keys";

export const JWKS_ROUTE: RouteDef = {
  id: "R1",
  method: "GET",
  pattern: "/.well-known/jwks.json",
  auth: "public",
  handler: async (ctx) => {
    const keys = await signingKeysOr503(ctx.env);
    if (keys instanceof Response) return keys;
    return json(keys.jwks(ctx.now), 200, { "cache-control": "public, max-age=300" });
  },
};
