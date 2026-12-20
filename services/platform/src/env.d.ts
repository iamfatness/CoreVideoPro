// Optional bindings that `wrangler types` cannot see (not listed in wrangler.jsonc). Declared on both
// the global Env (handlers) and Cloudflare.Env (`env` from cloudflare:workers / cloudflare:test).
interface OptionalBindings {
  /** Test-only: "1" lets an unbound rate limiter pass (src/lib/ratelimit.ts). Never set in production. */
  TEST_NO_LIMITS?: string;
  /**
   * Secret, optional: the one Google address whose first verified sign-in creates the founding
   * organisation (src/auth/bootstrap.ts). Unset = no bootstrap.
   */
  BOOTSTRAP_OWNER_EMAIL?: string;
}
interface Env extends OptionalBindings {}
declare namespace Cloudflare {
  interface Env extends OptionalBindings {}
}
