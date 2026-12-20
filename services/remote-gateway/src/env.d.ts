// Optional bindings that `wrangler types` cannot see (not listed in wrangler.jsonc).
interface Env {
  /** Comma-separated emails that become admins on their first Google sign-in. Optional secret. */
  BOOTSTRAP_ADMIN_EMAILS?: string;
}
