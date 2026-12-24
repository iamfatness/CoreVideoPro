import { cloudflareTest, readD1Migrations } from "@cloudflare/vitest-plugin";
import { generateKeyPairSync } from "node:crypto";
import { readFileSync } from "node:fs";
import ts from "typescript";
import { defineConfig } from "vitest/config";

const DAY_MS = 86_400_000;

/** A fresh P-256 private JWK with only the members SIGNING_KEYS accepts. */
function p256(): { kty: string; crv: string; x: string; y: string; d: string } {
  const jwk = generateKeyPairSync("ec", { namedCurve: "P-256" }).privateKey.export({ format: "jwk" });
  return { kty: "EC", crv: "P-256", x: jwk.x as string, y: jwk.y as string, d: jwk.d as string };
}

/** RFC 3339 without milliseconds. */
const rfc3339 = (ms: number) => new Date(ms).toISOString().replace(/\.\d{3}Z$/, "Z");

// Test signing keys, generated at every config load (docs/reference/platform-api.md C4): the active
// key, a retired key still listed (retire_after in the future) and a retired key past its date.
// The retired keys are stored public-only, as in production; their private halves go to tests in
// TEST_SIGNING_PRIVATE so a test can sign as an old key. None of these is a real secret.
const active = p256();
const soon = p256();
const gone = p256();
const publicOf = ({ kty, crv, x, y }: ReturnType<typeof p256>) => ({ kty, crv, x, y });
const SIGNING_KEYS = JSON.stringify({
  active: "2026-12-test",
  keys: [
    { kid: "2026-12-test", private: active },
    { kid: "2026-06-soon", public: publicOf(soon), retire_after: rfc3339(Date.now() + 15 * DAY_MS) },
    { kid: "2026-01-gone", public: publicOf(gone), retire_after: rfc3339(Date.now() - DAY_MS) },
  ],
});

// Synthetic test-only values; they override any .dev.vars. None of these is a real secret.
const TEST_SECRETS = {
  SESSION_KEY: "test-session-key-not-a-secret-0123456789abcdef",
  SIGNING_KEYS,
  GOOGLE_CLIENT_SECRET: "test-google-secret-not-a-secret",
  MICROSOFT_CLIENT_SECRET: "test-microsoft-secret-not-a-secret",
};
// Wrangler checks `secrets.required` against .dev.vars / the process environment before the
// bindings below apply; giving it the same synthetic values keeps the run free of false warnings.
Object.assign(process.env, TEST_SECRETS);

const migrations = await readD1Migrations("./migrations");

// test/fakeConnect.ts runs as the Worker "corevideo-connect", so the CONNECT binding in
// wrangler.jsonc (entrypoint ConnectAdmin) reaches it. Miniflare runs JavaScript, so it is
// transpiled here (types only; nothing to bundle: it imports only cloudflare:workers).
const fakeConnect = ts.transpileModule(readFileSync("./test/fakeConnect.ts", "utf8"), {
  compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ES2022, verbatimModuleSyntax: false },
}).outputText;
const compatibilityDate = /"compatibility_date"\s*:\s*"([0-9-]+)"/.exec(readFileSync("./wrangler.jsonc", "utf8"))?.[1];

export default defineConfig({
  plugins: [
    cloudflareTest({
      wrangler: { configPath: "./wrangler.jsonc" },
      miniflare: {
        bindings: {
          ...TEST_SECRETS,
          PUBLIC_ORIGIN: "https://manage.test",
          // test/fakeIdp.ts CLIENT_IDS / BOOTSTRAP_EMAIL. Spaces and capitals prove the trim + lower-case.
          GOOGLE_CLIENT_ID: "test-google-client.apps.googleusercontent.com",
          MICROSOFT_CLIENT_ID: "11111111-2222-4333-8444-555555555555",
          BOOTSTRAP_OWNER_EMAIL: "  Owner@Example.COM ",
          ALLOW_DEV_ORIGINS: "1",
          // Unset in tests (production sets it in wrangler.jsonc); test/pages.test.ts covers both cases.
          SUPPORT_CONTACT: "",
          TEST_MIGRATIONS: migrations,
          TEST_SIGNING_PRIVATE: JSON.stringify({ "2026-06-soon": soon, "2026-01-gone": gone }),
        },
        // CONNECT as wrangler.jsonc declares it; CONNECT_FAKE (tests only) is the fake's control
        // fetch (calls recorded, failure modes).
        serviceBindings: {
          CONNECT: { name: "corevideo-connect", entrypoint: "ConnectAdmin" },
          CONNECT_FAKE: "corevideo-connect",
        },
        workers: [{ name: "corevideo-connect", modules: true, script: fakeConnect, compatibilityDate }],
      },
    }),
  ],
  test: {
    include: ["test/**/*.test.ts"],
    setupFiles: ["./test/setup.ts"],
  },
});
