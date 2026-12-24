// SSO client registry (docs/reference/platform-api.md C9). Each client is a Worker in this account
// with exactly one redirect URI, compared as an exact string (no prefix, normalisation or wildcard),
// and the products its person tokens may carry (membership products intersected with these).
// Adding a client is a code change and a review, never configuration.

import type { SsoClientId } from "./ssoApi";

export const SSO_CLIENTS: Record<SsoClientId, { redirect_uri: string; products: readonly string[] }> = {
  connect: { redirect_uri: "https://connect.corevideo.io/auth/callback", products: ["connect"] },
};

/** The registered client for `id`, or null. Own keys only ("__proto__", "toString"... are null). */
export function ssoClient(id: string): (typeof SSO_CLIENTS)[SsoClientId] | null {
  return Object.prototype.hasOwnProperty.call(SSO_CLIENTS, id) ? SSO_CLIENTS[id as SsoClientId] : null;
}

/** R67's path. R5 returns here after sign-in even for a person with no organisation yet. */
export const SSO_AUTHORIZE_PATH = "/sso/authorize";
