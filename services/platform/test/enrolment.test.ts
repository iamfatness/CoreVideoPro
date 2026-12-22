// Enrolment tokens (R30-R32) and enrolment (R39; spec 7.2 "Enrolment tokens", 8.1, 8.6). Every
// fixture is fresh (new people, new orgs, new machine keys), so tests share D1 safely.
//
// Trial ruling (spec 8.6): with no free seat an enrolling `pro` / `edge` machine still signs in, on
// a `trial` lease; the token's use is counted all the same (the token bounds machines, not seats).
import { env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import "../src/index";
import { sha256Hex } from "../src/lib/crypto";
import { verifyLease, type Jwks, type LeaseClaims } from "../src/verify";
import { mg } from "./helpers";
import { machineKey } from "./machineKey";
import {
  call,
  createShowAs,
  enrolCall,
  enrolmentTokenAs,
  expectJson,
  grantAs,
  licenceGranterActor,
  machineCall,
  platformAdminActor,
  smallOrg,
  type Actor,
  type MachineGrantBody,
} from "./world";

type Pool = { purchased: number; granted: number; in_use: number; available: number };
type TokenView = { id: string; product: string; show_id: string | null; expires_at: string; max_uses: number; uses: number; revoked_at: string | null; note: string | null };

const TOKEN_RE = /^cve_[A-Za-z0-9_-]{43}$/;

async function jwks(): Promise<Jwks> {
  return (await mg("/.well-known/jwks.json")).json();
}

async function claimsOf(lease: string, jkt: string): Promise<LeaseClaims> {
  return verifyLease(lease, { jwks: await jwks(), issuer: env.ISSUER, nowS: Math.floor(Date.now() / 1000), jkt });
}

async function seats(actor: Actor): Promise<{ pro: Pool; edge: Pool; volt: { on: boolean } }> {
  return (await expectJson<{ seats: { pro: Pool; edge: Pool; volt: { on: boolean } } }>(await call(actor, "GET", "/api/org"), 200)).seats;
}

async function orgWith(label: string, grants: { product: string; quantity: number }[]): Promise<Awaited<ReturnType<typeof smallOrg>>> {
  const o = await smallOrg(label);
  const granter = await licenceGranterActor(`${label}-granter`);
  for (const g of grants) await grantAs(granter, { org_id: o.org_id, ...g });
  return o;
}

async function tokens(admin: Actor): Promise<TokenView[]> {
  return (await expectJson<{ tokens: TokenView[] }>(await call(admin, "GET", "/api/org/enrolment-tokens"), 200)).tokens;
}

async function uses(id: string): Promise<number> {
  return (await env.DB.prepare("SELECT uses FROM enrolment_tokens WHERE id = ?").bind(id).first<number>("uses")) as number;
}

async function machineCount(org_id: string): Promise<number> {
  return (await env.DB.prepare("SELECT COUNT(*) AS n FROM machines WHERE org_id = ?").bind(org_id).first<number>("n")) as number;
}

async function auditRows(org_id: string): Promise<{ actor_kind: string; actor_id: string | null; actor_label: string | null; action: string; target: string | null; outcome: string; detail: string | null }[]> {
  const { results } = await env.DB.prepare("SELECT actor_kind, actor_id, actor_label, action, target, outcome, detail FROM audit WHERE org_id = ? ORDER BY id").bind(org_id).all<{
    actor_kind: string;
    actor_id: string | null;
    actor_label: string | null;
    action: string;
    target: string | null;
    outcome: string;
    detail: string | null;
  }>();
  return results;
}

describe("enrolment tokens", () => {
  it("enrolment token is shown once; list never returns it", async () => {
    const o = await orgWith("et-once", [{ product: "pro", quantity: 1 }]);
    const show = await createShowAs(o.owner, { name: "Cloud show" });
    const before = Date.now();
    const created = await enrolmentTokenAs(o.admin, { product: "pro", show_id: show.id, expires_in_hours: 48, max_uses: 3, note: "Render farm" });
    expect(created.id).toMatch(/^et_[A-Za-z0-9_-]{16}$/);
    expect(created.token).toMatch(TOKEN_RE);
    // Stored as SHA-256 hex only.
    const row = await env.DB.prepare("SELECT * FROM enrolment_tokens WHERE id = ?").bind(created.id).first<Record<string, unknown>>();
    expect(row).toMatchObject({ org_id: o.org_id, token_hash: await sha256Hex(created.token), product: "pro", show_id: show.id, max_uses: 3, uses: 0, note: "Render farm", created_by: o.admin.person_id, revoked_at: null });
    expect(JSON.stringify(row)).not.toContain(created.token);
    const exp = row?.expires_at as number;
    expect(exp).toBeGreaterThanOrEqual(before + 48 * 3600_000);
    expect(exp).toBeLessThanOrEqual(Date.now() + 48 * 3600_000);

    const res = await call(o.admin, "GET", "/api/org/enrolment-tokens");
    const text = await res.text();
    expect(res.status).toBe(200);
    expect(text).not.toContain(created.token);
    expect(text).not.toContain(await sha256Hex(created.token));
    expect(JSON.parse(text)).toEqual({ tokens: [{ id: created.id, product: "pro", show_id: show.id, expires_at: new Date(exp).toISOString(), max_uses: 3, uses: 0, revoked_at: null, note: "Render farm" }] });

    // Revoke: idempotent, listed with revoked_at, audited once each way.
    expect(await expectJson(await call(o.admin, "POST", `/api/org/enrolment-tokens/${created.id}/revoke`), 200)).toEqual({ revoked: true });
    expect(await expectJson(await call(o.owner, "POST", `/api/org/enrolment-tokens/${created.id}/revoke`), 200)).toEqual({ revoked: true });
    expect((await tokens(o.owner))[0].revoked_at).toEqual(expect.any(String));
    const audit = (await auditRows(o.org_id)).filter((r) => r.action.startsWith("enrolment-token."));
    expect(audit.map((r) => [r.action, r.actor_kind, r.actor_id, r.target, r.detail])).toEqual([
      ["enrolment-token.create", "person", o.admin.person_id, created.id, "pro"],
      ["enrolment-token.revoke", "person", o.admin.person_id, created.id, null],
    ]);
    const all = JSON.stringify(await auditRows(o.org_id));
    expect(all).not.toContain(created.token);
    expect(all).not.toContain(await sha256Hex(created.token));
    expect(all).not.toContain("Render farm");
  });

  it("R30-R32 are org-admin routes; R31 validates its body", async () => {
    const o = await smallOrg("et-admin");
    for (const [method, path] of [
      ["GET", "/api/org/enrolment-tokens"],
      ["POST", "/api/org/enrolment-tokens"],
      ["POST", "/api/org/enrolment-tokens/et_AAAAAAAAAAAAAAAA/revoke"],
    ] as const) {
      expect(await expectJson(await call(o.member, method, path, { product: "pro", expires_in_hours: 1, max_uses: 1 }), 403)).toEqual({ error: "admin-only" });
    }
    const bad = async (body: Record<string, unknown>, error: string) =>
      expect(await expectJson(await call(o.admin, "POST", "/api/org/enrolment-tokens", { product: "pro", expires_in_hours: 1, max_uses: 1, ...body }), 400)).toEqual({ error });
    await bad({ product: "volt" }, "bad-product");
    await bad({ product: undefined }, "bad-product");
    await bad({ expires_in_hours: 0 }, "bad-expires");
    await bad({ expires_in_hours: 2161 }, "bad-expires");
    await bad({ expires_in_hours: 1.5 }, "bad-expires");
    await bad({ max_uses: 0 }, "bad-max-uses");
    await bad({ max_uses: 1001 }, "bad-max-uses");
    await bad({ note: "x".repeat(201) }, "bad-note");
    await bad({ note: "a\u0000b" }, "bad-note");
    // Limits are inclusive.
    await enrolmentTokenAs(o.admin, { product: "volt-server", expires_in_hours: 2160, max_uses: 1000 });
    await enrolmentTokenAs(o.admin, { product: "edge", expires_in_hours: 1, max_uses: 1, note: null });
    // An unknown or malformed id is 404.
    expect((await call(o.admin, "POST", "/api/org/enrolment-tokens/et_AAAAAAAAAAAAAAAA/revoke")).status).toBe(404);
    expect((await call(o.admin, "POST", "/api/org/enrolment-tokens/nope/revoke")).status).toBe(404);
  });

  it("an acting platform admin cannot create a token (403 acting-not-allowed); it may list and revoke, audited as platform", async () => {
    const o = await smallOrg("et-acting");
    const t = await enrolmentTokenAs(o.admin, { product: "edge" });
    const pa = await platformAdminActor("et-acting-pa");
    await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id: o.org_id }), 200);
    // Acting is support, never a way to a machine credential (as R14, R16, R35).
    const refused = await call(pa, "POST", "/api/org/enrolment-tokens", { product: "edge", expires_in_hours: 1, max_uses: 1 });
    const text = await refused.text();
    expect(refused.status).toBe(403);
    expect(JSON.parse(text)).toEqual({ error: "acting-not-allowed" });
    expect(text).not.toContain("cve_");
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM enrolment_tokens WHERE org_id = ?").bind(o.org_id).first("n")).toBe(1);
    // Listing never shows a token; revoking only takes a credential away.
    expect((await tokens(pa)).map((x) => x.id)).toEqual([t.id]);
    await expectJson(await call(pa, "POST", `/api/org/enrolment-tokens/${t.id}/revoke`), 200);
    expect((await auditRows(o.org_id)).filter((r) => r.action.startsWith("enrolment-token.")).map((r) => [r.action, r.actor_kind, r.actor_id])).toEqual([
      ["enrolment-token.create", "person", o.admin.person_id],
      ["enrolment-token.revoke", "platform", pa.person_id],
    ]);
  });

  it("enrolment token for a show of another org is 404 at creation; an archived show too", async () => {
    const a = await smallOrg("et-show-a");
    const b = await smallOrg("et-show-b");
    const theirs = await createShowAs(a.owner, { name: "A show" });
    const r = await call(b.admin, "POST", "/api/org/enrolment-tokens", { product: "pro", show_id: theirs.id, expires_in_hours: 1, max_uses: 1 });
    const text = await r.text();
    expect(r.status).toBe(404);
    expect(JSON.parse(text)).toEqual({ error: "not-found" });
    expect(text).not.toContain(theirs.name);
    const mine = await createShowAs(b.owner, { name: "B archived" });
    await expectJson(await call(b.owner, "POST", `/api/org/shows/${mine.id}`, { archived: true }), 200);
    expect((await call(b.admin, "POST", "/api/org/enrolment-tokens", { product: "pro", show_id: mine.id, expires_in_hours: 1, max_uses: 1 })).status).toBe(404);
    expect((await call(b.admin, "POST", "/api/org/enrolment-tokens", { product: "pro", show_id: 7, expires_in_hours: 1, max_uses: 1 })).status).toBe(404);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM enrolment_tokens WHERE org_id = ?").bind(b.org_id).first("n")).toBe(0);
  });

  it("enrol: machine is cloud by default, takes a seat, gets a 6 h lease", async () => {
    const o = await orgWith("et-enrol", [{ product: "pro", quantity: 2 }]);
    const show = await createShowAs(o.owner, { name: "Enrol show" });
    const t = await enrolmentTokenAs(o.admin, { show_id: show.id, max_uses: 5 });
    const key = await machineKey();
    const grant = await expectJson<MachineGrantBody>(await enrolCall(key, t.token), 200);
    expect(grant).toMatchObject({ machine_id: expect.stringMatching(/^m_/), org: { id: o.org_id, name: o.name }, show: { id: show.id, name: show.name, slug: show.slug }, kind: "cloud", token_type: "DPoP", expires_in: 3600 });
    expect(grant.refresh_token).toMatch(/^cvr_/);
    const c = await claimsOf(grant.lease, key.jkt);
    expect(c).toMatchObject({ tier: "licensed", product: "pro", kind: "cloud", machine: grant.machine_id, org: o.org_id });
    expect(c.expires - c.issued).toBe(21_600);
    expect(c.renew_after - c.issued).toBe(3_600);
    const lease = await env.DB.prepare("SELECT * FROM leases WHERE machine_id = ?").bind(grant.machine_id).first<Record<string, number | null>>();
    expect(lease).toMatchObject({ org_id: o.org_id, lid: c.lid, expires_at: c.expires * 1000, released_at: null });
    expect(await env.DB.prepare("SELECT status, kind, show_id, signed_in_by, jkt FROM machines WHERE id = ?").bind(grant.machine_id).first()).toEqual({
      status: "active",
      kind: "cloud",
      show_id: show.id,
      signed_in_by: t.id,
      jkt: key.jkt,
    });
    expect((await seats(o.admin)).pro).toEqual({ purchased: 0, granted: 2, in_use: 1, available: 1 });
    expect(await uses(t.id)).toBe(1);
    // The credentials work: R43 with the access token, R40 with the refresh credential.
    const me = await expectJson<{ machine: { id: string; kind: string; show: { id: string } } }>(await machineCall(key, "GET", "/api/machine/me", { access: grant.access_token }), 200);
    expect(me.machine).toMatchObject({ id: grant.machine_id, kind: "cloud", show: { id: show.id } });
    await expectJson(await machineCall(key, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token: grant.refresh_token } }), 200);
    // A venue hint makes a venue machine (30-day lease).
    const vkey = await machineKey();
    const venue = await expectJson<MachineGrantBody>(await enrolCall(vkey, t.token, { name: "Venue PC", os: "windows", kind_hint: "venue" }), 200);
    expect(venue.kind).toBe("venue");
    const vc = await claimsOf(venue.lease, vkey.jkt);
    expect(vc.expires - vc.issued).toBe(2_592_000);
    expect(await uses(t.id)).toBe(2);
    // Audited as the machine, naming the token id, never the token.
    const audit = (await auditRows(o.org_id)).filter((r) => r.target === grant.machine_id);
    expect(audit.map((r) => [r.action, r.actor_kind, r.actor_id, r.outcome, r.detail])).toEqual([
      ["machine.enrol", "machine", grant.machine_id, "ok", t.id],
      ["lease.take", "machine", grant.machine_id, "ok", "pro"],
    ]);
    const all = JSON.stringify(await auditRows(o.org_id));
    for (const secret of [t.token, await sha256Hex(t.token), key.jkt, grant.refresh_token, grant.access_token]) expect(all).not.toContain(secret);
  });

  it("enrol with no free seat signs in on a trial lease and still counts the use", async () => {
    const o = await orgWith("et-trial", [{ product: "pro", quantity: 1 }]);
    const t = await enrolmentTokenAs(o.admin, { max_uses: 5 });
    await expectJson(await enrolCall(await machineKey(), t.token), 200);
    const key = await machineKey();
    const grant = await expectJson<MachineGrantBody>(await enrolCall(key, t.token), 200);
    expect((await claimsOf(grant.lease, key.jkt)).tier).toBe("trial");
    expect(await env.DB.prepare("SELECT 1 AS x FROM leases WHERE machine_id = ?").bind(grant.machine_id).first()).toBeNull();
    expect((await seats(o.admin)).pro.in_use).toBe(1);
    expect(await uses(t.id)).toBe(2);
    expect((await auditRows(o.org_id)).filter((r) => r.target === grant.machine_id).map((r) => [r.action, r.outcome, r.detail])).toEqual([
      ["machine.enrol", "ok", t.id],
      ["lease.refused", "denied", "no-free-seats"],
    ]);
  });

  it("enrol for volt-server with Volt off is 409 volt-off and counts nothing", async () => {
    const o = await smallOrg("et-volt");
    const t = await enrolmentTokenAs(o.admin, { product: "volt-server" });
    expect(await expectJson(await enrolCall(await machineKey(), t.token), 409)).toEqual({ error: "volt-off" });
    expect(await uses(t.id)).toBe(0);
    expect(await machineCount(o.org_id)).toBe(0);
    const granter = await licenceGranterActor("et-volt-granter");
    await grantAs(granter, { org_id: o.org_id, product: "volt", quantity: 1 });
    const key = await machineKey();
    const grant = await expectJson<MachineGrantBody>(await enrolCall(key, t.token), 200);
    expect((await claimsOf(grant.lease, key.jkt)).product).toBe("volt-server");
  });

  it("enrol with an expired, revoked or used-up token is invalid_grant", async () => {
    const o = await orgWith("et-bad", [{ product: "pro", quantity: 5 }]);
    const expired = await enrolmentTokenAs(o.admin);
    await env.DB.prepare("UPDATE enrolment_tokens SET expires_at = ? WHERE id = ?").bind(Date.now() - 1, expired.id).run();
    const revoked = await enrolmentTokenAs(o.admin);
    await expectJson(await call(o.admin, "POST", `/api/org/enrolment-tokens/${revoked.id}/revoke`), 200);
    const used = await enrolmentTokenAs(o.admin, { max_uses: 1 });
    await expectJson(await enrolCall(await machineKey(), used.token), 200);
    const unknown = `cve_${"A".repeat(43)}`;
    for (const token of [expired.token, revoked.token, used.token, unknown, "cve_short", `cvr_${"A".repeat(43)}`]) {
      const res = await enrolCall(await machineKey(), token);
      expect(res.status, token).toBe(401);
      expect(await res.json()).toEqual({ error: "invalid_grant" });
    }
    expect(await uses(expired.id)).toBe(0);
    expect(await uses(revoked.id)).toBe(0);
    expect(await uses(used.id)).toBe(1);
    expect(await machineCount(o.org_id)).toBe(1);
    expect((await seats(o.admin)).pro.in_use).toBe(1);
    // A malformed body is invalid_request.
    const key = await machineKey();
    for (const body of [{}, { enrolment_token: used.token }, { enrolment_token: used.token, machine: { name: "", os: "x", kind_hint: null } }, { enrolment_token: 5, machine: { name: "x", os: "y", kind_hint: null } }]) {
      expect(await expectJson(await machineCall(key, "POST", "/api/machine/enrol", { body }), 400)).toEqual({ error: "invalid_request" });
    }
    // A suspended org's token is invalid_grant.
    const live = await enrolmentTokenAs(o.admin);
    await env.DB.prepare("UPDATE orgs SET status = 'suspended' WHERE id = ?").bind(o.org_id).run();
    expect((await enrolCall(await machineKey(), live.token)).status).toBe(401);
    expect(await uses(live.id)).toBe(0);
  });

  it("a show archived after the token was made: enrol is invalid_grant, nothing is counted or left behind", async () => {
    const o = await orgWith("et-archived", [{ product: "pro", quantity: 2 }]);
    const show = await createShowAs(o.owner, { name: "Gone show" });
    const t = await enrolmentTokenAs(o.admin, { show_id: show.id });
    await expectJson(await call(o.owner, "POST", `/api/org/shows/${show.id}`, { archived: true }), 200);
    expect(await expectJson(await enrolCall(await machineKey(), t.token), 401)).toEqual({ error: "invalid_grant" });
    expect(await uses(t.id)).toBe(0);
    expect(await machineCount(o.org_id)).toBe(0);
    expect((await seats(o.admin)).pro.in_use).toBe(0);
  });

  it("concurrent enrolments respect seats and max_uses", async () => {
    // max_uses 2, seats 5: three parallel enrols give two machines, uses === 2, and nothing left behind.
    const o = await orgWith("et-race-uses", [{ product: "pro", quantity: 5 }]);
    const t = await enrolmentTokenAs(o.admin, { max_uses: 2 });
    const res = await Promise.all([0, 1, 2].map(async () => enrolCall(await machineKey(), t.token)));
    expect(res.map((r) => r.status).sort()).toEqual([200, 200, 401]);
    expect(await uses(t.id)).toBe(2);
    expect(await machineCount(o.org_id)).toBe(2);
    expect((await seats(o.admin)).pro.in_use).toBe(2);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM refresh_credentials WHERE org_id = ?").bind(o.org_id).first("n")).toBe(2);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM leases WHERE org_id = ? AND released_at IS NULL").bind(o.org_id).first("n")).toBe(2);

    // max_uses 5, one free seat: two parallel enrols give exactly one licensed and one trial.
    const p = await orgWith("et-race-seat", [{ product: "pro", quantity: 1 }]);
    const u = await enrolmentTokenAs(p.admin, { max_uses: 5 });
    const keys = [await machineKey(), await machineKey()];
    const grants = await Promise.all(keys.map(async (k) => expectJson<MachineGrantBody>(await enrolCall(k, u.token), 200)));
    const tiers = await Promise.all(grants.map(async (g, i) => (await claimsOf(g.lease, keys[i].jkt)).tier));
    expect(tiers.sort()).toEqual(["licensed", "trial"]);
    expect((await seats(p.admin)).pro.in_use).toBe(1);
    expect(await uses(u.id)).toBe(2);
  });

  it("enrol is limited to 10 per IP per minute", async () => {
    const key = await machineKey();
    const statuses: number[] = [];
    for (let i = 0; i < 11; i++) statuses.push((await enrolCall(key, `cve_${"B".repeat(43)}`, undefined, { "cf-connecting-ip": "203.0.113.139" })).status);
    expect(statuses.slice(0, 10).every((s) => s === 401)).toBe(true);
    expect(statuses[10]).toBe(429);
  });
});
