// Leases (R41, R42, R27-R29; spec 8.1-8.4, 8.6; docs/reference/platform-api.md C2). Every fixture is
// fresh (new people, new orgs, new machine keys), so tests share D1 safely.
//
// Trial ruling (spec 8.6): with no free seat a Pro or Edge machine still signs in and renews, with a
// signed `trial` lease that holds no seat. Only `licensed` leases are rows in `leases`, and only live
// licensed rows count as seats in use.
import { env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import "../src/index";
import { renewLease, takeSeat } from "../src/leases/leases";
import type { MachineRow } from "../src/machines/machines";
import { loadSigningKeys, type SigningKeys } from "../src/tokens/keys";
import { newId, sha256Hex } from "../src/lib/crypto";
import { TokenError, verifyLease, type Jwks, type LeaseClaims } from "../src/verify";
import { mg } from "./helpers";
import { machineKey } from "./machineKey";
import {
  acceptAs,
  call,
  deviceCode,
  expectJson,
  grantAs,
  inviteAs,
  licenceGranterActor,
  machineCall,
  platformAdminActor,
  pollToken,
  signInActor,
  signInMachine,
  smallOrg,
  type Actor,
  type MachineGrantBody,
} from "./world";

type Pool = { purchased: number; granted: number; in_use: number; available: number };
type LeaseBody = { lease: string; renew_after: string; expires: string; tier: "licensed" | "trial"; reason?: string };
type Machine = Awaited<ReturnType<typeof signInMachine>>;

const HOUR = 3600_000;

async function jwks(): Promise<Jwks> {
  return (await mg("/.well-known/jwks.json")).json();
}

async function claimsOf(lease: string, jkt: string, nowS = Math.floor(Date.now() / 1000)): Promise<LeaseClaims> {
  return verifyLease(lease, { jwks: await jwks(), issuer: env.ISSUER, nowS, jkt });
}

async function proSeats(actor: Actor): Promise<Pool> {
  return (await expectJson<{ seats: { pro: Pool } }>(await call(actor, "GET", "/api/org"), 200)).seats.pro;
}

/** An org (owner, admin, member with `pro`) and a licence granter who gave it these grants. */
async function orgWith(label: string, grants: { product: string; quantity: number }[]): Promise<Awaited<ReturnType<typeof smallOrg>> & { granter: Actor; grants: string[] }> {
  const o = await smallOrg(label);
  const granter = await licenceGranterActor(`${label}-granter`);
  const ids: string[] = [];
  for (const g of grants) ids.push(await grantAs(granter, { org_id: o.org_id, ...g }));
  return { ...o, granter, grants: ids };
}

function renew(m: Machine): Promise<Response> {
  return machineCall(m.key, "POST", "/api/machine/lease", { access: m.access, body: {} });
}

async function leaseRow(machine_id: string): Promise<Record<string, unknown> | null> {
  return env.DB.prepare("SELECT * FROM leases WHERE machine_id = ?").bind(machine_id).first();
}

async function auditOf(org_id: string, like: string): Promise<{ actor_kind: string; actor_id: string | null; action: string; target: string | null; outcome: string; detail: string | null }[]> {
  const { results } = await env.DB.prepare("SELECT actor_kind, actor_id, action, target, outcome, detail FROM audit WHERE org_id = ? AND action LIKE ? ORDER BY id")
    .bind(org_id, like)
    .all<{ actor_kind: string; actor_id: string | null; action: string; target: string | null; outcome: string; detail: string | null }>();
  return results;
}

async function approve(as: Actor, user_code: string): Promise<{ machine: { id: string; name: string }; tier: string; reason?: string }> {
  return expectJson(await call(as, "POST", "/api/activate/approve", { user_code }), 200);
}

describe("leases", () => {
  it("approval takes a seat; in_use and available follow", async () => {
    const o = await orgWith("ls-take", [{ product: "pro", quantity: 2 }]);
    expect(await proSeats(o.admin)).toEqual({ purchased: 0, granted: 2, in_use: 0, available: 2 });
    const key = await machineKey();
    const code = await deviceCode(key);
    const ok = await approve(o.member, code.user_code);
    expect(ok).toEqual({ machine: { id: expect.stringMatching(/^m_/), name: "Studio PC" }, tier: "licensed" });
    expect(await proSeats(o.admin)).toEqual({ purchased: 0, granted: 2, in_use: 1, available: 1 });
    // Approving again answers the same machine and tier.
    expect(await approve(o.member, code.user_code)).toEqual(ok);
    const grant = await expectJson<MachineGrantBody>(await pollToken(key, code.device_code), 200);
    const c = await claimsOf(grant.lease, key.jkt);
    expect(c).toMatchObject({ tier: "licensed", product: "pro", kind: "venue", machine: grant.machine_id, org: o.org_id });
    // One row per machine, holding the signed lease's values.
    const row = await leaseRow(grant.machine_id);
    expect(row).toMatchObject({ lid: c.lid, org_id: o.org_id, product: "pro", kind: "venue", issued_at: c.issued * 1000, renew_after: c.renew_after * 1000, expires_at: c.expires * 1000, released_at: null });
    expect(await proSeats(o.admin)).toEqual({ purchased: 0, granted: 2, in_use: 1, available: 1 });
    expect(await auditOf(o.org_id, "lease.%")).toEqual([{ actor_kind: "person", actor_id: o.member.person_id, action: "lease.take", target: grant.machine_id, outcome: "ok", detail: "pro" }]);
  });

  it("no free seat: approval completes with a trial lease; lookup shows holders to admins only", async () => {
    const o = await orgWith("ls-full", [{ product: "pro", quantity: 1 }]);
    const holder = await signInMachine(o.member, { name: "Holder" });
    const key = await machineKey();
    const code = await deviceCode(key);
    const asMember = await expectJson<{ org: Record<string, unknown>; can_approve: boolean }>(await call(o.member, "POST", "/api/activate/lookup", { user_code: code.user_code }), 200);
    expect(asMember.org.seats).toEqual({ in_use: 1, available: 0 });
    expect(asMember.org.holders).toBeUndefined();
    expect(asMember.can_approve).toBe(true);
    const asAdmin = await expectJson<{ org: { holders: unknown[] } }>(await call(o.admin, "POST", "/api/activate/lookup", { user_code: code.user_code }), 200);
    const holderLease = await claimsOf(holder.grant.lease, holder.key.jkt);
    expect(asAdmin.org.holders).toEqual([{ id: holder.machine_id, name: "Holder", os: "windows", last_seen_at: expect.any(String), lease_expires: new Date(holderLease.expires * 1000).toISOString() }]);
    // Approval still completes, and says there is no free seat.
    const res = await approve(o.member, code.user_code);
    expect(res).toEqual({ machine: { id: expect.stringMatching(/^m_/), name: "Studio PC" }, tier: "trial", reason: "no-free-seats" });
    const grant = await expectJson<MachineGrantBody>(await pollToken(key, code.device_code), 200);
    const c = await claimsOf(grant.lease, key.jkt);
    expect(c).toMatchObject({ tier: "trial", product: "pro", kind: "venue", machine: grant.machine_id });
    expect(c.expires - c.issued).toBe(1_209_600);
    expect(await leaseRow(grant.machine_id)).toBeNull();
    expect(await proSeats(o.admin)).toEqual({ purchased: 0, granted: 1, in_use: 1, available: 0 });
    // Trial renewals stay trial, hold no seat, and are not audited again.
    const trial = { ...holder, machine_id: grant.machine_id, key, access: grant.access_token } as Machine;
    for (let i = 0; i < 2; i++) {
      const r = await expectJson<LeaseBody>(await renew(trial), 200);
      expect(r).toMatchObject({ tier: "trial", reason: "no-free-seats" });
      expect((await claimsOf(r.lease, key.jkt)).tier).toBe("trial");
    }
    expect(await leaseRow(grant.machine_id)).toBeNull();
    expect((await auditOf(o.org_id, "lease.refused")).map((r) => [r.actor_kind, r.target, r.outcome, r.detail])).toEqual([["person", grant.machine_id, "denied", "no-free-seats"]]);
    // A seat frees: the trial machine's next renewal is licensed (spec 8.2: the watermark goes at once).
    await expectJson(await call(o.admin, "POST", `/api/org/machines/${holder.machine_id}/release`), 200);
    const now = await expectJson<LeaseBody>(await renew(trial), 200);
    expect(now.tier).toBe("licensed");
    expect(now.reason).toBeUndefined();
    expect((await claimsOf(now.lease, key.jkt)).tier).toBe("licensed");
    expect(await proSeats(o.admin)).toMatchObject({ in_use: 1, available: 0 });
    expect((await auditOf(o.org_id, "lease.take")).at(-1)).toMatchObject({ actor_kind: "machine", actor_id: grant.machine_id, target: grant.machine_id });
  });

  it("concurrent takes on the last seat: one licensed lease and one trial lease", async () => {
    const o = await orgWith("ls-race", [{ product: "pro", quantity: 1 }]);
    const keys = [await machineKey(), await machineKey()];
    const codes = [await deviceCode(keys[0]), await deviceCode(keys[1])];
    const res = await Promise.all([call(o.member, "POST", "/api/activate/approve", { user_code: codes[0].user_code }), call(o.admin, "POST", "/api/activate/approve", { user_code: codes[1].user_code })]);
    expect(res.map((r) => r.status)).toEqual([200, 200]);
    const tiers = await Promise.all(res.map(async (r) => ((await r.json()) as { tier: string }).tier));
    expect(tiers.sort()).toEqual(["licensed", "trial"]);
    expect((await proSeats(o.admin)).in_use).toBe(1);
    const grants = await Promise.all([0, 1].map(async (i) => expectJson<MachineGrantBody>(await pollToken(keys[i], codes[i].device_code), 200)));
    const leaseTiers = await Promise.all([0, 1].map(async (i) => (await claimsOf(grants[i].lease, keys[i].jkt)).tier));
    expect(leaseTiers.sort()).toEqual(["licensed", "trial"]);
    expect((await proSeats(o.admin)).in_use).toBe(1);
  });

  it("racing polls write one lease row", async () => {
    const o = await orgWith("ls-polls", [{ product: "pro", quantity: 1 }]);
    const key = await machineKey();
    const code = await deviceCode(key);
    const { machine } = await approve(o.member, code.user_code);
    const polls = await Promise.all([1, 2, 3].map(() => pollToken(key, code.device_code)));
    expect(polls.map((r) => r.status).sort()).toEqual([200, 400, 400]);
    const won = (await polls.find((r) => r.status === 200)?.json()) as MachineGrantBody;
    expect((await claimsOf(won.lease, key.jkt)).tier).toBe("licensed");
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM leases WHERE org_id = ?").bind(o.org_id).first("n")).toBe(1);
    expect(await leaseRow(machine.id)).toMatchObject({ released_at: null });
    expect((await proSeats(o.admin)).in_use).toBe(1);
  });

  it("venue lease renews for 14 days, cloud for 6 h", async () => {
    const o = await orgWith("ls-kinds", [{ product: "pro", quantity: 2 }]);
    for (const [kind, ttl, renewAfter] of [
      ["venue", 1_209_600, 86_400],
      ["cloud", 21_600, 3_600],
    ] as const) {
      const m = await signInMachine(o.member, { kind_hint: kind });
      const r = await expectJson<LeaseBody>(await renew(m), 200);
      expect(Object.keys(r).sort()).toEqual(["expires", "lease", "renew_after", "tier"]);
      const c = await claimsOf(r.lease, m.key.jkt);
      expect(c).toMatchObject({ kind, tier: "licensed", machine: m.machine_id, org: o.org_id, product: "pro", jkt: m.key.jkt });
      expect(c.expires - c.issued).toBe(ttl);
      expect(c.renew_after - c.issued).toBe(renewAfter);
      expect(r.expires).toBe(new Date(c.expires * 1000).toISOString());
      expect(r.renew_after).toBe(new Date(c.renew_after * 1000).toISOString());
      expect(await leaseRow(m.machine_id)).toMatchObject({ lid: c.lid, kind, expires_at: c.expires * 1000, renew_after: c.renew_after * 1000 });
      // R43 shows the live lease.
      expect(await expectJson(await machineCall(m.key, "GET", "/api/machine/me", { access: m.access }), 200)).toMatchObject({ lease: { expires: r.expires, renew_after: r.renew_after } });
    }
    // Renewals are not audited (hourly cloud renewals would flood the log): only the two takes.
    expect((await auditOf(o.org_id, "lease.%")).map((r) => r.action)).toEqual(["lease.take", "lease.take"]);
  });

  it("admin kind change applies at next renewal (R28), and R27 lists machines with their lease", async () => {
    const o = await orgWith("ls-kind", [{ product: "pro", quantity: 1 }]);
    const m = await signInMachine(o.member, { name: "Rack 1" });
    const listed = await expectJson<{ machines: Record<string, unknown>[] }>(await call(o.admin, "GET", "/api/org/machines"), 200);
    const first = await claimsOf(m.grant.lease, m.key.jkt);
    expect(listed.machines).toEqual([
      {
        id: m.machine_id,
        name: "Rack 1",
        product: "pro",
        os: "windows",
        kind: "venue",
        status: "active",
        show_id: null,
        signed_in_by: o.member.person_id,
        last_seen_at: expect.any(String),
        lease: { expires: new Date(first.expires * 1000).toISOString(), renew_after: new Date(first.renew_after * 1000).toISOString() },
      },
    ]);
    const updated = await expectJson<{ machine: Record<string, unknown> }>(await call(o.admin, "POST", `/api/org/machines/${m.machine_id}`, { kind: "cloud", name: "Rack One" }), 200);
    expect(updated.machine).toMatchObject({ id: m.machine_id, kind: "cloud", name: "Rack One" });
    // The current lease is untouched until the next renewal.
    expect(await leaseRow(m.machine_id)).toMatchObject({ kind: "venue" });
    const r = await expectJson<LeaseBody>(await renew(m), 200);
    const c = await claimsOf(r.lease, m.key.jkt);
    expect(c.kind).toBe("cloud");
    expect(c.expires - c.issued).toBe(21_600);
    expect(await leaseRow(m.machine_id)).toMatchObject({ kind: "cloud" });
    // Bad patches.
    for (const [body, error] of [
      [{}, "nothing-to-change"],
      [{ kind: "datacentre" }, "bad-kind"],
      [{ name: "" }, "bad-name"],
      [{ name: "x".repeat(81) }, "bad-name"],
    ] as const) {
      expect(await expectJson(await call(o.admin, "POST", `/api/org/machines/${m.machine_id}`, body), 400), JSON.stringify(body)).toEqual({ error });
    }
    expect(await expectJson(await call(o.admin, "POST", `/api/org/machines/${m.machine_id}`, { show_id: "s_AAAAAAAAAAAAAAAA" }), 404)).toEqual({ error: "not-found" });
    expect(await expectJson(await call(o.admin, "POST", "/api/org/machines/m_AAAAAAAAAAAAAAAA", { name: "x" }), 404)).toEqual({ error: "not-found" });
    // Members cannot list or change machines.
    expect((await call(o.member, "GET", "/api/org/machines")).status).toBe(403);
    expect(await auditOf(o.org_id, "machine.update")).toEqual([{ actor_kind: "person", actor_id: o.admin.person_id, action: "machine.update", target: m.machine_id, outcome: "ok", detail: "name,kind" }]);
  });

  it("expired lease frees the seat without any call", async () => {
    const o = await orgWith("ls-expire", [{ product: "pro", quantity: 1 }]);
    const m = await signInMachine(o.member, { kind_hint: "cloud" });
    const c = await claimsOf(m.grant.lease, m.key.jkt);
    const other = { machine_id: newId("m"), org_id: o.org_id, product: "pro" as const, kind: "cloud" as const };
    expect(await takeSeat(env.DB, other, c.expires * 1000 - 1000)).toBe("trial");
    expect(await takeSeat(env.DB, other, c.issued * 1000 + 6 * HOUR + 1000)).toBe("licensed");
  });

  it("seat count below use: nobody renews licensed, nobody is kicked", async () => {
    const o = await orgWith("ls-over", [
      { product: "pro", quantity: 1 },
      { product: "pro", quantity: 1 },
    ]);
    const m1 = await signInMachine(o.member, { name: "One" });
    const m2 = await signInMachine(o.member, { name: "Two" });
    const old = [await claimsOf(m1.grant.lease, m1.key.jkt), await claimsOf(m2.grant.lease, m2.key.jkt)];
    await expectJson(await call(o.granter, "POST", `/api/platform/grants/${o.grants[1]}/end`), 200);
    expect(await proSeats(o.admin)).toEqual({ purchased: 0, granted: 1, in_use: 2, available: 0 });
    for (let round = 0; round < 2; round++) {
      for (const m of [m1, m2]) {
        const r = await expectJson<LeaseBody>(await renew(m), 200);
        expect(r).toMatchObject({ tier: "trial", reason: "seats-over-limit" });
        expect((await claimsOf(r.lease, m.key.jkt)).tier).toBe("trial");
      }
    }
    // Nobody is kicked: the licensed rows are not shortened, keep counting, and the old leases still verify until they expire.
    expect(await proSeats(o.admin)).toMatchObject({ in_use: 2, available: 0 });
    for (const [i, m] of [m1, m2].entries()) {
      expect(await leaseRow(m.machine_id)).toMatchObject({ expires_at: old[i].expires * 1000, released_at: null });
      const lease = i === 0 ? m1.grant.lease : m2.grant.lease;
      expect((await claimsOf(lease, m.key.jkt, old[i].expires - 1)).tier).toBe("licensed");
      await expect(claimsOf(lease, m.key.jkt, old[i].expires)).rejects.toThrow(TokenError);
    }
    // Falling to trial is audited once per machine, not on every renewal.
    expect((await auditOf(o.org_id, "lease.refused")).map((r) => [r.actor_kind, r.target, r.detail]).sort()).toEqual(
      [
        ["machine", m1.machine_id, "seats-over-limit"],
        ["machine", m2.machine_id, "seats-over-limit"],
      ].sort(),
    );
    // An admin releases one; the other renews licensed.
    expect(await expectJson(await call(o.admin, "POST", `/api/org/machines/${m1.machine_id}/release`), 200)).toEqual({ released: true });
    const r2 = await expectJson<LeaseBody>(await renew(m2), 200);
    expect(r2.tier).toBe("licensed");
    expect(await proSeats(o.admin)).toEqual({ purchased: 0, granted: 1, in_use: 1, available: 0 });
  });

  it("sign-out frees the seat at once and kills refresh", async () => {
    const o = await orgWith("ls-signout", [{ product: "pro", quantity: 1 }]);
    const m = await signInMachine(o.member);
    expect((await proSeats(o.admin)).in_use).toBe(1);
    const res = await machineCall(m.key, "POST", "/api/machine/sign-out", { access: m.access });
    expect(res.status).toBe(204);
    expect(await res.text()).toBe("");
    expect((await proSeats(o.admin)).in_use).toBe(0);
    expect(await leaseRow(m.machine_id)).toMatchObject({ released_at: expect.any(Number) });
    expect(await expectJson(await machineCall(m.key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token: m.refresh } }), 400)).toEqual({ error: "invalid_grant" });
    expect(await env.DB.prepare("SELECT status FROM machines WHERE id = ?").bind(m.machine_id).first("status")).toBe("signed_out");
    expect(await env.DB.prepare("SELECT org_id FROM revocations WHERE kind = 'machine' AND value = ?").bind(m.machine_id).first("org_id")).toBe(o.org_id);
    expect((await auditOf(o.org_id, "%")).filter((r) => r.action === "machine.revoke" || r.action === "lease.release").map((r) => [r.action, r.actor_kind, r.actor_id, r.detail])).toEqual([
      ["machine.revoke", "machine", m.machine_id, "signed_out"],
      ["lease.release", "machine", m.machine_id, "pro"],
    ]);
    // The token is dead too: the machine guard refuses it.
    expect(await expectJson(await machineCall(m.key, "POST", "/api/machine/sign-out", { access: m.access }), 403)).toEqual({ error: "machine-revoked" });
  });

  it("release seat (admin) does the same for a gone machine", async () => {
    const o = await orgWith("ls-release", [{ product: "pro", quantity: 1 }]);
    const m = await signInMachine(o.member);
    // Members cannot release.
    expect(await expectJson(await call(o.member, "POST", `/api/org/machines/${m.machine_id}/release`), 403)).toEqual({ error: "admin-only" });
    expect((await proSeats(o.admin)).in_use).toBe(1);
    expect(await expectJson(await call(o.admin, "POST", `/api/org/machines/${m.machine_id}/release`), 200)).toEqual({ released: true });
    expect((await proSeats(o.admin)).in_use).toBe(0);
    expect(await env.DB.prepare("SELECT status FROM machines WHERE id = ?").bind(m.machine_id).first("status")).toBe("released");
    expect(await expectJson(await machineCall(m.key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token: m.refresh } }), 400)).toEqual({ error: "invalid_grant" });
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM revocations WHERE kind = 'machine' AND value = ?").bind(m.machine_id).first("n")).toBe(1);
    // Idempotent; unknown ids are 404.
    expect(await expectJson(await call(o.admin, "POST", `/api/org/machines/${m.machine_id}/release`), 200)).toEqual({ released: true });
    expect(await expectJson(await call(o.admin, "POST", "/api/org/machines/m_AAAAAAAAAAAAAAAA/release"), 404)).toEqual({ error: "not-found" });
    expect((await auditOf(o.org_id, "%")).filter((r) => r.action === "machine.revoke" || r.action === "lease.release").map((r) => [r.action, r.actor_kind, r.actor_id, r.detail])).toEqual([
      ["machine.revoke", "person", o.admin.person_id, "released"],
      ["lease.release", "person", o.admin.person_id, "pro"],
    ]);
  });

  it("any org admin releases a seat whatever products they hold; an acting platform admin too, audited as platform", async () => {
    const o = await orgWith("ls-release-any", [{ product: "pro", quantity: 2 }]);
    const m1 = await signInMachine(o.member);
    const m2 = await signInMachine(o.member);
    // An admin whose membership holds no products (an IT admin) can still release a Pro seat (spec 8.3, 8.4).
    const itAdmin = await signInActor("ls-release-it");
    await acceptAs(itAdmin, (await inviteAs(o.owner, { org_role: "admin", products: [] })).token);
    expect(await expectJson(await call(itAdmin, "POST", `/api/org/machines/${m1.machine_id}/release`), 200)).toEqual({ released: true });
    // Support acting for the org counts as an admin.
    const pa = await platformAdminActor("ls-release-pa");
    await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id: o.org_id }), 200);
    expect(await expectJson(await call(pa, "POST", `/api/org/machines/${m2.machine_id}/release`), 200)).toEqual({ released: true });
    expect((await proSeats(o.admin)).in_use).toBe(0);
    expect((await auditOf(o.org_id, "%")).filter((r) => r.action === "machine.revoke" || r.action === "lease.release").map((r) => [r.action, r.actor_kind, r.actor_id, r.target])).toEqual([
      ["machine.revoke", "person", itAdmin.person_id, m1.machine_id],
      ["lease.release", "person", itAdmin.person_id, m1.machine_id],
      ["machine.revoke", "platform", pa.person_id, m2.machine_id],
      ["lease.release", "platform", pa.person_id, m2.machine_id],
    ]);
  });

  it("racing trial-to-licensed renewals of one machine write one lease.take audit row", async () => {
    const o = await orgWith("ls-take-race", [{ product: "pro", quantity: 1 }]);
    const holder = await signInMachine(o.member);
    const trial = await signInMachine(o.member);
    expect((await claimsOf(trial.grant.lease, trial.key.jkt)).tier).toBe("trial");
    await expectJson(await call(o.admin, "POST", `/api/org/machines/${holder.machine_id}/release`), 200);
    const before = (await auditOf(o.org_id, "lease.take")).length;
    const machine = (await env.DB.prepare("SELECT * FROM machines WHERE id = ?").bind(trial.machine_id).first<MachineRow>()) as MachineRow;
    const keys = (await loadSigningKeys(env)) as SigningKeys;
    const now = Date.now();
    const out = await Promise.all([renewLease(env.DB, keys, machine, now), renewLease(env.DB, keys, machine, now)]);
    expect(out.map((r) => ("tier" in r ? r.tier : r.error))).toEqual(["licensed", "licensed"]);
    expect((await auditOf(o.org_id, "lease.take")).length - before).toBe(1);
    expect((await proSeats(o.admin)).in_use).toBe(1);
  });

  it("re-approving an approved code takes a seat freed since, instead of answering trial", async () => {
    const o = await orgWith("ls-reapprove", [{ product: "pro", quantity: 1 }]);
    const holder = await signInMachine(o.member);
    const key = await machineKey();
    const code = await deviceCode(key);
    const first = await approve(o.member, code.user_code);
    expect(first).toMatchObject({ tier: "trial", reason: "no-free-seats" });
    await expectJson(await call(o.admin, "POST", `/api/org/machines/${holder.machine_id}/release`), 200);
    const again = await approve(o.member, code.user_code);
    expect(again).toEqual({ machine: first.machine, tier: "licensed" });
    expect((await proSeats(o.admin)).in_use).toBe(1);
    // Capped at the code's expiry until it is collected, and audited as a take by the approver.
    const codeExpires = await env.DB.prepare("SELECT expires_at FROM device_codes WHERE device_code_hash = ?").bind(await sha256Hex(code.device_code)).first<number>("expires_at");
    expect((await leaseRow(first.machine.id))?.expires_at).toBe(codeExpires);
    expect((await auditOf(o.org_id, "lease.take")).at(-1)).toMatchObject({ actor_kind: "person", actor_id: o.member.person_id, target: first.machine.id });
    // Asking again while it holds the seat changes nothing.
    const takes = (await auditOf(o.org_id, "lease.take")).length;
    expect(await approve(o.member, code.user_code)).toEqual(again);
    expect((await auditOf(o.org_id, "lease.take")).length).toBe(takes);
    const grant = await expectJson<MachineGrantBody>(await pollToken(key, code.device_code), 200);
    expect((await claimsOf(grant.lease, key.jkt)).tier).toBe("licensed");
    // A consumed code's answer never caps the collected machine's full lease.
    const full = await leaseRow(first.machine.id);
    expect(await approve(o.member, code.user_code)).toEqual(again);
    expect(await leaseRow(first.machine.id)).toEqual(full);
  });

  it("released machine cannot renew (403 machine-revoked) and its old lease is not extended", async () => {
    const o = await orgWith("ls-dead", [{ product: "pro", quantity: 1 }]);
    const m = await signInMachine(o.member);
    const before = await leaseRow(m.machine_id);
    await expectJson(await call(o.admin, "POST", `/api/org/machines/${m.machine_id}/release`), 200);
    expect(await expectJson(await renew(m), 403)).toEqual({ error: "machine-revoked" });
    expect(await leaseRow(m.machine_id)).toMatchObject({ lid: before?.lid, expires_at: before?.expires_at, released_at: expect.any(Number) });
  });

  it("volt-server takes no seat but needs volt on", async () => {
    const o = await orgWith("ls-volt", [{ product: "pro", quantity: 1 }]);
    const key = await machineKey();
    const code = await deviceCode(key, { product: "volt-server", machine: { name: "Newsroom", os: "linux", kind_hint: null } });
    expect(await expectJson(await call(o.owner, "POST", "/api/activate/lookup", { user_code: code.user_code }), 200)).toMatchObject({ can_approve: false, reason: "volt-off" });
    expect(await expectJson(await call(o.owner, "POST", "/api/activate/approve", { user_code: code.user_code }), 409)).toEqual({ error: "volt-off" });
    const volt = await grantAs(o.granter, { org_id: o.org_id, product: "volt", quantity: 1 });
    expect(await expectJson(await call(o.owner, "POST", "/api/activate/lookup", { user_code: code.user_code }), 200)).toMatchObject({ can_approve: true });
    expect(await approve(o.owner, code.user_code)).toMatchObject({ tier: "licensed" });
    const grant = await expectJson<MachineGrantBody>(await pollToken(key, code.device_code), 200);
    expect(await claimsOf(grant.lease, key.jkt)).toMatchObject({ product: "volt-server", tier: "licensed", kind: "venue" });
    const seats = (await expectJson<{ seats: { pro: Pool; edge: Pool; volt: { on: boolean } } }>(await call(o.admin, "GET", "/api/org"), 200)).seats;
    expect(seats).toEqual({ pro: { purchased: 0, granted: 1, in_use: 0, available: 1 }, edge: { purchased: 0, granted: 0, in_use: 0, available: 0 }, volt: { on: true } });
    const m = { key, access: grant.access_token } as Machine;
    expect(await expectJson<LeaseBody>(await renew(m), 200)).toMatchObject({ tier: "licensed" });
    // Volt has no trial: with Volt off the renewal is refused, and the live lease is not shortened.
    const before = await leaseRow(grant.machine_id);
    await expectJson(await call(o.granter, "POST", `/api/platform/grants/${volt}/end`), 200);
    expect(await expectJson(await renew(m), 409)).toEqual({ error: "volt-off" });
    expect(await leaseRow(grant.machine_id)).toEqual(before);
    // A Pro machine still takes the org's one Pro seat.
    const pro = await signInMachine(o.member);
    expect((await claimsOf(pro.grant.lease, pro.key.jkt)).tier).toBe("licensed");
    expect((await proSeats(o.admin)).in_use).toBe(1);
  });

  it("device code that expires unconsumed holds no seat after expiry", async () => {
    const o = await orgWith("ls-pending", [{ product: "pro", quantity: 1 }]);
    const key = await machineKey();
    const code = await deviceCode(key);
    const { machine, tier } = await approve(o.member, code.user_code);
    expect(tier).toBe("licensed");
    const codeExpires = await env.DB.prepare("SELECT expires_at FROM device_codes WHERE device_code_hash = ?").bind(await sha256Hex(code.device_code)).first<number>("expires_at");
    const row = await leaseRow(machine.id);
    expect(row?.expires_at).toBe(codeExpires);
    expect((row?.renew_after as number) <= (codeExpires as number)).toBe(true);
    const other = { machine_id: newId("m"), org_id: o.org_id, product: "pro" as const, kind: "venue" as const };
    expect(await takeSeat(env.DB, other, (codeExpires as number) - 1000)).toBe("trial");
    expect(await takeSeat(env.DB, other, (codeExpires as number) + 1)).toBe("licensed");
  });

  it("a capped take never changes a live row: a re-approval racing the poll cannot shorten the collected lease", async () => {
    const o = await orgWith("ls-cap-live", [{ product: "pro", quantity: 1 }]);
    const key = await machineKey();
    const code = await deviceCode(key, { product: "pro", machine: { name: "Venue", os: "windows", kind_hint: "venue" } });
    const { machine } = await approve(o.member, code.user_code);
    await expectJson<MachineGrantBody>(await pollToken(key, code.device_code), 200);
    const full = await leaseRow(machine.id);
    const codeExpires = (await env.DB.prepare("SELECT expires_at FROM device_codes WHERE device_code_hash = ?").bind(await sha256Hex(code.device_code)).first<number>("expires_at")) as number;
    expect((full?.expires_at as number) > codeExpires).toBe(true);
    // What the re-approval does after its `pending` check if the poll collects in between.
    const take = { machine_id: machine.id, org_id: o.org_id, product: "pro" as const, kind: "venue" as const };
    expect(await takeSeat(env.DB, take, Date.now(), codeExpires)).toBe("licensed");
    expect(await leaseRow(machine.id)).toEqual(full);
    expect((await proSeats(o.admin)).in_use).toBe(1);
    // An uncapped renewal still rewrites the live row (an admin kind change applies, even venue to cloud).
    await expectJson(await call(o.admin, "POST", `/api/org/machines/${machine.id}`, { kind: "cloud" }), 200);
    const m = (await env.DB.prepare("SELECT * FROM machines WHERE id = ?").bind(machine.id).first<MachineRow>()) as MachineRow;
    const r = await renewLease(env.DB, (await loadSigningKeys(env)) as SigningKeys, m, Date.now());
    expect("tier" in r && r.tier).toBe("licensed");
    const after = await leaseRow(machine.id);
    expect(after).toMatchObject({ kind: "cloud" });
    expect((after?.expires_at as number) < (full?.expires_at as number)).toBe(true);
  });

  it("suspending the org frees its seats", async () => {
    const o = await orgWith("ls-suspend", [{ product: "pro", quantity: 2 }]);
    const m = await signInMachine(o.member);
    const pa = await platformAdminActor("ls-suspend-pa");
    await expectJson(await call(pa, "POST", `/api/platform/orgs/${o.org_id}/status`, { status: "suspended" }), 200);
    expect(await leaseRow(m.machine_id)).toMatchObject({ released_at: expect.any(Number) });
    const listed = await expectJson<{ orgs: { id: string; seats: { pro: Pool } }[] }>(await call(pa, "GET", "/api/platform/orgs"), 200);
    expect(listed.orgs.find((x) => x.id === o.org_id)?.seats.pro).toEqual({ purchased: 0, granted: 2, in_use: 0, available: 2 });
    expect((await auditOf(o.org_id, "lease.release")).map((r) => [r.actor_kind, r.actor_id, r.target, r.detail])).toEqual([["platform", pa.person_id, m.machine_id, "org-suspended"]]);
  });
});
