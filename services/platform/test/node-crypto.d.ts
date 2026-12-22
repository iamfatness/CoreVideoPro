// The two node:crypto calls the tests use (nodejs_compat provides them in the Workers runtime).
// Declared here rather than pulling all of @types/node into the Workers-typed test program.
declare module "node:crypto" {
  export function createHash(algorithm: "sha256"): { update(data: string): { digest(encoding: "base64url"): string } };
  export function generateKeyPairSync(
    type: "ec",
    options: { namedCurve: "P-256" },
  ): { publicKey: { export(o: { format: "jwk" }): JsonWebKey }; privateKey: { export(o: { format: "jwk" }): JsonWebKey } };
}
