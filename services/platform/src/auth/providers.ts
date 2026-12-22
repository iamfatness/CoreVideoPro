// The two sign-in providers: their endpoints and how each one's ID token names a person.
//
// A person is matched by (provider, subject) only (docs/reference/platform-api.md "Global
// constraints"). Google: `sub`. Microsoft: `tid:oid` from the `common` endpoint, because `sub` is
// pairwise per app and `oid` alone is unique only inside its tenant. A Microsoft email is never
// verified: the `email` / `preferred_username` claims are whatever the tenant says ("nOAuth").

export type ProviderId = "google" | "microsoft";

export const PROVIDER_IDS: readonly ProviderId[] = ["google", "microsoft"];

export function isProviderId(value: string): value is ProviderId {
  return (PROVIDER_IDS as readonly string[]).includes(value);
}

type Claims = Record<string, unknown>;

export type Provider = {
  authUrl: string;
  tokenUrl: string;
  jwksUrl: string;
  /** true when `iss` is this provider's issuer for these claims. */
  checkIssuer(iss: string, claims: Claims): boolean;
  /** The stable subject this service matches on; throws OidcError("bad-sub") when absent or malformed. */
  subject(claims: Claims): string;
  /** The email the token reports ("" when none) and whether the provider vouches for it. */
  email(claims: Claims): { email: string; verified: boolean };
};

export class OidcError extends Error {
  constructor(readonly reason: string) {
    super(reason);
  }
}

const GUID_RE = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;
const MAX_SUBJECT = 255;
const MAX_EMAIL = 320;

/** A plausible email address, lower-cased, or "" (display only unless verified). */
function cleanEmail(value: unknown): string {
  if (typeof value !== "string") return "";
  const v = value.trim().toLowerCase();
  if (v.length > MAX_EMAIL || !/^[^\s@]+@[^\s@]+$/.test(v)) return "";
  return v;
}

export const PROVIDERS: Record<ProviderId, Provider> = {
  google: {
    authUrl: "https://accounts.google.com/o/oauth2/v2/auth",
    tokenUrl: "https://oauth2.googleapis.com/token",
    jwksUrl: "https://www.googleapis.com/oauth2/v3/certs",
    checkIssuer: (iss) => iss === "https://accounts.google.com" || iss === "accounts.google.com",
    subject(c) {
      if (typeof c.sub !== "string" || c.sub.length === 0 || c.sub.length > MAX_SUBJECT) throw new OidcError("bad-sub");
      return c.sub;
    },
    email(c) {
      const email = cleanEmail(c.email);
      return { email, verified: email !== "" && (c.email_verified === true || c.email_verified === "true") };
    },
  },
  microsoft: {
    authUrl: "https://login.microsoftonline.com/common/oauth2/v2.0/authorize",
    tokenUrl: "https://login.microsoftonline.com/common/oauth2/v2.0/token",
    jwksUrl: "https://login.microsoftonline.com/common/discovery/v2.0/keys",
    // The `common` endpoint signs for every tenant with one key set, so the issuer is what binds a
    // token to its tenant: it must name exactly the token's own tid.
    checkIssuer: (iss, c) => typeof c.tid === "string" && GUID_RE.test(c.tid) && iss === `https://login.microsoftonline.com/${c.tid}/v2.0`,
    subject(c) {
      if (typeof c.tid !== "string" || !GUID_RE.test(c.tid) || typeof c.oid !== "string" || !GUID_RE.test(c.oid)) throw new OidcError("bad-sub");
      return `${c.tid.toLowerCase()}:${c.oid.toLowerCase()}`;
    },
    // `email`, else `preferred_username` (also when `email` is present but empty or malformed).
    email: (c) => ({ email: cleanEmail(c.email) || cleanEmail(c.preferred_username), verified: false }),
  },
};

/** Extra authorization parameters (both providers). */
export const SCOPES = "openid email profile";

/** The OAuth client id and secret for provider `p`. */
export function clientOf(env: Env, p: ProviderId): { id: string; secret: string } {
  return p === "google"
    ? { id: env.GOOGLE_CLIENT_ID, secret: env.GOOGLE_CLIENT_SECRET }
    : { id: env.MICROSOFT_CLIENT_ID, secret: env.MICROSOFT_CLIENT_SECRET };
}

/** The session key, when it is long enough to use. */
export function sessionKey(env: Env): string | null {
  const k = env.SESSION_KEY;
  return typeof k === "string" && k.length >= 32 ? k : null;
}

/** true when provider `p` can be used: a real client id, a secret and a session key. */
export function providerConfigured(env: Env, p: ProviderId): boolean {
  const { id, secret } = clientOf(env, p);
  return (
    typeof id === "string" && id.length > 0 && !id.startsWith("REPLACE") && typeof secret === "string" && secret.length > 0 && sessionKey(env) !== null
  );
}
