// Service Binding entrypoint for the other CoreVideo services (docs/reference/platform-api.md C5).
// Placeholder: revocations() and jwks() arrive with the tasks that build them.
import { WorkerEntrypoint } from "cloudflare:workers";

export class PlatformRpc extends WorkerEntrypoint<Env> {}
