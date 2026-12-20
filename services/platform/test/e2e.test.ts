// End to end: a device signs in exactly as scripts/device-client.mjs does. The script's protocol
// half (scripts/lib/deviceClient.ts) runs here unchanged, with its `fetch` pointed at the Worker;
// only the person's side (R35 approve, in a browser session) is done by the test. Every fixture is
// fresh, so tests share D1 safely.
import { env, exports } from "cloudflare:workers";
import { describe, expect, it } from "vitest";
import { checkLease, createMachineKey, fetchJwks, pollForGrant, renewLease, requestDeviceCode, signOut, type ClientIo, type DeviceState } from "../scripts/lib/deviceClient";
import { freshIp } from "./fakeIdp";
import { ORIGIN } from "./helpers";
import { machineKey } from "./machineKey";
import { call, expectJson, grantAs, licenceGranterActor, machineCall, smallOrg } from "./world";

/** The script's fetch, routed into the Worker (a fresh client IP per call, as separate boxes would be). */
const io: ClientIo = {
  fetch: (url, init) => {
    const headers = new Headers(init?.headers);
    headers.set("cf-connecting-ip", freshIp());
    return exports.default.fetch(new Request(url, { ...init, headers, redirect: "manual" }));
  },
  sleep: async () => {},
};

/** A platform that cannot be reached: every request fails, as with the network down. */
const unreachable: ClientIo = {
  fetch: async () => {
    throw new TypeError("fetch failed (platform unreachable)");
  },
  sleep: async () => {},
};

const nowS = () => Math.floor(Date.now() / 1000);

/** An org with one free `pro` seat, its member signed in; then the script's sign-in with approval in between. */
async function signedInDevice(label: string): Promise<{ state: DeviceState; org: Awaited<ReturnType<typeof smallOrg>> }> {
  const org = await smallOrg(label);
  const granter = await licenceGranterActor(`${label}-granter`);
  await grantAs(granter, { org_id: org.org_id, product: "pro", quantity: 1 });

  const key = await createMachineKey();
  const code = await requestDeviceCode(io, ORIGIN, key, { product: "pro", name: `${label} box`, os: "windows", kind_hint: "venue" });
  expect(code.user_code).toMatch(/^[A-Z]{4}-[A-Z]{4}$/);
  expect(code.verification_uri_complete).toContain(code.user_code);

  // The person approves in their browser session (R35), in their current org.
  await expectJson(await call(org.member, "POST", "/api/activate/approve", { user_code: code.user_code }), 200);

  const state = await pollForGrant(io, ORIGIN, key, code, { issuer: env.ISSUER });
  return { state, org };
}

describe("device client end to end", () => {
  it("device sign-in end to end: code → approve in browser session → token → lease verifies offline → renew → sign-out", async () => {
    const { state, org } = await signedInDevice("e2e-main");
    expect(state.machine_id).toMatch(/^m_/);
    expect(state.org).toEqual({ id: org.org_id, name: org.name });
    expect(state.kind).toBe("venue");
    expect(state.key.d).toBeTypeOf("string");

    // The JWKS is fetched once and cached; the check itself is offline.
    const jwks = await fetchJwks(io, ORIGIN);
    const first = await checkLease(state, jwks, nowS());
    expect(first).toMatchObject({ valid: true, tier: "licensed", product: "pro", kind: "venue", machine: state.machine_id, org: org.org_id });
    if (!first.valid) throw new Error("unreachable");
    expect(first.expires).toBe(new Date(first.claims.expires * 1000).toISOString());

    // Renew (R41): a fresh lease for the same machine, still licensed.
    const before = state.lease;
    const renewed = await renewLease(io, state);
    expect(renewed.tier).toBe("licensed");
    expect(state.lease).toBe(renewed.lease);
    expect(state.lease).not.toBe(before);
    expect(await checkLease(state, jwks, nowS())).toMatchObject({ valid: true, tier: "licensed" });

    // Renew with an expired access token: the client refreshes (R40, rotating the credential) and retries.
    const oldRefresh = state.refresh;
    state.access = "expired.access.token";
    await renewLease(io, state);
    expect(state.refresh).not.toBe(oldRefresh);
    expect(state.access).not.toBe("expired.access.token");
    expect(await checkLease(state, jwks, nowS())).toMatchObject({ valid: true });

    // Sign-out (R42): the seat is free at once and the credentials are dead.
    const seatsBefore = (await expectJson<{ seats: { pro: { in_use: number } } }>(await call(org.owner, "GET", "/api/org"), 200)).seats.pro.in_use;
    expect(seatsBefore).toBe(1);
    await signOut(io, state);
    expect((await expectJson<{ seats: { pro: { in_use: number } } }>(await call(org.owner, "GET", "/api/org"), 200)).seats.pro.in_use).toBe(0);
    await expect(renewLease(io, state)).rejects.toThrow(/machine-revoked|invalid_grant/);
  });

  it("a lease copied to another key fails verifyLease (wrong-machine)", async () => {
    const { state } = await signedInDevice("e2e-copy");
    const jwks = await fetchJwks(io, ORIGIN);
    expect(await checkLease(state, jwks, nowS())).toMatchObject({ valid: true });

    // Another box holding its own key and the first box's lease.
    const other = await createMachineKey();
    const copied: DeviceState = { ...state, key: other };
    expect(await checkLease(copied, jwks, nowS())).toEqual({ valid: false, reason: "wrong-machine" });

    // And the copied lease cannot be renewed with the other key either (its proof does not match cnf.jkt).
    const stranger = await machineKey();
    expect((await machineCall(stranger, "POST", "/api/machine/lease", { access: state.access, body: {} })).status).toBe(401);
  });

  it("lease keeps verifying with the platform unreachable (JWKS from cache only)", async () => {
    const { state } = await signedInDevice("e2e-offline");
    // The cache as the script stores it: JSON on disk.
    const cached = JSON.parse(JSON.stringify(await fetchJwks(io, ORIGIN)));
    const saved: DeviceState = JSON.parse(JSON.stringify(state));

    // The platform is gone: online calls fail, the global fetch is poisoned so any hidden fetch would throw.
    await expect(renewLease(unreachable, saved)).rejects.toThrow(/unreachable/);
    const realFetch = globalThis.fetch;
    let fetches = 0;
    globalThis.fetch = async () => {
      fetches += 1;
      throw new TypeError("no network");
    };
    try {
      const res = await checkLease(saved, cached, nowS());
      expect(res).toMatchObject({ valid: true, tier: "licensed" });
      // Past its expiry the same check fails, still without a fetch.
      if (!res.valid) throw new Error("unreachable");
      expect(await checkLease(saved, cached, res.claims.expires)).toEqual({ valid: false, reason: "expired" });
    } finally {
      globalThis.fetch = realFetch;
    }
    expect(fetches).toBe(0);
  });
});
