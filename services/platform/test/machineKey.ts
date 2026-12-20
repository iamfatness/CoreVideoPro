// Test machine: a P-256 key pair held the way an app holds it, and DPoP proofs (RFC 9449) made
// with it. Proof parts can be overridden so tests can build broken proofs.

export type PublicJwk = { kty: "EC"; crv: "P-256"; x: string; y: string };

const enc = new TextEncoder();

export function b64u(bytes: ArrayBuffer | Uint8Array | string): string {
  const buf = typeof bytes === "string" ? enc.encode(bytes) : bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let bin = "";
  for (const b of buf) bin += String.fromCharCode(b);
  return btoa(bin).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

export async function sha256b64u(value: string): Promise<string> {
  return b64u(await crypto.subtle.digest("SHA-256", enc.encode(value)));
}

/** RFC 7638 thumbprint, written out independently of src/verify (members in lexical order). */
export async function thumbprintOf(jwk: PublicJwk): Promise<string> {
  return sha256b64u(`{"crv":"${jwk.crv}","kty":"${jwk.kty}","x":"${jwk.x}","y":"${jwk.y}"}`);
}

/** Compact JWS from any header and payload, signed ES256 with `key`. */
export async function signJws(key: CryptoKey, header: object, payload: object): Promise<string> {
  const input = `${b64u(JSON.stringify(header))}.${b64u(JSON.stringify(payload))}`;
  const sig = await crypto.subtle.sign({ name: "ECDSA", hash: "SHA-256" }, key, enc.encode(input));
  return `${input}.${b64u(sig)}`;
}

export type ProofOpts = {
  /** Explicit `ath`; otherwise computed from accessToken when given. */
  ath?: string;
  accessToken?: string;
  iat?: number;
  jti?: string;
  /** Merged over the default header / payload (undefined values delete the member). */
  header?: Record<string, unknown>;
  payload?: Record<string, unknown>;
};

export type MachineKey = {
  jwk: PublicJwk;
  privateJwk: JsonWebKey;
  jkt: string;
  proof(method: string, url: string, o?: ProofOpts): Promise<string>;
};

function merge(base: Record<string, unknown>, over: Record<string, unknown> | undefined): Record<string, unknown> {
  const out = { ...base, ...over };
  for (const [k, v] of Object.entries(out)) if (v === undefined) delete out[k];
  return out;
}

export async function machineKey(): Promise<MachineKey> {
  const pair = (await crypto.subtle.generateKey({ name: "ECDSA", namedCurve: "P-256" }, true, ["sign", "verify"])) as CryptoKeyPair;
  const priv = (await crypto.subtle.exportKey("jwk", pair.privateKey)) as JsonWebKey;
  const jwk: PublicJwk = { kty: "EC", crv: "P-256", x: priv.x as string, y: priv.y as string };
  const jkt = await thumbprintOf(jwk);
  return {
    jwk,
    privateJwk: priv,
    jkt,
    async proof(method, url, o = {}) {
      const header = merge({ typ: "dpop+jwt", alg: "ES256", jwk }, o.header);
      const ath = o.ath ?? (o.accessToken !== undefined ? await sha256b64u(o.accessToken) : undefined);
      const payload = merge(
        {
          jti: o.jti ?? b64u(crypto.getRandomValues(new Uint8Array(16))),
          htm: method,
          htu: url,
          iat: o.iat ?? Math.floor(Date.now() / 1000),
          ...(ath !== undefined ? { ath } : {}),
        },
        o.payload,
      );
      return signJws(pair.privateKey, header, payload);
    },
  };
}
