// Grants and seat pools (R12 seats, R44 seats, R48-R50; spec 8.3-8.5). Every fixture is fresh (new
// people, new orgs), so tests share D1 safely. Licence granters and platform admins are inserted
// straight into D1, as no route appoints either (spec 13, call 10).
import { env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import "../src/index";
import { grantedSql, seatSummaries, seatSummary } from "../src/platform/seats";
import { freshWho, me, sharedIdp, signIn } from "./fakeIdp";
import { mg } from "./helpers";
import { acceptAs, call, expectJson, licenceGranterActor as granterActor, open, platformAdminActor, signInActor, smallOrg, type Actor } from "./world";

type Pool = { purchased: number; granted: number; in_use: number; available: number };
type Seats = { pro: Pool; edge: Pool; volt: { on: boolean } };
type GrantBody = {
  id: string;
  org_id: string | null;
  product: string;
  quantity: number;
  starts_at: string;
  ends_at: string | null;
  note: string;
  created_by: string;
  created_at: string;
  active: boolean;
  pending: { email: string; new_org_name: string } | null;
};

const HOUR = 3600_000;
const iso = (ms: number) => new Date(ms).toISOString();

async function grant(granter: Actor, body: Record<string, unknown>): Promise<{ grant: GrantBody; invite_url?: string }> {
  return expectJson(await call(granter, "POST", "/api/platform/grants", { note: "test grant", ...body }), 201);
}

async function endGrant(granter: Actor, id: string, body: Record<string, unknown> = {}): Promise<GrantBody> {
  return (await expectJson<{ grant: GrantBody }>(await call(granter, "POST", `/api/platform/grants/${id}/end`, body), 200)).grant;
}

async function seatsOf(actor: Actor): Promise<Seats> {
  return (await expectJson<{ seats: Seats }>(await call(actor, "GET", "/api/org"), 200)).seats;
}

const pool = (granted: number, in_use = 0): Pool => ({ purchased: 0, granted, in_use, available: Math.max(0, granted - in_use) });

async function auditRows(where: string, ...binds: unknown[]): Promise<{ org_id: string | null; actor_kind: string; actor_id: string | null; action: string; target: string | null; detail: string | null }[]> {
  const { results } = await env.DB.prepare(`SELECT org_id, actor_kind, actor_id, action, target, detail FROM audit WHERE ${where} ORDER BY id`)
    .bind(...binds)
    .all<{ org_id: string | null; actor_kind: string; actor_id: string | null; action: string; target: string | null; detail: string | null }>();
  return results;
}

describe("grants", () => {
  it("only licence_granter creates or ends grants; platform_admin alone gets 403", async () => {
    const o = await smallOrg("g-guard");
    const granter = await granterActor("g-granter");
    const pa = await platformAdminActor("g-pa");
    const body = { org_id: o.org_id, product: "pro", quantity: 2, note: "guard" };

    for (const actor of [pa, o.owner, o.admin, o.member]) {
      expect(await expectJson(await call(actor, "POST", "/api/platform/grants", body), 403)).toEqual({ error: "licence-granter-only" });
    }
    const created = await grant(granter, body);
    expect(created.invite_url).toBeUndefined();
    expect(created.grant).toMatchObject({ org_id: o.org_id, product: "pro", quantity: 2, ends_at: null, note: "guard", created_by: granter.person_id, active: true, pending: null });
    expect(created.grant.id).toMatch(/^g_[A-Za-z0-9_-]{16}$/);
    for (const actor of [pa, o.owner, o.admin, o.member]) {
      expect(await expectJson(await call(actor, "POST", `/api/platform/grants/${created.grant.id}/end`, {}), 403)).toEqual({ error: "licence-granter-only" });
    }
    expect((await seatsOf(o.owner)).pro).toEqual(pool(2));

    // R48 is support's view: platform_admin lists, a granter without platform_admin does not.
    expect(await expectJson(await call(granter, "GET", `/api/platform/grants?org_id=${o.org_id}`), 403)).toEqual({ error: "platform-admin-only" });
    expect(await expectJson(await call(o.owner, "GET", `/api/platform/grants?org_id=${o.org_id}`), 403)).toEqual({ error: "platform-admin-only" });
    const listed = await expectJson<{ grants: GrantBody[] }>(await call(pa, "GET", `/api/platform/grants?org_id=${o.org_id}`), 200);
    expect(listed.grants).toEqual([created.grant]);
    const all = await expectJson<{ grants: GrantBody[] }>(await call(pa, "GET", "/api/platform/grants"), 200);
    expect(all.grants.map((g) => g.id)).toContain(created.grant.id);
    for (const q of ["?org_id=nope", "?org_id=o_AAAAAAAAAAAAAAAA"]) {
      expect(await expectJson(await call(pa, "GET", `/api/platform/grants${q}`), 404), q).toEqual({ error: "not-found" });
    }

    // Signed out is 401; a POST without the right CSRF token is 403 csrf.
    expect((await mg("/api/platform/grants", { method: "POST" })).status).toBe(401);
    expect(await expectJson(await call({ ...granter, csrf: "wrong" }, "POST", "/api/platform/grants", body), 403)).toEqual({ error: "csrf" });

    // Audited in the org's log as the platform, with product, quantity and end only.
    const rows = await auditRows("org_id = ? AND action LIKE 'grant.%'", o.org_id);
    expect(rows).toEqual([
      { org_id: o.org_id, actor_kind: "platform", actor_id: granter.person_id, action: "grant.create", target: created.grant.id, detail: JSON.stringify({ product: "pro", quantity: 2, ends_at: null }) },
    ]);
  });

  it("refuses bad grant input", async () => {
    const o = await smallOrg("g-bad");
    const granter = await granterActor("g-bad-granter");
    const now = Date.now();
    const cases: [Record<string, unknown>, number, string][] = [
      [{ org_id: o.org_id, product: "volt-server", quantity: 1 }, 400, "bad-product"],
      [{ org_id: o.org_id, product: "pro", quantity: 0 }, 400, "bad-quantity"],
      [{ org_id: o.org_id, product: "pro", quantity: 1001 }, 400, "bad-quantity"],
      [{ org_id: o.org_id, product: "pro", quantity: 1.5 }, 400, "bad-quantity"],
      [{ org_id: o.org_id, product: "pro", quantity: "2" }, 400, "bad-quantity"],
      [{ org_id: o.org_id, product: "pro", quantity: 1, note: "" }, 400, "bad-note"],
      [{ org_id: o.org_id, product: "pro", quantity: 1, note: 5 }, 400, "bad-note"],
      [{ org_id: o.org_id, product: "pro", quantity: 1, note: "x".repeat(501) }, 400, "bad-note"],
      [{ org_id: o.org_id, product: "pro", quantity: 1, ends_at: "tomorrow" }, 400, "bad-ends-at"],
      [{ org_id: o.org_id, product: "pro", quantity: 1, ends_at: iso(now - HOUR) }, 400, "bad-ends-at"],
      [{ org_id: o.org_id, product: "pro", quantity: 1, starts_at: iso(now + 2 * HOUR), ends_at: iso(now + HOUR) }, 400, "bad-ends-at"],
      [{ org_id: o.org_id, product: "pro", quantity: 1, starts_at: "soon" }, 400, "bad-starts-at"],
      [{ product: "pro", quantity: 1 }, 400, "bad-target"],
      [{ org_id: o.org_id, email: "x@example.com", new_org_name: "X", product: "pro", quantity: 1 }, 400, "bad-target"],
      [{ email: "x@example.com", product: "pro", quantity: 1 }, 400, "bad-target"],
      [{ email: "not-an-email", new_org_name: "X", product: "pro", quantity: 1 }, 400, "bad-email"],
      [{ email: "x@example.com", new_org_name: "  ", product: "pro", quantity: 1 }, 400, "bad-name"],
      [{ org_id: "nope", product: "pro", quantity: 1 }, 404, "not-found"],
      [{ org_id: "o_AAAAAAAAAAAAAAAA", product: "pro", quantity: 1 }, 404, "not-found"],
    ];
    for (const [body, status, error] of cases) {
      expect(await expectJson(await call(granter, "POST", "/api/platform/grants", { note: "n", ...body }), status), JSON.stringify(body)).toEqual({ error });
    }
    expect(await expectJson(await mg("/api/platform/grants", { method: "POST", headers: { cookie: granter.cookie, origin: "https://manage.test", "x-csrf-token": granter.csrf, "content-type": "application/json" }, body: "{" }), 400)).toEqual({ error: "bad-json" });
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM grants WHERE org_id = ?").bind(o.org_id).first("n")).toBe(0);
    for (const id of ["nope", "g_AAAAAAAAAAAAAAAA"]) {
      expect(await expectJson(await call(granter, "POST", `/api/platform/grants/${id}/end`, {}), 404)).toEqual({ error: "not-found" });
    }
  });

  it("grant to an org raises available seats; an ended grant stops counting at ends_at", async () => {
    const o = await smallOrg("g-end");
    const granter = await granterActor("g-end-granter");
    expect(await seatsOf(o.owner)).toEqual({ pro: pool(0), edge: pool(0), volt: { on: false } });
    const { grant: g } = await grant(granter, { org_id: o.org_id, product: "pro", quantity: 3 });
    expect(await seatsOf(o.member)).toEqual({ pro: pool(3), edge: pool(0), volt: { on: false } });

    // An end in the future: still counting now, not after it.
    const at = Date.now() + HOUR;
    const ended = await endGrant(granter, g.id, { ends_at: iso(at) });
    expect(ended).toMatchObject({ id: g.id, ends_at: iso(at), active: true });
    expect((await seatsOf(o.owner)).pro).toEqual(pool(3));
    expect((await seatSummary(env.DB, o.org_id, at - 1)).pro.granted).toBe(3);
    expect((await seatSummary(env.DB, o.org_id, at)).pro.granted).toBe(0);

    // Ending again with no body ends it now; a later end never extends it.
    const res = await mg(`/api/platform/grants/${g.id}/end`, { method: "POST", headers: { cookie: granter.cookie, origin: "https://manage.test", "x-csrf-token": granter.csrf } });
    const now = (await expectJson<{ grant: GrantBody }>(res, 200)).grant;
    expect(now.active).toBe(false);
    expect(Date.parse(now.ends_at as string)).toBeLessThan(at);
    expect((await seatsOf(o.owner)).pro).toEqual(pool(0));
    const again = await endGrant(granter, g.id, { ends_at: iso(at + HOUR) });
    expect(again.ends_at).toBe(now.ends_at);
    expect(await expectJson(await call(granter, "POST", `/api/platform/grants/${g.id}/end`, { ends_at: "never" }), 400)).toEqual({ error: "bad-ends-at" });
    expect(await expectJson(await call(granter, "POST", `/api/platform/grants/${g.id}/end`, { ends_at: iso(Date.now() - HOUR) }), 400)).toEqual({ error: "bad-ends-at" });

    // Never deleted; each change audited once.
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM grants WHERE id = ?").bind(g.id).first("n")).toBe(1);
    const rows = await auditRows("org_id = ? AND action = 'grant.end'", o.org_id);
    expect(rows.map((r) => [r.actor_kind, r.target, JSON.parse(r.detail as string)])).toEqual([
      ["platform", g.id, { product: "pro", quantity: 3, ends_at: iso(at) }],
      ["platform", g.id, { product: "pro", quantity: 3, ends_at: now.ends_at }],
    ]);
  });

  it("free grants stack: two grants of 2 and 3 → granted 5", async () => {
    const o = await smallOrg("g-stack");
    const granter = await granterActor("g-stack-granter");
    await grant(granter, { org_id: o.org_id, product: "edge", quantity: 2 });
    await grant(granter, { org_id: o.org_id, product: "edge", quantity: 3, ends_at: iso(Date.now() + 24 * HOUR) });
    expect(await seatsOf(o.owner)).toEqual({ pro: pool(0), edge: pool(5), volt: { on: false } });
  });

  it("grant with a future starts_at does not count yet", async () => {
    const o = await smallOrg("g-future");
    const granter = await granterActor("g-future-granter");
    const starts = Date.now() + HOUR;
    const { grant: g } = await grant(granter, { org_id: o.org_id, product: "pro", quantity: 4, starts_at: iso(starts) });
    expect(g).toMatchObject({ starts_at: iso(starts), active: false });
    expect((await seatsOf(o.owner)).pro).toEqual(pool(0));
    expect((await seatSummary(env.DB, o.org_id, starts)).pro).toEqual(pool(4));
  });

  it("grant to a new email: first sign-in via the invite creates the org with the seats on it", async () => {
    const granter = await granterActor("g-new-granter");
    const who = freshWho("google", "g-newcomer");
    const name = `Granted ${crypto.randomUUID().slice(0, 8)}`;
    const created = await grant(granter, { email: who.email, new_org_name: name, product: "pro", quantity: 6, note: "welcome aboard" });
    expect(created.grant).toMatchObject({ org_id: null, product: "pro", quantity: 6, pending: { email: who.email, new_org_name: name } });
    expect(created.invite_url).toMatch(/^https:\/\/manage\.test\/invite#[A-Za-z0-9_-]{32}$/);
    const token = (created.invite_url as string).split("#")[1];

    // The newcomer signs in (no org yet), then the invite page posts the token (R11).
    const idp = await sharedIdp();
    const first = await signIn(idp, "google", who);
    const m = await me(first.cookie as string);
    const newcomer: Actor = { person_id: m.person.id, email: m.person.email ?? "", cookie: first.cookie as string, csrf: m.csrf };
    const org_id = await acceptAs(newcomer, token);
    const view = await expectJson<{ org: { name: string }; me: { org_role: string; products: string[] }; seats: Seats }>(await call(newcomer, "GET", "/api/org"), 200);
    expect(view.org.name).toBe(name);
    expect(view.me).toMatchObject({ org_role: "owner", products: ["pro", "edge", "volt", "connect"] });
    expect(view.seats.pro).toEqual(pool(6));
    expect(await env.DB.prepare("SELECT org_id FROM grants WHERE id = ?").bind(created.grant.id).first("org_id")).toBe(org_id);

    // From now on the person has an org: sign-in lands on `next` ("/"), never the /welcome choice.
    const later = await signIn(idp, "google", who);
    expect(later.res.headers.get("location")).toBe("/");

    // Audit: created pending (no org), attached in the new org; never the token or the URL.
    const created_rows = await auditRows("target = ?", created.grant.id);
    expect(created_rows.map((r) => [r.org_id, r.actor_kind, r.action])).toEqual([
      [null, "platform", "grant.create"],
      [org_id, "person", "grant.attach"],
    ]);
    const { results } = await env.DB.prepare("SELECT * FROM audit").all();
    const text = JSON.stringify(results);
    expect(text).not.toContain(token);
    expect(text).not.toContain(created.invite_url as string);
  });

  it("the same grant invite accepted twice never creates two orgs", async () => {
    const granter = await granterActor("g-twice-granter");
    const name = `Twice ${crypto.randomUUID().slice(0, 8)}`;
    const created = await grant(granter, { email: `twice-${crypto.randomUUID().slice(0, 8)}@example.com`, new_org_name: name, product: "edge", quantity: 2 });
    const token = (created.invite_url as string).split("#")[1];
    const [p1, p2, p3] = [await signInActor("twice-1"), await signInActor("twice-2"), await signInActor("twice-3")];

    // Two people racing on the link: exactly one wins.
    const raced = await Promise.all([p1, p2].map((p) => call(p, "POST", "/api/invites/accept", { token })));
    expect(raced.map((r) => r.status).sort()).toEqual([200, 404]);
    const winner = raced[0].status === 200 ? p1 : p2;
    const org_id = await acceptAs(winner, token);
    expect(await acceptAs(winner, token)).toBe(org_id);
    expect((await call(p3, "POST", "/api/invites/accept", { token })).status).toBe(404);

    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM orgs WHERE name = ?").bind(name).first("n")).toBe(1);
    expect(await env.DB.prepare("SELECT org_id FROM grants WHERE id = ?").bind(created.grant.id).first("org_id")).toBe(org_id);
    expect((await auditRows("action = 'grant.attach' AND target = ?", created.grant.id)).length).toBe(1);
    expect((await seatsOf(winner)).edge).toEqual(pool(2));
  });

  it("pending grant ignores a microsoft sign-in with the same email", async () => {
    const granter = await granterActor("g-ms-granter");
    const ms = freshWho("microsoft", "g-ms");
    const name = `MS ${crypto.randomUUID().slice(0, 8)}`;
    const created = await grant(granter, { email: ms.email, new_org_name: name, product: "pro", quantity: 1 });
    const pending = async () => env.DB.prepare("SELECT g.org_id, i.used_at FROM grants g JOIN invites i ON i.id = g.invite_id WHERE g.id = ?").bind(created.grant.id).first();
    const idp = await sharedIdp();

    // Microsoft, even claiming a verified email: nothing is claimed.
    const r = await signIn(idp, "microsoft", ms, { claims: { email_verified: true } });
    expect(r.res.headers.get("location")).toBe("/welcome");
    expect((await me(r.cookie as string)).orgs).toEqual([]);
    expect(await pending()).toEqual({ org_id: null, used_at: null });

    // A verified Google email equal to it does not claim it either: a grant invite is link-only.
    const g = { ...freshWho("google", "g-ms-google"), email: ms.email };
    const rg = await signIn(idp, "google", g);
    expect(rg.res.headers.get("location")).toBe("/welcome");
    expect(await pending()).toEqual({ org_id: null, used_at: null });

    // The link still works for the Microsoft account.
    const m = await me(r.cookie as string);
    const msActor: Actor = { person_id: m.person.id, email: m.person.email ?? "", cookie: r.cookie as string, csrf: m.csrf };
    const org_id = await acceptAs(msActor, (created.invite_url as string).split("#")[1]);
    expect((await pending())?.org_id).toBe(org_id);
    expect((await seatsOf(msActor)).pro).toEqual(pool(1));
  });

  it("volt grant quantity must be 1; volt.on reflects an active volt grant", async () => {
    const o = await smallOrg("g-volt");
    const granter = await granterActor("g-volt-granter");
    expect(await expectJson(await call(granter, "POST", "/api/platform/grants", { org_id: o.org_id, product: "volt", quantity: 2, note: "n" }), 400)).toEqual({ error: "bad-quantity" });
    expect((await seatsOf(o.owner)).volt).toEqual({ on: false });
    const { grant: g } = await grant(granter, { org_id: o.org_id, product: "volt", quantity: 1 });
    expect(await seatsOf(o.owner)).toEqual({ pro: pool(0), edge: pool(0), volt: { on: true } });
    await endGrant(granter, g.id);
    expect((await seatsOf(o.owner)).volt).toEqual({ on: false });
  });

  it("ending a grant never touches machines (no lease changes)", async () => {
    const o = await smallOrg("g-machines");
    const granter = await granterActor("g-machines-granter");
    const { grant: g } = await grant(granter, { org_id: o.org_id, product: "pro", quantity: 2 });
    const snapshot = async () => {
      const { results } = await env.DB.prepare("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' AND name NOT LIKE '_cf_%' AND name NOT IN ('audit', 'grants', 'd1_migrations') ORDER BY name").all<{ name: string }>();
      const out: Record<string, unknown> = {};
      for (const { name } of results) out[name] = (await env.DB.prepare(`SELECT * FROM ${name}`).all()).results;
      return out;
    };
    const before = await snapshot();
    await endGrant(granter, g.id);
    expect(await snapshot()).toEqual(before);
    const rows = await auditRows("org_id = ? AND id > (SELECT MAX(id) FROM audit WHERE action = 'grant.create' AND target = ?)", o.org_id, g.id);
    expect(rows.map((r) => r.action)).toEqual(["grant.end"]);
  });

  it("an acting platform admin sees the seats but takes no products", async () => {
    const o = await smallOrg("g-acting");
    const granter = await granterActor("g-acting-granter");
    await grant(granter, { org_id: o.org_id, product: "pro", quantity: 2 });
    const pa = await platformAdminActor("g-acting-pa");
    await expectJson(await call(pa, "POST", "/api/platform/act-as", { org_id: o.org_id }), 200);
    const view = await expectJson<{ me: { products: string[] }; seats: Seats }>(await call(pa, "GET", "/api/org"), 200);
    expect(view.me.products).toEqual([]);
    expect(view.seats.pro).toEqual(pool(2));
  });

  it("a licence granter grants to an org without acting for it or belonging to it", async () => {
    const o = await smallOrg("g-noact");
    const granter = await granterActor("g-noact-granter");
    await grant(granter, { org_id: o.org_id, product: "edge", quantity: 1 });
    expect(await env.DB.prepare("SELECT current_org, acting FROM sessions WHERE person_id = ?").bind(granter.person_id).first()).toEqual({ current_org: null, acting: 0 });
    expect((await seatsOf(o.owner)).edge).toEqual(pool(1));
  });

  it("R44 lists every org's seats from one grouped read; grantedSql agrees with it", async () => {
    const o1 = await smallOrg("g-r44a");
    const o2 = await smallOrg("g-r44b");
    const granter = await granterActor("g-r44-granter");
    await grant(granter, { org_id: o1.org_id, product: "pro", quantity: 2 });
    await grant(granter, { org_id: o1.org_id, product: "volt", quantity: 1 });
    await grant(granter, { org_id: o2.org_id, product: "edge", quantity: 7 });
    const pa = await platformAdminActor("g-r44-pa");
    const listed = await expectJson<{ orgs: { id: string; seats: Seats }[] }>(await call(pa, "GET", "/api/platform/orgs"), 200);
    const seatsFor = (id: string) => listed.orgs.find((x) => x.id === id)?.seats;
    expect(seatsFor(o1.org_id)).toEqual({ pro: pool(2), edge: pool(0), volt: { on: true } });
    expect(seatsFor(o2.org_id)).toEqual({ pro: pool(0), edge: pool(7), volt: { on: false } });

    const now = Date.now();
    const many = await seatSummaries(env.DB, [o1.org_id, o2.org_id, "o_AAAAAAAAAAAAAAAA"], now);
    expect(many.get(o1.org_id)).toEqual(await seatSummary(env.DB, o1.org_id, now));
    expect(many.get("o_AAAAAAAAAAAAAAAA")).toEqual({ pro: pool(0), edge: pool(0), volt: { on: false } });
    expect((await seatSummaries(env.DB, [], now)).size).toBe(0);
    for (const [org, product, want] of [
      [o1.org_id, "pro", 2],
      [o2.org_id, "edge", 7],
      [o2.org_id, "pro", 0],
    ] as const) {
      const got = await env.DB.prepare(`SELECT ${grantedSql(product, { org: "?1", now: "?2" })} AS n`).bind(org, now).first("n");
      expect(got, `${product}`).toBe(want);
    }
  });

  it("the org a grant invite creates is opened by R11 like any invite", async () => {
    const granter = await granterActor("g-open-granter");
    const created = await grant(granter, { email: `open-${crypto.randomUUID().slice(0, 8)}@example.com`, new_org_name: "Opened", product: "pro", quantity: 1 });
    const p = await signInActor("g-open");
    const org_id = await acceptAs(p, (created.invite_url as string).split("#")[1]);
    expect((await me(p.cookie)).current_org).toBe(org_id);
    await open(p, org_id);
  });
});
