// Console pages (R3): sign-in, welcome, activate, invite, privacy, terms. The server renders each
// page; same-origin modules in public/ add the behaviour. The pure parts of that behaviour
// (activate-model.js, invite-store.js) are imported and tested here directly; the DOM wiring is
// checked statically (request shapes, storage, no HTML sinks).
import { env } from "cloudflare:test";
import { beforeAll, describe, expect, it } from "vitest";
import "../src/index";
import { matchRoute } from "../src/router";
import { approvedText, errorText, formatCode, view } from "../public/activate-model.js";
import { clearPendingInvite, PENDING_INVITE_KEY, readPendingInvite, savePendingInvite, tokenFromHash, tokenFromLink } from "../public/invite-store.js";
import { mg } from "./helpers";
import { call, createOrgAs, joinAs, joinCodeOf, signInActor, smallOrg, type Actor } from "./world";

// Static files, read through the Worker exactly as a browser gets them.
async function asset(path: string): Promise<string> {
  const res = await mg(path);
  expect(res.status, path).toBe(200);
  return res.text();
}

async function pageAs(path: string, as?: Actor): Promise<Response> {
  return mg(path, as ? { headers: { cookie: as.cookie } } : undefined);
}

const EVIL = "<img src=x onerror=1>";
const PAGES = ["/", "/privacy", "/terms", "/welcome", "/activate", "/invite"];
const SCRIPTS = ["/console.js", "/home.js", "/welcome.js", "/activate.js", "/activate-model.js", "/invite.js", "/invite-store.js", "/invite-gate.js"];

let person: Actor;

beforeAll(async () => {
  person = await signInActor("pages");
  await createOrgAs(person, "Pages Org");
});

describe("R3 page routes", () => {
  it("every page path is a registered public route", () => {
    for (const p of PAGES) expect(matchRoute("GET", p)?.def.auth, p).toBe("public");
  });

  it("no page has an inline script or style; every script is same-origin", async () => {
    for (const as of [undefined, person]) {
      for (const p of PAGES) {
        const res = await pageAs(p, as);
        // Signed out, the session pages redirect to sign-in (tested below).
        if (!as && (p === "/welcome" || p === "/activate")) {
          expect(res.status, p).toBe(303);
          continue;
        }
        expect(res.status, p).toBe(200);
        const csp = res.headers.get("content-security-policy") ?? "";
        expect(csp, p).toContain("script-src 'self'");
        expect(csp, p).not.toMatch(/unsafe-inline/);
        expect(res.headers.get("referrer-policy"), p).toBe("no-referrer");
        const page = await res.text();
        expect(page, p).not.toMatch(/<script(?![^>]*\bsrc=)/);
        for (const [, src] of page.matchAll(/<script[^>]*\bsrc="([^"]*)"/g)) expect(src, p).toMatch(/^\/[^/]/);
        expect(page, p).not.toMatch(/\son[a-z]+=/i);
        expect(page, p).not.toMatch(/\sstyle=/i);
        expect(page, p).not.toMatch(/<style/i);
        expect(page, p).not.toMatch(/native Zoom/i);
      }
    }
  });

  it("scripts, the stylesheet and the fonts are served from this origin", async () => {
    for (const s of [...SCRIPTS, "/manage.css"]) await asset(s);
    for (const f of ["/fonts/SpaceGrotesk-var.woff2", "/fonts/IBMPlexMono-Regular.woff2", "/fonts/IBMPlexMono-Medium.woff2"]) {
      const res = await mg(f);
      expect(res.status, f).toBe(200);
      await res.body?.cancel();
    }
    const css = await asset("/manage.css");
    expect(css).not.toMatch(/@import|https?:\/\//);
    expect(css).toContain("prefers-color-scheme: dark");
  });

  it("signed-out / offers both providers and links /privacy and /terms", async () => {
    const page = await (await pageAs("/")).text();
    expect(page).toContain('href="/auth/google/login"');
    expect(page).toContain('href="/auth/microsoft/login"');
    expect(page).toContain("Continue with Google");
    expect(page).toContain("Continue with Microsoft");
    expect(page).toContain('href="/privacy"');
    expect(page).toContain('href="/terms"');
    // Nothing else to do there: no forms, no other buttons.
    expect(page).not.toMatch(/<form|<button/);
    // A safe next rides along on both providers; an unsafe one is dropped.
    const withNext = await (await pageAs(`/?next=${encodeURIComponent("/activate?code=BCDF-GHJK")}`)).text();
    expect(withNext).toContain(`href="/auth/google/login?next=${encodeURIComponent("/activate?code=BCDF-GHJK")}"`);
    expect(withNext).toContain(`href="/auth/microsoft/login?next=${encodeURIComponent("/activate?code=BCDF-GHJK")}"`);
    const evil = await (await pageAs(`/?next=${encodeURIComponent("//evil.example/x")}`)).text();
    expect(evil).not.toContain("evil.example");
    expect(evil).toContain('href="/auth/google/login"');
  });

  it("/welcome, /activate (and /org once it exists) redirect signed-out visitors to / with next", async () => {
    const cases: [string, string][] = [
      ["/welcome", "/welcome"],
      ["/activate?code=BCDF-GHJK", "/activate?code=BCDF-GHJK"],
    ];
    // /org is Task 12's page; it joins this rule when it is registered.
    if (matchRoute("GET", "/org")) cases.push(["/org", "/org"]);
    for (const [path, next] of cases) {
      const res = await mg(path);
      expect(res.status, path).toBe(303);
      expect(res.headers.get("location"), path).toBe(`/?next=${encodeURIComponent(next)}`);
    }
  });

  it("a signed-in visitor to / with next goes there; without next sees their organisations", async () => {
    const res = await pageAs(`/?next=${encodeURIComponent("/activate?code=BCDF-GHJK")}`, person);
    expect(res.status).toBe(303);
    expect(res.headers.get("location")).toBe("/activate?code=BCDF-GHJK");
    const evil = await pageAs(`/?next=${encodeURIComponent("//evil.example")}`, person);
    expect(evil.status).toBe(200);
    const page = await evil.text();
    expect(page).toContain("Pages Org");
    expect(page).toContain('href="/activate"');
  });

  it("a signed-in person with no organisation is sent from / to /welcome", async () => {
    const newcomer = await signInActor("newcomer");
    const res = await pageAs("/", newcomer);
    expect(res.status).toBe(303);
    expect(res.headers.get("location")).toBe("/welcome");
    const welcome = await (await pageAs("/welcome", newcomer)).text();
    expect(welcome).toContain("Join with a code");
    expect(welcome).toContain("Create an organisation");
    expect(welcome).toMatch(/invite link/i);
    expect(welcome).toContain(`<meta name="csrf-token" content="${newcomer.csrf}">`);
    expect(welcome).toContain('src="/welcome.js"');
  });

  it("/welcome shows a pending join request as waiting", async () => {
    const org = await smallOrg("waiting");
    const asker = await signInActor("asker");
    await joinAs(asker, await joinCodeOf(org.owner));
    const page = await (await pageAs("/welcome", asker)).text();
    expect(page).toContain("Waiting for approval");
    expect(page).toContain(org.name.replace(/&/g, "&amp;"));
  });

  it("/activate?code= pre-fills the code; approve posts with x-csrf-token", async () => {
    const page = await (await pageAs("/activate?code=bcdf-ghjk", person)).text();
    expect(page).toMatch(/<input[^>]*name="user_code"[^>]*value="BCDF-GHJK"/);
    expect(page).toContain(`<meta name="csrf-token" content="${person.csrf}">`);
    expect(page).toContain('src="/activate.js"');
    // Junk in the query is never echoed.
    const junk = await (await pageAs(`/activate?code=${encodeURIComponent('"><script>x</script>')}`, person)).text();
    expect(junk).not.toContain("<script>x");
    expect(junk).toMatch(/<input[^>]*name="user_code"[^>]*value=""/);

    const js = await asset("/activate.js");
    const shared = await asset("/console.js");
    expect(js).toContain('"/api/activate/lookup"');
    expect(js).toContain('"/api/activate/approve"');
    expect(js).toContain('"/api/activate/deny"');
    expect(js).toMatch(/\/api\/org\/machines\/\$\{encodeURIComponent\([^)]*\)\}\/release/);
    expect(js).toMatch(/user_code/);
    expect(js).toMatch(/show_id/);
    // Every POST goes through one helper that sends the CSRF header and JSON.
    expect(shared).toContain('"x-csrf-token"');
    expect(shared).toContain('"content-type": "application/json"');
    expect(shared).toContain('meta[name="csrf-token"]');
  });

  it("escapes org, machine and person names", async () => {
    const evilPerson = await signInActor(EVIL);
    await createOrgAs(evilPerson, EVIL);
    for (const p of ["/", "/welcome", "/activate", "/invite"]) {
      const page = await (await pageAs(p, evilPerson)).text();
      expect(page, p).not.toContain("<img src=x");
      expect(page, p).toContain("&lt;img src=x onerror=1&gt;");
    }
    // Machine names, OS strings, show names and holders are rendered by the scripts with
    // textContent only: no script uses an HTML sink.
    for (const s of SCRIPTS) {
      const js = await asset(s);
      expect(js, s).not.toMatch(/innerHTML|outerHTML|insertAdjacentHTML|document\.write|eval\(|new Function/);
    }
  });

  it("an acting platform admin sees no Approve on /activate and no join code anywhere", async () => {
    const org = await smallOrg("acting");
    const support = await signInActor("support");
    await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'platform_admin')").bind(support.person_id).run();
    expect((await call(support, "POST", "/api/platform/act-as", { org_id: org.org_id })).status).toBe(200);
    const joinCode = await joinCodeOf(org.owner);
    for (const p of ["/", "/activate", "/welcome"]) {
      const page = await (await pageAs(p, support)).text();
      expect(page, p).not.toContain(joinCode);
    }
    const page = await (await pageAs("/activate", support)).text();
    expect(page).toContain('data-acting="1"');
    expect(page).toMatch(/acting for/i);
  });

  it("/privacy and /terms describe this service", async () => {
    const privacy = await (await pageAs("/privacy")).text();
    expect(privacy).toContain("manage.corevideo.io");
    expect(privacy).toMatch(/Google/);
    expect(privacy).toMatch(/Microsoft/);
    const terms = await (await pageAs("/terms")).text();
    expect(terms).toContain("manage.corevideo.io");
  });
});

describe("activate-model.js", () => {
  const request = { product: "pro", machine_name: "Studio PC", os: "windows", kind: "venue", expires_at: "2026-12-20T12:15:00Z" };
  const org = (seats: { in_use: number; available: number }, extra: Record<string, unknown> = {}) => ({ id: "o_x", name: "Acme Live", seats, ...extra });

  it("formats user codes as XXXX-XXXX", () => {
    expect(formatCode(" bcdf ghjk ")).toBe("BCDF-GHJK");
    expect(formatCode("bcdfghjk")).toBe("BCDF-GHJK");
    expect(formatCode("bcd")).toBe("BCD");
  });

  it("a free seat: Approve enabled, seat count shown, no trial notice", () => {
    const v = view({ request, org: org({ in_use: 1, available: 2 }), can_approve: true }, { acting: false, showId: "", shows: [] });
    expect(v.approve).toBe("enabled");
    expect(v.trial).toBeNull();
    expect(v.seats).toBe("2 free Pro seats in Acme Live.");
    expect(v.showPicker).toBe("optional");
  });

  it("no free seat: Approve stays enabled and the page says the machine runs as a watermarked trial", () => {
    const v = view({ request, org: org({ in_use: 3, available: 0 }), can_approve: true }, { acting: false, showId: "", shows: [] });
    expect(v.approve).toBe("enabled");
    expect(v.trial).toBe("No free Pro seats in Acme Live. This machine will run as a trial with a watermark on its outputs.");
    // A member is not shown holders; they are told who can help.
    expect(v.holders).toBeNull();
    expect(v.addSeats).toBe("An admin of Acme Live can free a seat or add seats.");
  });

  it("no free seat, org admin: the machines holding seats are listed and adding seats is explained", () => {
    const holders = [{ id: "m_1", name: "Old PC", os: "windows", last_seen_at: null, lease_expires: "2026-12-30T00:00:00Z" }];
    const v = view({ request, org: org({ in_use: 1, available: 0 }, { holders }), can_approve: true }, { acting: false, showId: "", shows: [] });
    expect(v.approve).toBe("enabled");
    expect(v.holders).toEqual(holders);
    expect(v.addSeats).toMatch(/Release a machine/);
    expect(v.addSeats).toMatch(/add seats/i);
  });

  it("show_required: the picker is mandatory and Approve is disabled until a show is chosen", () => {
    const shows = [
      { id: "s_1", name: "Friday", archived: false },
      { id: "s_2", name: "Old", archived: true },
    ];
    const lookup = { request, org: org({ in_use: 0, available: 1 }), can_approve: true, show_required: true };
    const none = view(lookup, { acting: false, showId: "", shows });
    expect(none.showPicker).toBe("required");
    expect(none.approve).toBe("disabled");
    expect(none.shows.map((s: { id: string }) => s.id)).toEqual(["s_1"]);
    const chosen = view(lookup, { acting: false, showId: "s_1", shows });
    expect(chosen.approve).toBe("enabled");
    // A show that is not in the list does not count.
    expect(view(lookup, { acting: false, showId: "s_2", shows }).approve).toBe("disabled");
    // No usable show at all: Approve stays disabled and the page says why.
    const empty = view(lookup, { acting: false, showId: "", shows: [shows[1]] });
    expect(empty.approve).toBe("disabled");
    expect(empty.blocker?.text).toMatch(/no shows/i);
    expect(errorText("show-required", 403)).toMatch(/choose a show/i);
  });

  it("an acting platform admin cannot approve: no Approve button, a clear message, Deny still offered", () => {
    const v = view({ request, org: org({ in_use: 0, available: 1 }), can_approve: false, reason: "no-product-access" }, { acting: true, showId: "", shows: [] });
    expect(v.approve).toBe("hidden");
    expect(v.deny).toBe(true);
    expect(v.blocker?.text).toBe("You're acting for Acme Live as support. Support can't approve machines. You can deny this request.");
    expect(errorText("no-product-access", 403)).toMatch(/doesn't include/);
  });

  it("reasons and errors read as plain sentences", () => {
    expect(view({ request, org: null, can_approve: false, reason: "no-org" }, { acting: false, showId: "", shows: [] }).blocker?.href).toBe("/welcome");
    expect(view({ request, org: org({ in_use: 0, available: 1 }), can_approve: false, reason: "no-product-access" }, { acting: false, showId: "", shows: [] }).blocker?.text).toBe(
      "Your membership in Acme Live doesn't include Pro. Ask an admin of Acme Live to add it, or switch organisation.",
    );
    for (const r of ["approved", "consumed", "denied"]) {
      const v = view({ request, org: org({ in_use: 0, available: 1 }), can_approve: false, reason: r }, { acting: false, showId: "", shows: [] });
      expect(v.approve, r).toBe("hidden");
      expect(v.deny, r).toBe(false);
    }
    expect(errorText("unknown-code", 404)).toMatch(/can't find that code/);
    expect(errorText("expired", 410)).toMatch(/expired/);
    expect(errorText("rate-limited", 429)).toMatch(/wait a minute/i);
    expect(errorText("sign-in-required", 401)).toMatch(/signed out/);
    expect(errorText("csrf", 403)).toMatch(/reload/i);
    expect(approvedText({ machine: { id: "m", name: "Studio PC" }, tier: "licensed" })).toMatch(/^Approved\. Studio PC/);
    expect(approvedText({ machine: { id: "m", name: "Studio PC" }, tier: "trial", reason: "no-free-seats" })).toMatch(/trial with a watermark/);
  });
});

describe("invite token through sign-in (invite-store.js, invite.js, welcome.js)", () => {
  const TOKEN = "A".repeat(16) + "b_-9".repeat(4);
  class FakeStorage {
    data = new Map<string, string>();
    getItem(k: string) {
      return this.data.get(k) ?? null;
    }
    setItem(k: string, v: string) {
      this.data.set(k, v);
    }
    removeItem(k: string) {
      this.data.delete(k);
    }
  }

  it("reads only a well-formed token from the fragment or a pasted link", () => {
    expect(tokenFromHash(`#${TOKEN}`)).toBe(TOKEN);
    expect(tokenFromHash("#short")).toBeNull();
    expect(tokenFromHash("")).toBeNull();
    expect(tokenFromLink(`https://manage.corevideo.io/invite#${TOKEN}`)).toBe(TOKEN);
    expect(tokenFromLink(`  ${TOKEN} `)).toBe(TOKEN);
    expect(tokenFromLink("https://evil.example/?x")).toBeNull();
  });

  it("keeps the token in sessionStorage across sign-in and clears it", () => {
    const s = new FakeStorage();
    expect(readPendingInvite(s)).toBeNull();
    savePendingInvite(s, TOKEN);
    expect(s.data.get(PENDING_INVITE_KEY)).toBe(TOKEN);
    expect(readPendingInvite(s)).toBe(TOKEN);
    clearPendingInvite(s);
    expect(readPendingInvite(s)).toBeNull();
    // Something else planted under the key is ignored, never used.
    s.setItem(PENDING_INVITE_KEY, "../../x?y");
    expect(readPendingInvite(s)).toBeNull();
    // Storage that throws (private mode, blocked) is survived.
    const broken = { getItem: () => { throw new Error("blocked"); }, setItem: () => { throw new Error("blocked"); }, removeItem: () => { throw new Error("blocked"); } };
    expect(readPendingInvite(broken)).toBeNull();
    expect(() => savePendingInvite(broken, TOKEN)).not.toThrow();
  });

  it("invite.js keeps the token client-side and sends it only in the R11 body", async () => {
    const js = await asset("/invite.js");
    const store = await asset("/invite-store.js");
    expect(store).toContain("sessionStorage");
    expect(js).toContain("location.hash");
    expect(js).toContain("savePendingInvite");
    expect(js).toContain("clearPendingInvite");
    // The fragment leaves the address bar once it is stored.
    expect(js).toContain("history.replaceState");
    expect(js).toContain('"/api/invites/accept"');
    expect(js).toMatch(/\{\s*token\s*\}/);
    for (const [name, src] of [["invite.js", js], ["invite-store.js", store]]) {
      expect(src, name).not.toMatch(/console\.(?:log|warn|error|info|debug)|searchParams|\?token|[?&]invite=|navigator\.sendBeacon|localStorage/);
    }
  });

  it("signed-out /invite offers sign-in that comes back to /invite (the fragment never reaches the server)", async () => {
    const page = await (await pageAs("/invite")).text();
    expect(page).toContain(`href="/auth/google/login?next=${encodeURIComponent("/invite")}"`);
    expect(page).toContain(`href="/auth/microsoft/login?next=${encodeURIComponent("/invite")}"`);
    expect(page).toContain('src="/invite.js"');
    const signedIn = await (await pageAs("/invite", person)).text();
    expect(signedIn).toMatch(/<button[^>]*id="accept"/);
  });

  it("/welcome sends a person with a stored invite back to /invite before showing the choices", async () => {
    // A classic (blocking) script in <head>, so the redirect happens before the three choices paint.
    const gate = await asset("/invite-gate.js");
    expect(gate).toContain(JSON.stringify(PENDING_INVITE_KEY));
    expect(gate).toContain("sessionStorage");
    expect(gate).toContain('location.replace("/invite")');
    expect(gate).not.toMatch(/console\.(?:log|warn|error|info|debug)|localStorage|import /);
    const newcomer = await signInActor("invitee");
    const page = await (await pageAs("/welcome", newcomer)).text();
    const head = page.slice(0, page.indexOf("<body"));
    expect(head).toMatch(/<script src="\/invite-gate\.js"><\/script>/);
    // The paste-a-link choice stores the token the same way before going to /invite.
    const js = await asset("/welcome.js");
    expect(js).toContain("tokenFromLink");
    expect(js).toContain("savePendingInvite");
    expect(js).not.toMatch(/console\.(?:log|warn|error|info|debug)|localStorage/);
  });
});
