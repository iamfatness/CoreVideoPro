#!/usr/bin/env node
// Prints one new platform signing key entry for SIGNING_KEYS (docs/reference/platform-api.md C4):
//   {"kid":"YYYY-MM-xxxx","private":{"kty":"EC","crv":"P-256","x":"…","y":"…","d":"…"}}
// and nothing else, so the output can be edited into the SIGNING_KEYS JSON and piped to
// `wrangler secret put SIGNING_KEYS`. It contains a private key: never paste it into a ticket, a
// log, a commit or a chat. Usage: node scripts/keygen.mjs
import { generateKeyPairSync, randomBytes } from "node:crypto";

const jwk = generateKeyPairSync("ec", { namedCurve: "P-256" }).privateKey.export({ format: "jwk" });
const now = new Date();
const suffix = randomBytes(3).toString("hex").slice(0, 4);
const kid = `${now.getUTCFullYear()}-${String(now.getUTCMonth() + 1).padStart(2, "0")}-${suffix}`;
process.stdout.write(JSON.stringify({ kid, private: { kty: "EC", crv: "P-256", x: jwk.x, y: jwk.y, d: jwk.d } }) + "\n");
