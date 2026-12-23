#!/usr/bin/env node
// Release check (spec 10; docs/reference/cvp-licence.md "Build policy"): no build ships a platform host until it answers, and a
// rotated lease signing key must be bundled before a build ships. Fails unless https://manage.corevideo.io/healthz answers 200 and
// every key in the live JWKS (/.well-known/jwks.json) is in the bundled native-shell/CoreVideoPro.Licensing/platform-jwks.json with
// the same point. Run by scripts/verify-release-licence.ps1 on every packaging path.
import { readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

export const PLATFORM_ORIGIN = 'https://manage.corevideo.io';
const repoRoot = join(dirname(fileURLToPath(import.meta.url)), '..');
export const BUNDLED_JWKS_PATH = join(repoRoot, 'native-shell', 'CoreVideoPro.Licensing', 'platform-jwks.json');

/** The live keys whose kid is not bundled, or is bundled with another point. Pure. */
export function unbundledKeys(live, bundled) {
  const keysOf = (doc, name) => {
    if (!doc || typeof doc !== 'object' || !Array.isArray(doc.keys)) throw new Error(`${name} has no keys array`);
    return doc.keys.filter((k) => k && typeof k.kid === 'string');
  };
  const known = keysOf(bundled, 'the bundled JWKS');
  return keysOf(live, 'the live JWKS')
    .filter((k) => !known.some((b) => b.kid === k.kid && b.x === k.x && b.y === k.y))
    .map((k) => k.kid);
}

async function get(url) {
  return fetch(url, { signal: AbortSignal.timeout(15_000), redirect: 'error', headers: { accept: 'application/json' } });
}

export async function main() {
  const bundled = JSON.parse(readFileSync(BUNDLED_JWKS_PATH, 'utf8'));

  const health = await get(`${PLATFORM_ORIGIN}/healthz`);
  if (health.status !== 200) throw new Error(`${PLATFORM_ORIGIN}/healthz answered ${health.status}, not 200`);

  const answer = await get(`${PLATFORM_ORIGIN}/.well-known/jwks.json`);
  if (answer.status !== 200) throw new Error(`${PLATFORM_ORIGIN}/.well-known/jwks.json answered ${answer.status}, not 200`);
  const live = await answer.json();
  const missing = unbundledKeys(live, bundled);
  if (missing.length > 0) {
    throw new Error(`live signing key(s) not bundled: ${missing.join(', ')}. Update native-shell/CoreVideoPro.Licensing/platform-jwks.json from ${PLATFORM_ORIGIN}/.well-known/jwks.json`);
  }
  console.log(`[jwks] ${PLATFORM_ORIGIN} healthy; ${live.keys.length} live key(s), all bundled`);
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  main().catch((error) => {
    console.error(`[jwks] ${error.message}`);
    process.exit(1);
  });
}
