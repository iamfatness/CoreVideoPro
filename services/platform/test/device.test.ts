// Device sign-in (R34-R38, R43; RFC 8628 with DPoP key binding). Every fixture is fresh (new people,
// new orgs, new machine keys), so tests share D1 safely.
import { createScheduledController, env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import worker from "../src/index";
import { sha256Hex } from "../src/lib/crypto";
import { ipLimitKey } from "../src/lib/http";
import { DEVICE_CODE_TTL_S, POLL_INTERVAL_S, USER_CODE_ALPHABET } from "../src/machines/device";
import { verifyAccessToken, verifyLease, type Jwks } from "../src/verify";
import { mg, ORIGIN } from "./helpers";
import { machineKey } from "./machineKey";
import {
  call,
  createShowAs,
  deviceCode,
  expectJson,
  inviteAs,
  acceptAs,
  machineCall,
  platformAdminActor,
  pollToken,
  signInActor,
  signInMachine,
  smallOrg,
  type MachineGrantBody,
} from "./world";

const CODE_RE = new RegExp(`^[${USER_CODE_ALPHABET}]{4}-[${USER_CODE_ALPHABET}]{4}$`);

async function jwks(): Promise<Jwks> {
  return (await mg("/.well-known/jwks.json")).json();
}

async function codeRow(device_code: string): Promise<Record<string, unknown> | null> {
  return env.DB.prepare("SELECT * FROM device_codes WHERE device_code_hash = ?").bind(await sha256Hex(device_code)).first();
}

async function auditOf(where: string, ...binds: unknown[]): Promise<{ org_id: string | null; actor_kind: string; actor_id: string | null; action: string; target: string | null; detail: string | null; actor_label: string | null }[]> {
  const { results } = await env.DB.prepare(`SELECT org_id, actor_kind, actor_id, actor_label, action, target, detail FROM audit WHERE ${where} ORDER BY id`)
    .bind(...binds)
    .all<{ org_id: string | null; actor_kind: string; actor_id: string | null; action: string; target: string | null; detail: string | null; actor_label: string | null }>();
  return results;
}

describe("device sign-in", () => {
  it("device code: shape, 900 s, interval 5, user code XXXX-XXXX from the RFC 8628 alphabet", async () => {
    expect(DEVICE_CODE_TTL_S).toBe(900);
    expect(POLL_INTERVAL_S).toBe(5);
    expect(USER_CODE_ALPHABET).toBe("BCDFGHJKLMNPQRSTVWXZ");
    const key = await machineKey();
    const res = await machineCall(key, "POST", "/api/device/code", { body: { product: "pro", machine: { name: "  Stage PC  ", os: "windows", kind_hint: null } } });
    expect(res.headers.get("cache-control")).toBe("no-store");
    const body = await expectJson<Record<string, unknown>>(res, 200);
    expect(Object.keys(body).sort()).toEqual(["device_code", "expires_in", "interval", "user_code", "verification_uri", "verification_uri_complete"]);
    expect(body.device_code).toMatch(/^cvd_[A-Za-z0-9_-]{43}$/);
    expect(body.user_code).toMatch(CODE_RE);
    expect(body.verification_uri).toBe(`${ORIGIN}/activate`);
    expect(body.verification_uri_complete).toBe(`${ORIGIN}/activate?code=${body.user_code}`);
    expect(body.expires_in).toBe(900);
    expect(body.interval).toBe(5);
    // Stored only as a hash; the user code is stored without its dash.
    const row = await codeRow(body.device_code as string);
    expect(row).toMatchObject({ user_code: (body.user_code as string).replace("-", ""), product: "pro", machine_name: "Stage PC", os: "windows", kind_hint: null, status: "pending", interval_s: 5, org_id: null });
    expect((row?.expires_at as number) - (row?.created_at as number)).toBe(900_000);
    const raw = await env.DB.prepare("SELECT COUNT(*) AS n FROM device_codes WHERE device_code_hash = ? OR user_code = ?").bind(body.device_code, body.user_code).first("n");
    expect(raw).toBe(0);
    // An unauthenticated caller writes no durable audit row (review F2/F8).
    expect(await auditOf("action = 'machine.device-code'")).toEqual([]);
  });

  it("device code requires a DPoP proof and binds its key", async () => {
    const noProof = await mg("/api/device/code", { method: "POST", headers: { "content-type": "application/json", "cf-connecting-ip": "203.0.113.7" }, body: JSON.stringify({ product: "pro", machine: { name: "x", os: "y", kind_hint: null } }) });
    expect(await expectJson(noProof, 401)).toEqual({ error: "invalid_dpop_proof" });
    expect(noProof.headers.get("date")).toBeTruthy();
    const key = await machineKey();
    const code = await deviceCode(key);
    const row = await codeRow(code.device_code);
    expect(row?.jkt).toBe(key.jkt);
    expect(JSON.parse(row?.public_jwk as string)).toEqual(key.jwk);
    // Bad bodies are 400 invalid_request.
    for (const body of [
      {},
      { product: "volt", machine: { name: "x", os: "y", kind_hint: null } },
      { product: "pro" },
      { product: "pro", machine: { name: "", os: "y", kind_hint: null } },
      { product: "pro", machine: { name: "x".repeat(81), os: "y", kind_hint: null } },
      { product: "pro", machine: { name: "x", os: "y".repeat(41), kind_hint: null } },
      { product: "pro", machine: { name: "a\u0007b", os: "y", kind_hint: null } },
      { product: "pro", machine: { name: "x", os: "y", kind_hint: "datacentre" } },
    ]) {
      expect(await expectJson(await machineCall(key, "POST", "/api/device/code", { body }), 400), JSON.stringify(body)).toEqual({ error: "invalid_request" });
    }
    // kind_hint may be left out (null).
    await expectJson(await machineCall(key, "POST", "/api/device/code", { body: { product: "edge", machine: { name: "x", os: "y" } } }), 200);
  });

  it("device code is limited to 10 per IP per minute", async () => {
    const key = await machineKey();
    const statuses: number[] = [];
    for (let i = 0; i < 11; i++) {
      const res = await machineCall(key, "POST", "/api/device/code", { body: { product: "pro", machine: { name: "x", os: "y", kind_hint: null } }, headers: { "cf-connecting-ip": "203.0.113.99" } });
      statuses.push(res.status);
      if (res.status === 429) expect(res.headers.get("retry-after")).toBe("60");
    }
    expect(statuses.slice(0, 10).every((s) => s === 200)).toBe(true);
    expect(statuses[10]).toBe(429);
  });

  it("per-IP limits key IPv6 on its /64: ten addresses in one /64 share the bucket", async () => {
    const key = await machineKey();
    const body = { product: "pro", machine: { name: "x", os: "y", kind_hint: null } };
    const statuses: number[] = [];
    for (let i = 0; i < 11; i++) {
      const ip = `2001:DB8:0:37:${(i * 4099).toString(16)}::${i + 1}`;
      statuses.push((await machineCall(key, "POST", "/api/device/code", { body, headers: { "cf-connecting-ip": ip } })).status);
    }
    expect(statuses.slice(0, 10).every((s) => s === 200)).toBe(true);
    expect(statuses[10]).toBe(429);
    // The compressed spelling of the same /64 is the same bucket; the next /64 is not.
    expect((await machineCall(key, "POST", "/api/device/code", { body, headers: { "cf-connecting-ip": "2001:db8::37:1:2:3:4" } })).status).toBe(429);
    expect((await machineCall(key, "POST", "/api/device/code", { body, headers: { "cf-connecting-ip": "2001:db8:0:38::1" } })).status).toBe(200);
  });

  it("poll before approval is authorization_pending; polling faster than interval is slow_down and raises interval by 5", async () => {
    const key = await machineKey();
    const code = await deviceCode(key);
    expect(await expectJson(await pollToken(key, code.device_code), 400)).toEqual({ error: "authorization_pending" });
    expect(await expectJson(await pollToken(key, code.device_code), 400)).toEqual({ error: "slow_down" });
    expect((await codeRow(code.device_code))?.interval_s).toBe(10);
    expect(await expectJson(await pollToken(key, code.device_code), 400)).toEqual({ error: "slow_down" });
    expect((await codeRow(code.device_code))?.interval_s).toBe(15);
    // Waiting out the interval is pending again (last poll moved back past the interval).
    await env.DB.prepare("UPDATE device_codes SET last_poll_at = last_poll_at - 16000 WHERE device_code_hash = ?").bind(await sha256Hex(code.device_code)).run();
    expect(await expectJson(await pollToken(key, code.device_code), 400)).toEqual({ error: "authorization_pending" });
    expect((await codeRow(code.device_code))?.interval_s).toBe(15);
    // Unknown codes and wrong grant types.
    expect(await expectJson(await pollToken(key, "cvd_nope"), 400)).toEqual({ error: "invalid_grant" });
    expect(await expectJson(await machineCall(key, "POST", "/api/device/token", { body: { grant_type: "refresh_token", device_code: code.device_code } }), 400)).toEqual({ error: "unsupported_grant_type" });
    expect(await expectJson(await machineCall(key, "POST", "/api/device/token", { body: { grant_type: "urn:ietf:params:oauth:grant-type:device_code" } }), 400)).toEqual({ error: "invalid_request" });
  });

  it("lookup normalises the user code (lower-case, spaces, dashes)", async () => {
    const o = await smallOrg("dev-lookup");
    const code = await deviceCode(await machineKey(), { product: "pro", machine: { name: "Gallery", os: "macos", kind_hint: "cloud" } });
    const messy = ` ${code.user_code.toLowerCase().replace("-", " - ")} `;
    const res = await expectJson<Record<string, unknown>>(await call(o.member, "POST", "/api/activate/lookup", { user_code: messy }), 200);
    expect(res).toEqual({
      request: { product: "pro", machine_name: "Gallery", os: "macos", kind: "cloud", expires_at: expect.stringMatching(/Z$/) },
      org: { id: o.org_id, name: o.name, seats: { in_use: 0, available: 0 } },
      can_approve: true,
    });
    // Admins (and owners) also see the machines holding the product's seats.
    const admin = await expectJson<{ org: { holders?: unknown[] } }>(await call(o.admin, "POST", "/api/activate/lookup", { user_code: code.user_code }), 200);
    expect(admin.org.holders).toEqual([]);
    for (const bad of ["", "BCDF-GHJ", "AAAA-AAAA", 12345678, null]) {
      expect(await expectJson(await call(o.member, "POST", "/api/activate/lookup", { user_code: bad }), 404), String(bad)).toEqual({ error: "unknown-code" });
    }
    // A person with no current org sees the request, and that they cannot approve it here.
    const loner = await signInActor("dev-lookup-loner");
    expect(await expectJson(await call(loner, "POST", "/api/activate/lookup", { user_code: code.user_code }), 200)).toMatchObject({ org: null, can_approve: false, reason: "no-org" });
    expect(await expectJson(await call(loner, "POST", "/api/activate/approve", { user_code: code.user_code }), 404)).toEqual({ error: "not-found" });
  });

  it("activation is limited to 10 per person per minute", async () => {
    const o = await smallOrg("dev-limit");
    const statuses: number[] = [];
    for (let i = 0; i < 11; i++) statuses.push((await call(o.member, "POST", "/api/activate/lookup", { user_code: "BCDF-GHJK" })).status);
    expect(statuses.slice(0, 10).every((s) => s === 404)).toBe(true);
    expect(statuses[10]).toBe(429);
  });

  it("approve needs product access in the current org (403 no-product-access)", async () => {
    const o = await smallOrg("dev-product");
    const edge = await deviceCode(await machineKey(), { product: "edge", machine: { name: "Edge box", os: "linux", kind_hint: null } });
    const lookup = await expectJson(await call(o.member, "POST", "/api/activate/lookup", { user_code: edge.user_code }), 200);
    expect(lookup).toMatchObject({ can_approve: false, reason: "no-product-access" });
    expect(await expectJson(await call(o.member, "POST", "/api/activate/approve", { user_code: edge.user_code }), 403)).toEqual({ error: "no-product-access" });
    // The owner holds every product.
    await expectJson(await call(o.owner, "POST", "/api/activate/approve", { user_code: edge.user_code }), 200);
    // An acting platform admin holds no products, so cannot approve, and is never audited as a person.
    const pa = await platformAdminActor("dev-product-pa");
    await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id: o.org_id }), 200);
    const pro = await deviceCode(await machineKey());
    expect(await expectJson(await call(pa, "POST", "/api/activate/approve", { user_code: pro.user_code }), 403)).toEqual({ error: "no-product-access" });
    expect(await expectJson(await call(pa, "POST", "/api/activate/deny", { user_code: pro.user_code }), 200)).toEqual({ denied: true });
    const rows = await auditOf("org_id = ? AND action = 'machine.deny'", o.org_id);
    expect(rows).toEqual([expect.objectContaining({ actor_kind: "platform", actor_id: pa.person_id })]);
  });

  it("approve with a show from another org is 404", async () => {
    const o = await smallOrg("dev-show");
    const other = await smallOrg("dev-show-other");
    const theirs = await createShowAs(other.admin, { name: "Theirs" });
    const archived = await createShowAs(o.admin, { name: "Old" });
    await expectJson(await call(o.admin, "POST", `/api/org/shows/${archived.id}`, { archived: true }), 200);
    const mine = await createShowAs(o.admin, { name: "Mine" });
    const key = await machineKey();
    const code = await deviceCode(key);
    for (const show_id of [theirs.id, archived.id, "s_AAAAAAAAAAAAAAAA", "nope", 7]) {
      expect(await expectJson(await call(o.member, "POST", "/api/activate/approve", { user_code: code.user_code, show_id }), 404), String(show_id)).toEqual({ error: "not-found" });
    }
    // A member whose allow-list does not hold the show cannot attach the machine to it.
    const narrow = await signInActor("dev-show-narrow");
    await acceptAs(narrow, (await inviteAs(o.admin, { org_role: "member", products: ["pro"], shows: [] })).token);
    expect(await expectJson(await call(narrow, "POST", "/api/activate/approve", { user_code: code.user_code, show_id: mine.id }), 404)).toEqual({ error: "not-found" });
    expect((await codeRow(code.device_code))?.status).toBe("pending");
    // The code is untouched by all of that; the org's own show works.
    // The org has no seats, so the machine signs in on a trial (spec 8.6; leases.test.ts).
    expect(await expectJson(await call(o.member, "POST", "/api/activate/approve", { user_code: code.user_code, show_id: mine.id }), 200)).toEqual({
      machine: { id: expect.stringMatching(/^m_/), name: "Studio PC" },
      tier: "trial",
      reason: "no-free-seats",
    });
    const grant = await expectJson<MachineGrantBody>(await pollToken(key, code.device_code), 200);
    expect(grant.show).toEqual({ id: mine.id, name: "Mine", slug: mine.slug });
    // R24 lists the machine under its show.
    const shows = await expectJson<{ shows: { id: string; machines: unknown[] }[] }>(await call(o.member, "GET", "/api/org/shows"), 200);
    expect(shows.shows.find((s) => s.id === mine.id)?.machines).toEqual([{ id: grant.machine_id, name: "Studio PC" }]);
  });

  it("a show-restricted member must name an allowed show: no machine with every show (L3 I1)", async () => {
    const o = await smallOrg("dev-restricted");
    const mine = await createShowAs(o.admin, { name: "Mine" });
    const other = await createShowAs(o.admin, { name: "Other" });
    const none = await signInActor("dev-restricted-none");
    await acceptAs(none, (await inviteAs(o.admin, { org_role: "member", products: ["pro"], shows: [] })).token);
    const one = await signInActor("dev-restricted-one");
    await acceptAs(one, (await inviteAs(o.admin, { org_role: "member", products: ["pro"], shows: [mine.id] })).token);
    // The probe: no show_id from a member with an allow-list is refused, and nothing is created.
    for (const p of [none, one]) {
      const key = await machineKey();
      const code = await deviceCode(key);
      expect(await expectJson(await call(p, "POST", "/api/activate/lookup", { user_code: code.user_code }), 200)).toMatchObject({ can_approve: true, show_required: true });
      expect(await expectJson(await call(p, "POST", "/api/activate/approve", { user_code: code.user_code }), 403)).toEqual({ error: "show-required" });
      expect(await expectJson(await call(p, "POST", "/api/activate/approve", { user_code: code.user_code, show_id: null }), 403)).toEqual({ error: "show-required" });
      expect((await codeRow(code.device_code))?.status).toBe("pending");
      expect(await expectJson(await pollToken(key, code.device_code), 400)).toEqual({ error: "authorization_pending" });
    }
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM machines WHERE org_id = ?").bind(o.org_id).first("n")).toBe(0);
    // A show outside the allow-list is 404; one inside it attaches the machine to that show only.
    const key = await machineKey();
    const code = await deviceCode(key);
    expect(await expectJson(await call(one, "POST", "/api/activate/approve", { user_code: code.user_code, show_id: other.id }), 404)).toEqual({ error: "not-found" });
    await expectJson(await call(one, "POST", "/api/activate/approve", { user_code: code.user_code, show_id: mine.id }), 200);
    const grant = await expectJson<MachineGrantBody>(await pollToken(key, code.device_code), 200);
    const claims = await verifyAccessToken(grant.access_token, { jwks: await jwks(), issuer: env.ISSUER, nowS: Math.floor(Date.now() / 1000) });
    expect(claims.shows).toEqual([mine.id]);
    // Members with every show (no allow-list), admins and owners may still approve without a show.
    const plain = await deviceCode(await machineKey());
    expect(await expectJson(await call(o.member, "POST", "/api/activate/lookup", { user_code: plain.user_code }), 200)).not.toHaveProperty("show_required");
    await expectJson(await call(o.member, "POST", "/api/activate/approve", { user_code: plain.user_code }), 200);
  });

  it("deny → access_denied; expired → expired_token; consumed → invalid_grant", async () => {
    // Spread over three people: activation allows 10 calls per person per minute.
    const o = await smallOrg("dev-states");
    const k1 = await machineKey();
    const denied = await deviceCode(k1);
    expect(await expectJson(await call(o.member, "POST", "/api/activate/deny", { user_code: denied.user_code }), 200)).toEqual({ denied: true });
    expect(await expectJson(await call(o.member, "POST", "/api/activate/deny", { user_code: denied.user_code }), 200)).toEqual({ denied: true });
    expect(await expectJson(await call(o.member, "POST", "/api/activate/approve", { user_code: denied.user_code }), 409)).toEqual({ error: "not-pending" });
    expect(await expectJson(await pollToken(k1, denied.device_code), 400)).toEqual({ error: "access_denied" });

    const k2 = await machineKey();
    const expired = await deviceCode(k2);
    await env.DB.prepare("UPDATE device_codes SET expires_at = ? WHERE device_code_hash = ?").bind(Date.now() - 1, await sha256Hex(expired.device_code)).run();
    expect(await expectJson(await pollToken(k2, expired.device_code), 400)).toEqual({ error: "expired_token" });
    expect(await expectJson(await call(o.admin, "POST", "/api/activate/lookup", { user_code: expired.user_code }), 410)).toEqual({ error: "expired" });
    expect(await expectJson(await call(o.admin, "POST", "/api/activate/approve", { user_code: expired.user_code }), 410)).toEqual({ error: "expired" });
    expect(await expectJson(await call(o.admin, "POST", "/api/activate/deny", { user_code: expired.user_code }), 410)).toEqual({ error: "expired" });

    const k3 = await machineKey();
    const used = await deviceCode(k3);
    const approved = await expectJson<{ machine: { id: string } }>(await call(o.member, "POST", "/api/activate/approve", { user_code: used.user_code }), 200);
    // Approving again in the same org answers the same machine; denying an approved code is 409.
    expect(await expectJson(await call(o.member, "POST", "/api/activate/approve", { user_code: used.user_code }), 200)).toEqual(approved);
    // The show is checked before that answer: a foreign or archived show is 404 even here.
    const foreign = await createShowAs((await smallOrg("dev-states-other")).admin, { name: "Foreign" });
    expect(await expectJson(await call(o.owner, "POST", "/api/activate/approve", { user_code: used.user_code, show_id: foreign.id }), 404)).toEqual({ error: "not-found" });
    const old = await createShowAs(o.admin, { name: "Archived" });
    await expectJson(await call(o.admin, "POST", `/api/org/shows/${old.id}`, { archived: true }), 200);
    expect(await expectJson(await call(o.owner, "POST", "/api/activate/approve", { user_code: used.user_code, show_id: old.id }), 404)).toEqual({ error: "not-found" });
    expect(await expectJson(await call(o.member, "POST", "/api/activate/deny", { user_code: used.user_code }), 409)).toEqual({ error: "not-pending" });
    expect(await expectJson(await call(o.member, "POST", "/api/activate/lookup", { user_code: used.user_code }), 200)).toMatchObject({ can_approve: false, reason: "approved" });
    await expectJson(await pollToken(k3, used.device_code), 200);
    expect(await expectJson(await pollToken(k3, used.device_code), 400)).toEqual({ error: "invalid_grant" });
    expect((await codeRow(used.device_code))?.status).toBe("consumed");
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM refresh_credentials WHERE machine_id = ?").bind(approved.machine.id).first("n")).toBe(1);
    // An approved code that expires before it is collected is expired_token.
    const k4 = await machineKey();
    const late = await deviceCode(k4);
    await expectJson(await call(o.owner, "POST", "/api/activate/approve", { user_code: late.user_code }), 200);
    await env.DB.prepare("UPDATE device_codes SET expires_at = ? WHERE device_code_hash = ?").bind(Date.now() - 1, await sha256Hex(late.device_code)).run();
    expect(await expectJson(await pollToken(k4, late.device_code), 400)).toEqual({ error: "expired_token" });
    // Audit: approve and deny by the person, sign-in by the machine; never a code.
    const rows = await auditOf("org_id = ? AND action LIKE 'machine.%'", o.org_id);
    expect(rows.map((r) => `${r.action}:${r.actor_kind}`)).toEqual(["machine.deny:person", "machine.approve:person", "machine.sign-in:machine", "machine.approve:person"]);
    const codes = [denied, expired, used, late].flatMap((c) => [c.user_code, c.user_code.replace("-", ""), c.device_code]);
    for (const r of rows) for (const c of codes) expect(JSON.stringify(r)).not.toContain(c);
  });

  it("concurrent approvals and polls: one machine, one grant", async () => {
    const o = await smallOrg("dev-race");
    const key = await machineKey();
    const code = await deviceCode(key);
    const approvals = await Promise.all([o.member, o.admin, o.owner].map((p) => call(p, "POST", "/api/activate/approve", { user_code: code.user_code })));
    const ids = new Set<string>();
    for (const r of approvals) if (r.status === 200) ids.add(((await r.json()) as { machine: { id: string } }).machine.id);
    expect(ids.size).toBe(1);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM machines WHERE org_id = ?").bind(o.org_id).first("n")).toBe(1);
    const polls = await Promise.all([1, 2, 3].map(() => pollToken(key, code.device_code)));
    expect(polls.map((r) => r.status).sort()).toEqual([200, 400, 400]);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM refresh_credentials WHERE org_id = ?").bind(o.org_id).first("n")).toBe(1);
  });

  it("token poll with a different key is 401 invalid_dpop_proof and does not consume the code", async () => {
    const o = await smallOrg("dev-key");
    const key = await machineKey();
    const code = await deviceCode(key);
    await expectJson(await call(o.member, "POST", "/api/activate/approve", { user_code: code.user_code }), 200);
    const thief = await pollToken(await machineKey(), code.device_code);
    expect(await expectJson(thief, 401)).toEqual({ error: "invalid_dpop_proof" });
    expect(thief.headers.get("date")).toBeTruthy();
    expect((await codeRow(code.device_code))?.status).toBe("approved");
    await expectJson(await pollToken(key, code.device_code), 200);
  });

  it("approved poll returns a MachineGrant whose access token and lease name this key", async () => {
    const o = await smallOrg("dev-grant");
    const m = await signInMachine(o.member, { name: "Main stage" });
    const g = m.grant;
    expect(Object.keys(g).sort()).toEqual(["access_token", "expires_in", "kind", "lease", "machine_id", "org", "refresh_token", "show", "token_type"]);
    expect(g).toMatchObject({ org: { id: o.org_id, name: o.name }, show: null, kind: "venue", token_type: "DPoP", expires_in: 3600 });
    expect(g.refresh_token).toMatch(/^cvr_[A-Za-z0-9_-]{43}$/);
    const nowS = Math.floor(Date.now() / 1000);
    const keys = await jwks();
    const at = await verifyAccessToken(g.access_token, { jwks: keys, issuer: env.ISSUER, nowS });
    expect(at).toMatchObject({ kind: "machine", sub: g.machine_id, org: o.org_id, product: "pro", roles: [], shows: "*", cnf: { jkt: m.key.jkt } });
    expect(at.exp - at.iat).toBe(3600);
    const lease = await verifyLease(g.lease, { jwks: keys, issuer: env.ISSUER, nowS, jkt: m.key.jkt });
    expect(lease).toMatchObject({ org: o.org_id, machine: g.machine_id, product: "pro", kind: "venue", jkt: m.key.jkt });
    expect(lease.expires - lease.issued).toBe(2_592_000);
    // The machine row and the stored credential (hash only).
    const row = await env.DB.prepare("SELECT * FROM machines WHERE id = ?").bind(g.machine_id).first();
    expect(row).toMatchObject({ org_id: o.org_id, product: "pro", name: "Main stage", kind: "venue", jkt: m.key.jkt, status: "active", signed_in_by: o.member.person_id, show_id: null });
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM refresh_credentials WHERE machine_id = ? AND token_hash = ?").bind(g.machine_id, await sha256Hex(g.refresh_token)).first("n")).toBe(1);
    // kind_hint cloud gives a cloud machine and a 6 h lease.
    const cloud = await signInMachine(o.member, { kind_hint: "cloud" });
    expect(cloud.grant.kind).toBe("cloud");
    const cl = await verifyLease(cloud.grant.lease, { jwks: keys, issuer: env.ISSUER, nowS, jkt: cloud.key.jkt });
    expect(cl.kind).toBe("cloud");
    expect(cl.expires - cl.issued).toBe(21_600);
    // R43 answers the machine itself.
    expect(await expectJson(await machineCall(m.key, "GET", "/api/machine/me", { access: m.access }), 200)).toEqual({
      machine: { id: g.machine_id, name: "Main stage", product: "pro", kind: "venue", show: null },
      org: { id: o.org_id, name: o.name },
      lease: null,
    });
  });

  it("a copied access token fails with another key (DPoP jkt mismatch → 401)", async () => {
    const o = await smallOrg("dev-copy");
    const m = await signInMachine(o.member);
    const other = await machineKey();
    const res = await machineCall(other, "GET", "/api/machine/me", { access: m.access });
    expect(await expectJson(res, 401)).toEqual({ error: "invalid_dpop_proof" });
    expect(res.headers.get("date")).toBeTruthy();
    // No token, a Bearer token, or a broken token.
    const bare = await machineCall(m.key, "GET", "/api/machine/me");
    expect(await expectJson(bare, 401)).toEqual({ error: "invalid_token" });
    expect(bare.headers.get("date")).toBeTruthy();
    expect(await expectJson(await machineCall(m.key, "GET", "/api/machine/me", { headers: { authorization: `Bearer ${m.access}` } }), 401)).toEqual({ error: "invalid_token" });
    expect(await expectJson(await machineCall(m.key, "GET", "/api/machine/me", { access: "a.b.c" }), 401)).toEqual({ error: "invalid_token" });
    await expectJson(await machineCall(m.key, "GET", "/api/machine/me", { access: m.access }), 200);
  });

  it("dpop failure responses carry a Date header", async () => {
    const o = await smallOrg("dev-date");
    const m = await signInMachine(o.member);
    const other = await machineKey();
    const code = await deviceCode(await machineKey());
    const failures = [
      await mg("/api/device/code", { method: "POST", headers: { "content-type": "application/json" }, body: "{}" }),
      await mg("/api/device/token", { method: "POST", headers: { "content-type": "application/json", DPoP: "not-a-proof" }, body: "{}" }),
      await pollToken(other, code.device_code),
      await machineCall(other, "POST", "/api/machine/token", { body: { grant_type: "refresh_token", refresh_token: m.refresh } }),
      await machineCall(other, "GET", "/api/machine/me", { access: m.access }),
      // A proof made ten minutes ago (skewed clock).
      await mg("/api/machine/me", {
        headers: { authorization: `DPoP ${m.access}`, DPoP: await m.key.proof("GET", `${ORIGIN}/api/machine/me`, { accessToken: m.access, iat: Math.floor(Date.now() / 1000) - 600 }) },
      }),
    ];
    for (const res of failures) {
      expect(res.status).toBe(401);
      expect(await res.json()).toEqual({ error: "invalid_dpop_proof" });
      const date = res.headers.get("date");
      expect(date).toBeTruthy();
      expect(Math.abs(Date.parse(date as string) - Date.now())).toBeLessThan(60_000);
      expect(res.headers.get("www-authenticate")).toContain("invalid_dpop_proof");
    }
  });

  it("ipLimitKey: IPv4 exact, IPv6 on its /64 in canonical form", () => {
    const k = (ip: string | null) => ipLimitKey(new Request("https://x/", { headers: ip ? { "cf-connecting-ip": ip } : {} }));
    expect(k("203.0.113.7")).toBe("203.0.113.7");
    expect(k("2001:db8:0:37:a::1")).toBe("2001:db8:0:37::/64");
    expect(k("2001:DB8:0000:0037:ffff:ffff:ffff:ffff")).toBe("2001:db8:0:37::/64");
    expect(k("2001:db8::37:1:2:3:4")).toBe("2001:db8:0:37::/64");
    expect(k("2001:db8::1")).toBe("2001:db8:0:0::/64");
    expect(k("::1")).toBe("0:0:0:0::/64");
    expect(k("fe80::1%eth0")).toBe("fe80:0:0:0::/64");
    expect(k("::ffff:198.51.100.9")).toBe("198.51.100.9");
    expect(k(null)).toBe("local");
  });

  it("the cron sweeps device codes an hour past expiry (any status) and expired revocations", async () => {
    const o = await smallOrg("dev-sweep");
    const now = Date.now();
    const old = await deviceCode(await machineKey());
    const fresh = await deviceCode(await machineKey());
    const denied = await deviceCode(await machineKey());
    await expectJson(await call(o.member, "POST", "/api/activate/deny", { user_code: denied.user_code }), 200);
    const set = async (code: string, expires_at: number) =>
      env.DB.prepare("UPDATE device_codes SET expires_at = ? WHERE device_code_hash = ?").bind(expires_at, await sha256Hex(code)).run();
    await set(old.device_code, now - 3600_000 - 1000);
    await set(denied.device_code, now - 3600_000 - 1000);
    await set(fresh.device_code, now - 3600_000 + 60_000);
    await env.DB.batch([
      env.DB.prepare("INSERT INTO revocations (kind, value, org_id, revoked_at, expires_at) VALUES ('machine', ?, ?, ?, ?)").bind("m_sweepGoneXXXXXXX", o.org_id, now - 7200_000, now - 1),
      env.DB.prepare("INSERT INTO revocations (kind, value, org_id, revoked_at, expires_at) VALUES ('machine', ?, ?, ?, ?)").bind("m_sweepLiveXXXXXXX", o.org_id, now, now + 3600_000),
    ]);
    await worker.scheduled(createScheduledController(), env);
    expect(await codeRow(old.device_code)).toBeNull();
    expect(await codeRow(denied.device_code)).toBeNull();
    expect(await codeRow(fresh.device_code)).not.toBeNull();
    const { results } = await env.DB.prepare("SELECT value FROM revocations WHERE value LIKE 'm_sweep%'").all<{ value: string }>();
    expect(results.map((r) => r.value)).toEqual(["m_sweepLiveXXXXXXX"]);
  });
});
