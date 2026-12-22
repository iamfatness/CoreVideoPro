// Email verification is surfaced, never implied (Review Focus 1, the display half): R7, R15 and R21
// carry `email_verified` beside every email; an unverified address never replaces a verified one;
// audit labels mark an unverified address. Every fixture is fresh, so tests share D1 safely.
import { env } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import "../src/index";
import { freshWho, me, sharedIdp, signIn } from "./fakeIdp";
import { call, expectJson, joinAs, joinCodeOf, signInActor, smallOrg } from "./world";

type Person = { id: string; email: string | null; email_verified: boolean; name: string };
type JoinRequestRow = { id: string; person: Person; status: string };
type PersonRow = { person_id: string; email: string | null; email_verified: boolean };

describe("email_verified", () => {
  it("nOAuth: a Microsoft account presenting the owner's email is shown unverified in R7, R21 and R15, and audited as such", async () => {
    const o = await smallOrg("noauth");
    const ownerMe = await me(o.owner.cookie);
    expect(ownerMe.person).toEqual({ id: o.owner.person_id, email: o.owner.email, email_verified: true, name: expect.any(String) });

    // The attacker's tenant sets the user's mail to the owner's address.
    const who = { ...freshWho("microsoft", "noauth-attacker"), email: o.owner.email };
    const attacker = await signInActor("noauth-attacker", "microsoft", who);
    expect(attacker.person_id).not.toBe(o.owner.person_id);
    const am = await me(attacker.cookie);
    expect(am.person).toMatchObject({ email: o.owner.email, email_verified: false });

    const jr = await joinAs(attacker, await joinCodeOf(o.admin));
    const list = await expectJson<{ requests: JoinRequestRow[] }>(await call(o.admin, "GET", "/api/org/join-requests"), 200);
    const row = list.requests.find((r) => r.id === jr);
    expect(row?.person).toEqual({ id: attacker.person_id, email: o.owner.email, email_verified: false, name: expect.any(String) });

    // The owner's verified email is untouched.
    expect(await env.DB.prepare("SELECT email, email_verified FROM people WHERE id = ?").bind(o.owner.person_id).first()).toEqual({ email: o.owner.email, email_verified: 1 });

    // Approved, the two rows in R15 are told apart.
    await expectJson(await call(o.admin, "POST", `/api/org/join-requests/${jr}/approve`, { org_role: "member", products: [] }), 200);
    const people = await expectJson<{ people: PersonRow[] }>(await call(o.admin, "GET", "/api/org/people"), 200);
    expect(people.people.find((p) => p.person_id === o.owner.person_id)).toMatchObject({ email: o.owner.email, email_verified: true });
    expect(people.people.find((p) => p.person_id === attacker.person_id)).toMatchObject({ email: o.owner.email, email_verified: false });

    // Audit labels mark the unverified address; the verified one is plain.
    const label = (action: string, person: string) =>
      env.DB.prepare("SELECT actor_label FROM audit WHERE action = ? AND actor_id = ? ORDER BY id DESC LIMIT 1").bind(action, person).first<string>("actor_label");
    expect(await label("join-request.create", attacker.person_id)).toBe(`${o.owner.email} (unverified)`);
    expect(await label("sign-in", attacker.person_id)).toBe(`${o.owner.email} (unverified)`);
    expect(await label("join-request.approve", o.admin.person_id)).toBe(o.admin.email);
  });

  it("an unverified address never replaces a verified one at sign-in", async () => {
    const idp = await sharedIdp();
    const who = freshWho("google", "keep-verified");
    const first = await signIn(idp, "google", who);
    const person = (await me(first.cookie as string)).person;
    expect(person).toMatchObject({ email: who.email, email_verified: true });

    // Same Google subject, now with a different, unverified address.
    const again = await signIn(idp, "google", { ...who, email: "spoof@example.com", verified: false });
    expect((await me(again.cookie as string)).person).toMatchObject({ id: person.id, email: who.email, email_verified: true });
    expect(await env.DB.prepare("SELECT email, email_verified FROM people WHERE id = ?").bind(person.id).first()).toEqual({ email: who.email, email_verified: 1 });

    // A verified change of address is taken.
    const moved = `moved-${who.email}`;
    const third = await signIn(idp, "google", { ...who, email: moved });
    expect((await me(third.cookie as string)).person).toMatchObject({ email: moved, email_verified: true });
  });

  it("an unverified address may replace an unverified one", async () => {
    const idp = await sharedIdp();
    const who = freshWho("microsoft", "ms-move");
    const first = await signIn(idp, "microsoft", who);
    expect((await me(first.cookie as string)).person).toMatchObject({ email: who.email, email_verified: false });
    const second = await signIn(idp, "microsoft", { ...who, email: `new-${who.email}` });
    expect((await me(second.cookie as string)).person).toMatchObject({ email: `new-${who.email}`, email_verified: false });
  });
});
