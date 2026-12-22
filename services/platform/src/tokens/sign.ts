// ES256 compact JWS signing (RFC 7515/7518). WebCrypto ECDSA P-256 signatures are already the raw
// r||s form JWS requires; anything else is refused rather than emitted.

import { base64url } from "../lib/crypto";

const encoder = new TextEncoder();
const ES256 = { name: "ECDSA", hash: "SHA-256" } as const;

export type JwsTyp = "at+jwt" | "cvp-lease+jwt";

/** Header `{alg:"ES256", typ, kid}`, then the payload, each base64url(JSON). */
export async function signCompact(key: CryptoKey, kid: string, typ: JwsTyp, payload: object): Promise<string> {
  const input = `${base64url(encoder.encode(JSON.stringify({ alg: "ES256", typ, kid })))}.${base64url(encoder.encode(JSON.stringify(payload)))}`;
  const sig = new Uint8Array(await crypto.subtle.sign(ES256, key, encoder.encode(input)));
  if (sig.byteLength !== 64) throw new Error("ES256 signature is not 64 bytes");
  return `${input}.${base64url(sig)}`;
}

/** True when `key` signs a probe that `publicKey` verifies: the private half matches the public one. */
export async function keysMatch(key: CryptoKey, publicKey: CryptoKey): Promise<boolean> {
  const probe = crypto.getRandomValues(new Uint8Array(32));
  const sig = await crypto.subtle.sign(ES256, key, probe);
  return sig.byteLength === 64 && crypto.subtle.verify(ES256, publicKey, sig, probe);
}
