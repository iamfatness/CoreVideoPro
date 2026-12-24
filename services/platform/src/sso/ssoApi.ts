// SSO contract between the platform (manage.corevideo.io) and its web-surface clients
// (docs/reference/platform-api.md C9). Source of truth: CoreVideoPro services/platform/src/sso/ssoApi.ts.
// CoreVideo-Connect keeps a verbatim copy (services/connect/src/ssoApi.ts) whose header names the
// source commit: re-copy it, never edit it.

export type SsoClientId = "connect";
export type SsoOrgToken = { org_id: string; org_name: string; token: string; exp: number };
// All times Unix seconds.
export type SsoAccess = { person: { id: string; name: string }; orgs: SsoOrgToken[] };
export type SsoRedeemArgs = { client: SsoClientId; code: string; verifier: string; redirect_uri: string };
export type SsoGrantArgs = { client: SsoClientId; grant: string };
export type SsoGranted = SsoAccess & { grant: string; grant_expires_at: number };
export type SsoResult<T> = { ok: true; value: T } | { ok: false; error: "invalid_grant" | "invalid_request" };
export const SSO_CODE_TTL_S = 60;
export const SSO_GRANT_IDLE_S = 12 * 3600;
export const SSO_GRANT_ABSOLUTE_S = 7 * 24 * 3600;
export const SSO_MAX_ORGS = 20;
// PlatformSso (src/sso/entrypoint.ts; a WorkerEntrypoint separate from PlatformRpc, bound only by SSO clients):
//   ssoRedeem(a: SsoRedeemArgs): Promise<SsoResult<SsoGranted>>
//   ssoAccess(a: SsoGrantArgs): Promise<SsoResult<SsoAccess>>
//   ssoRevoke(a: SsoGrantArgs): Promise<SsoResult<null>>
// Errors are values; a throw means the platform is unavailable.
