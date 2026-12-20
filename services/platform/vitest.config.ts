import { cloudflareTest, readD1Migrations } from "@cloudflare/vitest-plugin";
import { defineConfig } from "vitest/config";

// Synthetic test-only values; they override any .dev.vars. None of these is a real secret.
// SIGNING_KEYS is empty: issuing routes must answer 503 not-configured until a test sets keys.
const TEST_SECRETS = {
  SESSION_KEY: "test-session-key-not-a-secret-0123456789abcdef",
  SIGNING_KEYS: "",
  GOOGLE_CLIENT_SECRET: "test-google-secret-not-a-secret",
  MICROSOFT_CLIENT_SECRET: "test-microsoft-secret-not-a-secret",
};
// Wrangler checks `secrets.required` against .dev.vars / the process environment before the
// bindings below apply; giving it the same synthetic values keeps the run free of false warnings.
Object.assign(process.env, TEST_SECRETS);

const migrations = await readD1Migrations("./migrations");

export default defineConfig({
  plugins: [
    cloudflareTest({
      wrangler: { configPath: "./wrangler.jsonc" },
      miniflare: {
        bindings: {
          ...TEST_SECRETS,
          PUBLIC_ORIGIN: "https://manage.test",
          TEST_MIGRATIONS: migrations,
        },
      },
    }),
  ],
  test: {
    include: ["test/**/*.test.ts"],
    setupFiles: ["./test/setup.ts"],
  },
});
