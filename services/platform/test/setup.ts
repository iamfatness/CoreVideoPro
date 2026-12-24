// Runs before every test file: brings the local D1 up to the latest migration (idempotent).
import { applyD1Migrations, env } from "cloudflare:test";

declare global {
  namespace Cloudflare {
    interface Env {
      /** Migrations read in Node by vitest.config.ts. Test-only binding. */
      TEST_MIGRATIONS: import("cloudflare:test").D1Migration[];
      /** Private JWKs of the retired test signing keys, by kid (vitest.config.ts). Test-only binding. */
      TEST_SIGNING_PRIVATE: string;
      /** Control fetch of test/fakeConnect.ts (recorded calls, failure modes). Test-only binding. */
      CONNECT_FAKE: Fetcher;
    }
  }
}

await applyD1Migrations(env.DB, env.TEST_MIGRATIONS);
