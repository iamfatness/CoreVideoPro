// Shows (R24-R26), the org audit view (R33) and the membership show allow-list. Every fixture is
// fresh (new people, new orgs, unique slugs), so tests share D1 safely.
import { env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import "../src/index";
import { newId } from "../src/lib/crypto";
import { RESERVED_SLUGS, SHOWS_PER_ORG_MAX, SLUG_HOLD_MS, SLUG_RE } from "../src/shows/shows";
import { mg, ORIGIN } from "./helpers";
import { acceptAs, call, createShowAs, expectJson, freshSlug, inviteAs, joinAs, joinCodeOf, signInActor, smallOrg, type ShowBody } from "./world";

type AuditEntryBody = { id: number; at: string; actor_kind: string; actor: { id: string | null; label: string | null }; action: string; target: string | null; outcome: string };
type AuditBody = { entries: AuditEntryBody[]; next_before: number | null };

async function auditActions(org_id: string): Promise<string[]> {
  const { results } = await env.DB.prepare("SELECT action FROM audit WHERE org_id = ? ORDER BY id").bind(org_id).all<{ action: string }>();
  return results.map((r) => r.action);
}

async function showsOf(actor: Parameters<typeof call>[0]): Promise<ShowBody[]> {
  return (await expectJson<{ shows: ShowBody[] }>(await call(actor, "GET", "/api/org/shows"), 200)).shows;
}

describe("shows", () => {
  it("admin creates a show; slug is unique across all orgs (409 slug-taken)", async () => {
    const a = await smallOrg("show-a");
    const b = await smallOrg("show-b");
    const slug = freshSlug("studio");
    const res = await call(a.admin, "POST", "/api/org/shows", { name: "  Office Hours  ", slug, mukana_event: "officehours" });
    const { show } = await expectJson<{ show: ShowBody }>(res, 201);
    expect(show).toEqual({ id: expect.stringMatching(/^s_[A-Za-z0-9_-]{16}$/), name: "Office Hours", slug, mukana_event: "officehours", archived: false, machines: [] });
    expect(await env.DB.prepare("SELECT org_id FROM shows WHERE id = ?").bind(show.id).first("org_id")).toBe(a.org_id);

    // The same slug in another org, or the same org, is taken.
    expect(await expectJson(await call(b.admin, "POST", "/api/org/shows", { name: "Other", slug }), 409)).toEqual({ error: "slug-taken" });
    expect(await expectJson(await call(a.owner, "POST", "/api/org/shows", { name: "Again", slug }), 409)).toEqual({ error: "slug-taken" });
    // Renaming another show onto a taken slug is 409 too.
    const other = await createShowAs(b.admin, { name: "B show" });
    expect(await expectJson(await call(b.admin, "POST", `/api/org/shows/${other.id}`, { slug }), 409)).toEqual({ error: "slug-taken" });

    // A member may not create a show.
    expect(await expectJson(await call(a.member, "POST", "/api/org/shows", { name: "No", slug: freshSlug("no") }), 403)).toEqual({ error: "admin-only" });
    expect(await auditActions(a.org_id)).toContain("show.create");
    expect((await auditActions(b.org_id)).filter((x) => x === "show.create")).toHaveLength(1);
    // Nothing of A's show in B's list.
    const text = await (await call(b.admin, "GET", "/api/org/shows")).text();
    expect(text).not.toContain(show.id);
    expect(text).not.toContain(slug);
  });

  it("member sees only allow-listed shows; admin sees all", async () => {
    const o = await smallOrg("allow");
    const s1 = await createShowAs(o.admin, { name: "One" });
    const s2 = await createShowAs(o.admin, { name: "Two" });
    // null allow-list = every show.
    expect((await showsOf(o.member)).map((s) => s.id).sort()).toEqual([s1.id, s2.id].sort());
    await expectJson(await call(o.admin, "POST", `/api/org/people/${o.member.person_id}`, { shows: [s1.id] }), 200);
    expect((await showsOf(o.member)).map((s) => s.id)).toEqual([s1.id]);
    expect((await showsOf(o.admin)).map((s) => s.id).sort()).toEqual([s1.id, s2.id].sort());
    expect((await showsOf(o.owner)).map((s) => s.id).sort()).toEqual([s1.id, s2.id].sort());
    // An admin with an allow-list still sees every show.
    await expectJson(await call(o.owner, "POST", `/api/org/people/${o.admin.person_id}`, { shows: [s2.id] }), 200);
    expect((await showsOf(o.admin)).map((s) => s.id).sort()).toEqual([s1.id, s2.id].sort());
    // An empty allow-list = no shows.
    await expectJson(await call(o.admin, "POST", `/api/org/people/${o.member.person_id}`, { shows: [] }), 200);
    expect(await showsOf(o.member)).toEqual([]);
  });

  it("slug rules: lower-case, 3-48, [a-z0-9-]", async () => {
    const long = "a" + "-b".repeat(23) + "c";
    expect(long).toHaveLength(48);
    for (const ok of ["abc", "a-b", "0-9", "x".repeat(48), long, "office-hours-2"]) expect(SLUG_RE.test(ok), ok).toBe(true);
    for (const bad of ["ab", "x".repeat(49), "Abc", "ABC", "a_b", "a b", "a.b", "ü-show", "", "---", "-abc", "abc-", "a--b", "-ab", long + "d"]) expect(SLUG_RE.test(bad), bad).toBe(false);
    const o = await smallOrg("slug");
    for (const body of [
      { name: "x", slug: "ab" },
      { name: "x", slug: "Office-Hours" },
      { name: "x", slug: "x".repeat(49) },
      { name: "x", slug: "a_b-c" },
      { name: "x", slug: "---" },
      { name: "x", slug: "-abc" },
      { name: "x", slug: "abc-" },
      { name: "x", slug: "a--b" },
      { name: "x", slug: "api" },
      { name: "x", slug: "tally" },
      { name: "x", slug: "www" },
      { name: "x", slug: 123 },
      { name: "x" },
    ]) {
      expect(await expectJson(await call(o.admin, "POST", "/api/org/shows", body), 400), JSON.stringify(body)).toEqual({ error: "bad-slug" });
    }
    for (const body of [{ slug: freshSlug("n") }, { name: "", slug: freshSlug("n") }, { name: "a\u0007b", slug: freshSlug("n") }, { name: "x".repeat(81), slug: freshSlug("n") }]) {
      expect(await expectJson(await call(o.admin, "POST", "/api/org/shows", body), 400), JSON.stringify(body)).toEqual({ error: "bad-name" });
    }
    for (const mukana_event of [5, "", "has space", "x".repeat(65)]) {
      expect(await expectJson(await call(o.admin, "POST", "/api/org/shows", { name: "x", slug: freshSlug("m"), mukana_event }), 400)).toEqual({ error: "bad-mukana-event" });
    }
    const res = await mg400(o.admin);
    expect(res).toEqual({ error: "bad-json" });
    expect(await auditActions(o.org_id)).not.toContain("show.create");
  });

  it("update: rename, re-slug, archive; audit names each; bad input is 400; unknown is 404", async () => {
    const o = await smallOrg("upd-show");
    const s = await createShowAs(o.admin, { name: "Before", mukana_event: "officehours" });
    const slug = freshSlug("after");
    const { show } = await expectJson<{ show: ShowBody }>(await call(o.admin, "POST", `/api/org/shows/${s.id}`, { name: "After", slug, mukana_event: null }), 200);
    expect(show).toEqual({ id: s.id, name: "After", slug, mukana_event: null, archived: false, machines: [] });
    // The old slug is free again.
    await createShowAs(o.admin, { name: "Reuse", slug: s.slug });
    const archived = await expectJson<{ show: ShowBody }>(await call(o.admin, "POST", `/api/org/shows/${s.id}`, { archived: true }), 200);
    expect(archived.show.archived).toBe(true);
    // Archived shows are still listed (flagged) for admins.
    expect((await showsOf(o.admin)).find((x) => x.id === s.id)?.archived).toBe(true);
    const restored = await expectJson<{ show: ShowBody }>(await call(o.admin, "POST", `/api/org/shows/${s.id}`, { archived: false }), 200);
    expect(restored.show.archived).toBe(false);
    expect((await auditActions(o.org_id)).filter((a) => a.startsWith("show."))).toEqual(["show.create", "show.update", "show.create", "show.archive", "show.update"]);

    for (const patch of [{}, { archived: "yes" }, { name: "" }, { slug: "NO" }, { mukana_event: 1 }]) {
      expect((await call(o.admin, "POST", `/api/org/shows/${s.id}`, patch)).status, JSON.stringify(patch)).toBe(400);
    }
    expect(await expectJson(await call(o.admin, "POST", `/api/org/shows/${s.id}`, {}), 400)).toEqual({ error: "nothing-to-change" });
    expect(await expectJson(await call(o.admin, "POST", `/api/org/shows/${newId("s")}`, { name: "x" }), 404)).toEqual({ error: "not-found" });
    expect(await expectJson(await call(o.admin, "POST", `/api/org/shows/not-an-id`, { name: "x" }), 404)).toEqual({ error: "not-found" });
    expect(await expectJson(await call(o.member, "POST", `/api/org/shows/${s.id}`, { name: "x" }), 403)).toEqual({ error: "admin-only" });
  });
});

/** A non-JSON body on R25. */
async function mg400(admin: Parameters<typeof call>[0]): Promise<unknown> {
  const res = await mg("/api/org/shows", {
    method: "POST",
    headers: { cookie: admin.cookie, origin: ORIGIN, "x-csrf-token": admin.csrf, "content-type": "application/json" },
    body: "{not json",
  });
  return expectJson(res, 400);
}

describe("membership show allow-list", () => {
  it("every write that sets shows rejects ids that are not shows in this org (400 bad-shows)", async () => {
    const a = await smallOrg("al-a");
    const b = await smallOrg("al-b");
    const aShow = await createShowAs(a.admin, { name: "A secret show" });
    const bShow = await createShowAs(b.admin, { name: "B show" });
    const auditBefore = await auditActions(b.org_id);

    // R16 update, R19 invite, R22 approve, each with A's show id or an unknown one, as B's admin.
    const requester = await signInActor("al-req");
    const jr = await joinAs(requester, await joinCodeOf(b.admin));
    for (const shows of [[aShow.id], [bShow.id, aShow.id], [newId("s")]]) {
      for (const [path, body] of [
        [`/api/org/people/${b.member.person_id}`, { shows }],
        ["/api/org/invites", { org_role: "member", products: ["pro"], shows }],
        [`/api/org/join-requests/${jr}/approve`, { org_role: "member", products: ["pro"], shows }],
      ] as const) {
        const res = await call(b.admin, "POST", path, body);
        const text = await res.text();
        expect(res.status, `${path} ${JSON.stringify(shows)}`).toBe(400);
        expect(JSON.parse(text)).toEqual({ error: "bad-shows" });
        for (const secret of [aShow.name, aShow.slug, a.name, a.org_id]) expect(text).not.toContain(secret);
      }
    }
    // Nothing changed and nothing was audited.
    expect(await auditActions(b.org_id)).toEqual([...auditBefore, "join-request.create"]);
    expect(await env.DB.prepare("SELECT shows FROM memberships WHERE org_id = ? AND person_id = ?").bind(b.org_id, b.member.person_id).first("shows")).toBeNull();
    expect(await env.DB.prepare("SELECT status FROM join_requests WHERE id = ?").bind(jr).first("status")).toBe("pending");

    // B's own show is accepted everywhere; an archived show may stay on an allow-list.
    await expectJson(await call(b.admin, "POST", `/api/org/shows/${bShow.id}`, { archived: true }), 200);
    await expectJson(await call(b.admin, "POST", `/api/org/people/${b.member.person_id}`, { shows: [bShow.id] }), 200);
    const inv = await inviteAs(b.admin, { org_role: "member", products: ["pro"], shows: [bShow.id] });
    await expectJson(await call(b.admin, "POST", `/api/org/join-requests/${jr}/approve`, { org_role: "member", products: ["pro"], shows: [bShow.id] }), 200);
    const joiner = await signInActor("al-joiner");
    await acceptAs(joiner, inv.token);
    expect(await env.DB.prepare("SELECT shows FROM memberships WHERE org_id = ? AND person_id = ?").bind(b.org_id, joiner.person_id).first("shows")).toBe(JSON.stringify([bShow.id]));
  });
});

describe("org audit view", () => {
  it("org audit lists only this org, newest first, paged by before", async () => {
    const a = await smallOrg("audit-a");
    const b = await smallOrg("audit-b");
    await createShowAs(a.admin, { name: "A audited" });
    await createShowAs(b.admin, { name: "B audited" });
    const all = await env.DB.prepare("SELECT id, action FROM audit WHERE org_id = ? ORDER BY id DESC").bind(a.org_id).all<{ id: number; action: string }>();
    expect(all.results.length).toBeGreaterThan(4);

    const first = await expectJson<AuditBody>(await call(a.admin, "GET", "/api/org/audit?limit=3"), 200);
    expect(first.entries.map((e) => e.id)).toEqual(all.results.slice(0, 3).map((r) => r.id));
    expect(first.entries[0]).toEqual({
      id: all.results[0].id,
      at: expect.stringMatching(/^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d{3})?Z$/),
      actor_kind: "person",
      actor: { id: a.admin.person_id, label: a.admin.email },
      action: "show.create",
      target: expect.stringMatching(/^s_/),
      outcome: "ok",
    });
    expect(first.next_before).toBe(first.entries[2].id);
    const rest: AuditEntryBody[] = [];
    let before: number | null = first.next_before;
    while (before !== null) {
      const page: AuditBody = await expectJson<AuditBody>(await call(a.admin, "GET", `/api/org/audit?limit=3&before=${before}`), 200);
      rest.push(...page.entries);
      before = page.next_before;
    }
    expect([...first.entries, ...rest].map((e) => e.id)).toEqual(all.results.map((r) => r.id));

    // Default page, nothing of B's.
    const text = await (await call(a.owner, "GET", "/api/org/audit")).text();
    const body = JSON.parse(text) as AuditBody;
    expect(body.entries.length).toBe(all.results.length);
    expect(body.next_before).toBeNull();
    for (const secret of [b.org_id, b.name, b.owner.person_id, b.admin.person_id, b.admin.email]) expect(text).not.toContain(secret);
    // No detail column in the answer.
    expect(Object.keys(body.entries[0]).sort()).toEqual(["action", "actor", "actor_kind", "at", "id", "outcome", "target"]);

    // Admins only; bad paging is 400.
    expect(await expectJson(await call(a.member, "GET", "/api/org/audit"), 403)).toEqual({ error: "admin-only" });
    for (const q of ["limit=0", "limit=201", "limit=x", "before=-1", "before=abc", "limit=1.5"]) {
      expect(await expectJson(await call(a.admin, "GET", `/api/org/audit?${q}`), 400), q).toEqual({ error: "bad-query" });
    }
    expect((await expectJson<AuditBody>(await call(a.admin, "GET", "/api/org/audit?limit=200"), 200)).entries.length).toBe(all.results.length);
  });
});

describe("slug namespace", () => {
  it("reserved slugs are refused exactly (400 bad-slug), also on re-slug", async () => {
    expect(RESERVED_SLUGS).toEqual(
      new Set(
        "api www admin auth app manage platform tally remote questions edge pro volt corevideo static assets help support status login signin signup invite join org orgs show shows new settings account billing docs mail email healthz".split(
          " ",
        ),
      ),
    );
    const o = await smallOrg("reserved");
    for (const slug of RESERVED_SLUGS) {
      expect(await expectJson(await call(o.admin, "POST", "/api/org/shows", { name: "x", slug }), 400), slug).toEqual({ error: "bad-slug" });
    }
    const s = await createShowAs(o.admin, { name: "Rs" });
    expect(await expectJson(await call(o.admin, "POST", `/api/org/shows/${s.id}`, { slug: "admin" }), 400)).toEqual({ error: "bad-slug" });
    // Exact match only: a reserved word inside a slug is fine.
    await createShowAs(o.admin, { name: "Api show", slug: freshSlug("api") });
  });

  it("an org holds at most 200 shows, archived ones included (409 show-limit)", async () => {
    expect(SHOWS_PER_ORG_MAX).toBe(200);
    const o = await smallOrg("cap");
    const now = Date.now();
    const stmts: D1PreparedStatement[] = [];
    for (let i = 0; i < SHOWS_PER_ORG_MAX - 1; i++) {
      stmts.push(
        env.DB.prepare("INSERT INTO shows (id, org_id, name, slug, archived, created_at) VALUES (?, ?, ?, ?, ?, ?)").bind(newId("s"), o.org_id, `S${i}`, freshSlug(`cap${i}`), i % 2, now),
      );
    }
    await env.DB.batch(stmts);
    const last = await createShowAs(o.admin, { name: "The 200th" });
    const slug = freshSlug("over");
    expect(await expectJson(await call(o.admin, "POST", "/api/org/shows", { name: "201", slug }), 409)).toEqual({ error: "show-limit" });
    await expectJson(await call(o.admin, "POST", `/api/org/shows/${last.id}`, { archived: true }), 200);
    expect(await expectJson(await call(o.admin, "POST", "/api/org/shows", { name: "201", slug }), 409)).toEqual({ error: "show-limit" });
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM shows WHERE org_id = ?").bind(o.org_id).first("n")).toBe(SHOWS_PER_ORG_MAX);
    // Another org is not affected, and the refused slug was not consumed.
    const other = await smallOrg("cap-other");
    await createShowAs(other.admin, { name: "Fine", slug });
  });

  it("archived shows keep their slug", async () => {
    const a = await smallOrg("arch-a");
    const b = await smallOrg("arch-b");
    const s = await createShowAs(a.admin, { name: "Kept" });
    await expectJson(await call(a.admin, "POST", `/api/org/shows/${s.id}`, { archived: true }), 200);
    expect(await expectJson(await call(b.admin, "POST", "/api/org/shows", { name: "Taker", slug: s.slug }), 409)).toEqual({ error: "slug-taken" });
  });

  it("a re-slugged show's old slug is held for its org for 90 days; another org gets 409 slug-taken", async () => {
    expect(SLUG_HOLD_MS).toBe(90 * 24 * 3600_000);
    const a = await smallOrg("hold-a");
    const b = await smallOrg("hold-b");
    const s = await createShowAs(a.admin, { name: "Moving" });
    const old = s.slug;
    const before = Date.now();
    await expectJson(await call(a.admin, "POST", `/api/org/shows/${s.id}`, { slug: freshSlug("moved") }), 200);
    const hold = await env.DB.prepare("SELECT org_id, held_until FROM slug_holds WHERE slug = ?").bind(old).first<{ org_id: string; held_until: number }>();
    expect(hold?.org_id).toBe(a.org_id);
    expect(hold?.held_until).toBeGreaterThanOrEqual(before + SLUG_HOLD_MS);
    expect(hold?.held_until).toBeLessThanOrEqual(Date.now() + SLUG_HOLD_MS);

    // Another org can neither create with it nor re-slug onto it.
    expect(await expectJson(await call(b.admin, "POST", "/api/org/shows", { name: "Squat", slug: old }), 409)).toEqual({ error: "slug-taken" });
    const bs = await createShowAs(b.admin, { name: "B" });
    expect(await expectJson(await call(b.admin, "POST", `/api/org/shows/${bs.id}`, { slug: old }), 409)).toEqual({ error: "slug-taken" });
    expect(await env.DB.prepare("SELECT slug FROM shows WHERE id = ?").bind(bs.id).first("slug")).toBe(bs.slug);
    expect(await env.DB.prepare("SELECT COUNT(*) AS n FROM audit WHERE org_id = ? AND action LIKE 'show.%'").bind(b.org_id).first("n")).toBe(1);

    // The same org may reuse it.
    const back = await createShowAs(a.admin, { name: "Back", slug: old });
    expect(back.slug).toBe(old);
  });

  it("an expired hold is ignored", async () => {
    const a = await smallOrg("exp-a");
    const b = await smallOrg("exp-b");
    const s = await createShowAs(a.admin, { name: "Gone" });
    const old = s.slug;
    await expectJson(await call(a.admin, "POST", `/api/org/shows/${s.id}`, { slug: freshSlug("next") }), 200);
    await env.DB.prepare("UPDATE slug_holds SET held_until = ? WHERE slug = ?").bind(Date.now() - 1, old).run();
    const taken = await createShowAs(b.admin, { name: "Taken", slug: old });
    expect(taken.slug).toBe(old);
  });
});
