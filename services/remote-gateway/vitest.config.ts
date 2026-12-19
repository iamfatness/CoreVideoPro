import { cloudflareTest } from "@cloudflare/vitest-plugin";
import { defineConfig } from "vitest/config";

export default defineConfig({
  plugins: [
    cloudflareTest({
      wrangler: { configPath: "./wrangler.jsonc" },
      // Synthetic test-only admin token; overrides any .dev.vars value.
      miniflare: { bindings: { ADMIN_TOKEN: "test-admin-token-not-a-secret" } },
    }),
  ],
});
