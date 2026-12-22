// Service Binding entrypoint for the other CoreVideo services (docs/reference/platform-api.md C5).
// There is no HTTP route for either method: only a Worker bound to this one reaches them. Phase 3
// binds `services: [{ binding: "PLATFORM", service: "corevideo-platform", entrypoint: "PlatformRpc" }]`
// and polls `revocations()` every 60 s, keeping its last list when a call fails.
import { WorkerEntrypoint } from "cloudflare:workers";
import { revocationList, type RevocationList } from "./revocations";
import { loadSigningKeys } from "./tokens/keys";
import type { Jwks } from "./verify";

export class PlatformRpc extends WorkerEntrypoint<Env> {
  /** The revocation list now (C5). */
  async revocations(): Promise<RevocationList> {
    return revocationList(this.env.DB, Date.now());
  }

  /** The published signing keys (C4), as R1 serves them. Throws `not-configured` when SIGNING_KEYS is missing or invalid. */
  async jwks(): Promise<Jwks> {
    const keys = await loadSigningKeys(this.env);
    if (!keys) throw new Error("not-configured");
    return keys.jwks(Date.now());
  }
}
