// PlatformSso: the Service Binding entrypoint for the platform's SSO clients (docs/reference/
// platform-api.md C9). Separate from PlatformRpc (revocations, JWKS), which every verifier binds:
// only an SSO client's Worker binds this one, as
//   services: [{ binding: "PLATFORM_SSO", service: "corevideo-platform", entrypoint: "PlatformSso" }]
// There is no HTTP route for any method. Arguments arrive from another Worker and are checked as
// untrusted values (src/sso/grants.ts). Errors are values; a throw means the platform is unavailable.
import { WorkerEntrypoint } from "cloudflare:workers";
import { ssoAccess, ssoRedeem, ssoRevoke } from "./grants";
import type { SsoAccess, SsoGrantArgs, SsoGranted, SsoRedeemArgs, SsoResult } from "./ssoApi";

export class PlatformSso extends WorkerEntrypoint<Env> {
  /** One-time code + PKCE verifier -> SSO grant and person tokens (times in seconds). */
  async ssoRedeem(a: SsoRedeemArgs): Promise<SsoResult<SsoGranted>> {
    return ssoRedeem(this.env, a, Date.now());
  }

  /** SSO grant -> fresh person tokens; touches the grant's last use. */
  async ssoAccess(a: SsoGrantArgs): Promise<SsoResult<SsoAccess>> {
    return ssoAccess(this.env, a, Date.now());
  }

  /** Ends the grant (the client's sign-out). The Manage session is separate and stays. */
  async ssoRevoke(a: SsoGrantArgs): Promise<SsoResult<null>> {
    return ssoRevoke(this.env, a, Date.now());
  }
}
