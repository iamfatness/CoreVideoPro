import { cloudflareTest } from "@cloudflare/vitest-plugin";
import { defineConfig } from "vitest/config";

export default defineConfig({
  plugins: [
    cloudflareTest({
      wrangler: { configPath: "./wrangler.jsonc" },
      // Synthetic test-only values; they override any .dev.vars. None of these is a real secret.
      miniflare: {
        bindings: {
          ADMIN_TOKEN: "test-admin-token-not-a-secret-0123456789",
          PUBLIC_ORIGIN: "https://gateway.test",
          GOOGLE_CLIENT_ID: "test-client.apps.googleusercontent.com",
          GOOGLE_CLIENT_SECRET: "test-client-secret-not-a-secret",
          SESSION_KEY: "test-session-key-not-a-secret-0123456789abcdef",
          BOOTSTRAP_ADMIN_EMAILS: "boss@example.com, Second.Boss@example.com",
          // Realtime SFU: the app id is the real public one from wrangler.jsonc; every SFU call is
          // answered by test/video.test.ts's fake (fetch spy), so this token never leaves the test.
          REALTIME_APP_TOKEN: "test-realtime-token-not-a-secret-0123456789",
        },
      },
    }),
  ],
  test: {
    include: ["test/**/*.test.ts"],
  },
});
