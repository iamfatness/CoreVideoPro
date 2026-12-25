// Console pages (R3): sign-in, welcome, activate, invite, privacy, terms. The server renders each
// page; same-origin modules in public/ add the behaviour. The pure parts of that behaviour
// (activate-model.js, invite-store.js) are imported and tested here directly; the DOM wiring is
// checked statically (request shapes, storage, no HTML sinks).
import { env } from "cloudflare:test";
import { beforeAll, describe, expect, it } from "vitest";
import "../src/index";
import { matchRoute } from "../src/router";
import { ago, approvedText, endsLookup, errorText, expiry, formatCode, releaseDone, releaseWarning, view, whenSeatFree } from "../public/activate-model.js";
import { clearPendingCode, normaliseCode, PENDING_CODE_KEY, readPendingCode, savePendingCode } from "../public/activate-store.js";
import { sameOrigin } from "../src/auth/session";
import { providerButtons, validContact } from "../src/pages/layout";
import { privacyBody } from "../src/pages/legal";
import { clearPendingInvite, PENDING_INVITE_KEY, readPendingInvite, savePendingInvite, tokenFromHash, tokenFromLink } from "../public/invite-store.js";
import { addSeatsText, auditView, emailView, errorText as orgErrorText, grantState, inviteState, machineTier, overLines, releaseSeat, seatHeadline, seatView, tierTone, tokenState, UNVERIFIED } from "../public/org-model.js";
import { createSecretTracker, secretState } from "../public/secret-state.js";
import { showActions } from "../public/org-model.js";
import { addCrewBody, addCrewDone, addCrewError, connectError, crewCandidates, crosspointSettings, cycleMode, effectiveOf, gridView, ifbCrosspointSettings, ifbTalkers, linkOnce, linkState, liveConfirm, liveView, memberOrder, MODE_TEXT, PALETTE, resolveMember, talentEar, earSteps } from "../public/connect-show-model.js";
import { actionConfirm, actionRefusal, alertLabel, costText, flagLabel, healthView, hoursText, NODE_STATE, nodeActions, nodeSessions, showLabel, slotsText } from "../public/servers-model.js";
import { mg } from "./helpers";
import { acceptAs, call, createOrgAs, createShowAs, expectJson, inviteAs, joinAs, joinCodeOf, licenceGranterActor, platformAdminActor, signInActor, smallOrg, type Actor } from "./world";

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
const PAGES = ["/", "/privacy", "/terms", "/welcome", "/activate", "/invite", "/org", "/platform"];
/** Pages that need a session: signed out, they redirect to / with next. */
const SESSION_PAGES = ["/welcome", "/activate", "/org", "/platform"];
const SCRIPTS = [
  "/console.js", "/home.js", "/welcome.js", "/activate.js", "/activate-model.js", "/activate-store.js", "/signin.js", "/invite.js", "/invite-store.js", "/invite-gate.js",
  "/acting.js", "/org-switch.js", "/org.js", "/org-model.js", "/platform.js", "/secret-state.js",
  "/connect-show.js", "/connect-show-model.js", "/servers.js", "/servers-model.js",
];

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
        if (!as && SESSION_PAGES.includes(p)) {
          expect(res.status, p).toBe(303);
          continue;
        }
        // /platform is not found for a person without platform roles (tested below).
        if (p === "/platform") {
          expect(res.status, p).toBe(404);
          await res.body?.cancel();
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

  it("sign-in offers only the providers that are configured", () => {
    const both = providerButtons(null, env);
    expect(both).toContain("Continue with Google");
    expect(both).toContain("Continue with Microsoft");
    // Production before the Entra app exists: MICROSOFT_CLIENT_ID is still the placeholder.
    const googleOnly = providerButtons(null, { ...env, MICROSOFT_CLIENT_ID: "REPLACE_WITH_MICROSOFT_CLIENT_ID" });
    expect(googleOnly).toContain("Continue with Google");
    expect(googleOnly).not.toContain("microsoft");
    // Before any client secret is set: no buttons, a plain notice.
    const none = providerButtons(null, { ...env, GOOGLE_CLIENT_SECRET: "", MICROSOFT_CLIENT_SECRET: "" });
    expect(none).not.toContain("/auth/");
    expect(none).toContain("Sign-in isn't available yet");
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

  it("/welcome, /activate, /org and /platform redirect signed-out visitors to / with next", async () => {
    const cases: [string, string][] = [
      ["/welcome", "/welcome"],
      ["/activate?code=BCDF-GHJK", "/activate?code=BCDF-GHJK"],
      ["/org", "/org"],
      ["/platform", "/platform"],
    ];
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
    for (const p of ["/", "/welcome", "/activate", "/invite", "/org"]) {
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

  const opts = { acting: false, showId: "", shows: [] as { id: string; name: string; archived: boolean }[], support: "" };

  it("a free seat: Approve names the organisation, seat count shown, no trial notice", () => {
    const v = view({ request, org: org({ in_use: 1, available: 2 }), can_approve: true }, opts);
    expect(v.approve).toBe("enabled");
    expect(v.approveLabel).toBe("Approve into Acme Live");
    expect(v.trial).toBeNull();
    expect(v.seats).toBe("2 free Pro seats in Acme Live.");
    expect(v.showPicker).toBe("optional");
  });

  it("no free seat: Approve stays enabled and the page says the machine runs as a watermarked trial, and how it ends", () => {
    const v = view({ request, org: org({ in_use: 3, available: 0 }), can_approve: true }, opts);
    expect(v.approve).toBe("enabled");
    expect(v.approveLabel).toBe("Approve as trial in Acme Live");
    // Short: no free seat, so a watermarked trial, and how to free or add one. Approve stays near.
    expect(v.trial).toEqual(["No free Pro seats in Acme Live.", "This machine will run as a trial with a watermark on its outputs."]);
    // When it goes, in plain words, by kind (spec 8.1: venue renews daily, cloud hourly); in the disclosure.
    expect(v.whenFree).toMatch(/^Once a seat is free, the watermark goes when this machine next checks in, within a day\. It doesn't need to sign in again\./);
    expect(v.whenFree).not.toMatch(/renewal/);
    const cloud = view({ request: { ...request, kind: "cloud" }, org: org({ in_use: 3, available: 0 }), can_approve: true }, opts);
    expect(cloud.whenFree).toMatch(/within the hour/);
    expect(whenSeatFree("venue")).toMatch(/within a day/);
    // A member is not shown holders; they are told who can help.
    expect(v.holders).toBeNull();
    expect(v.addSeats).toEqual({ before: "An admin of Acme Live can free or add a seat.", link: null, after: "" });
  });

  it("no free seat, org admin: holders oldest first, and adding seats names SUPPORT_CONTACT only when set", () => {
    const holders = [
      { id: "m_new", name: "New PC", os: "windows", last_seen_at: "2026-12-20T11:58:00Z", lease_expires: "2026-12-30T00:00:00Z" },
      { id: "m_old", name: "Old PC", os: "windows", last_seen_at: "2026-12-17T12:00:00Z", lease_expires: "2026-12-30T00:00:00Z" },
      { id: "m_never", name: "Never PC", os: "macos", last_seen_at: null, lease_expires: "2026-12-30T00:00:00Z" },
    ];
    const lookup = { request, org: org({ in_use: 3, available: 0 }, { holders }), can_approve: true };
    const unset = view(lookup, opts);
    expect(unset.approve).toBe("enabled");
    expect((unset.holders as { id: string }[] | null)?.map((h) => h.id)).toEqual(["m_never", "m_old", "m_new"]);
    expect(unset.addSeats).toEqual({ before: "Free a seat by releasing a machine below, or ", link: { text: "contact your CoreVideo representative", href: null }, after: " to add one." });
    const set = view(lookup, { ...opts, support: "mailto:seats@example.com" });
    expect(set.addSeats?.link).toEqual({ text: "contact CoreVideo", href: "mailto:seats@example.com" });
    const now = Date.parse("2026-12-20T12:00:00Z");
    expect(ago("2026-12-20T11:58:00Z", now)).toBe("seen 2 min ago");
    expect(ago("2026-12-20T09:00:00Z", now)).toBe("seen 3 h ago");
    expect(ago("2026-12-17T12:00:00Z", now)).toBe("seen 3 days ago");
    expect(ago(null, now)).toBe("never seen");
    // Spec 8.2: releasing never stops a running show; the confirmation says so.
    expect(releaseWarning("Old PC")).toMatch(/A show running on it keeps going/);
  });

  it("show_required: the picker is mandatory; Approve stays focusable and asks for a show first", () => {
    const shows = [
      { id: "s_1", name: "Friday", archived: false },
      { id: "s_2", name: "Old", archived: true },
    ];
    const lookup = { request, org: org({ in_use: 0, available: 1 }), can_approve: true, show_required: true };
    const none = view(lookup, { ...opts, shows });
    expect(none.showPicker).toBe("required");
    expect(none.approve).toBe("enabled");
    expect(none.needsShow).toBe(true);
    expect(none.shows.map((s: { id: string }) => s.id)).toEqual(["s_1"]);
    const chosen = view(lookup, { ...opts, showId: "s_1", shows });
    expect(chosen.needsShow).toBe(false);
    // A show that is not in the list does not count.
    expect(view(lookup, { ...opts, showId: "s_2", shows }).needsShow).toBe(true);
    // No usable show at all: no Approve, and the page says why.
    const empty = view(lookup, { ...opts, shows: [shows[1]] });
    expect(empty.approve).toBe("hidden");
    expect(empty.showPicker).toBe("hidden");
    expect(empty.blocker?.text).toMatch(/no shows/i);
    expect(errorText("show-required", 403)).toBe("Choose a show first. You can only approve machines for your own shows.");
    // Optional picker: no show needed.
    expect(view({ ...lookup, show_required: undefined }, { ...opts, shows }).needsShow).toBe(false);
  });

  it("an acting platform admin cannot approve: no Approve button, a clear message, Deny still offered", () => {
    const v = view({ request, org: org({ in_use: 0, available: 1 }), can_approve: false, reason: "no-product-access" }, { ...opts, acting: true });
    expect(v.approve).toBe("hidden");
    expect(v.deny).toBe(true);
    expect(v.blocker?.text).toBe("You're acting for Acme Live as support. Support can't approve machines. You can deny this request.");
    expect(errorText("no-product-access", 403)).toMatch(/doesn't include/);
  });

  it("code expiry: minutes left, amber under two minutes, and an expired code ends the panel", () => {
    const exp = "2026-12-20T12:15:00Z";
    expect(expiry(exp, Date.parse("2026-12-20T12:06:30Z"))).toEqual({ text: "In 8 min", urgent: false, expired: false });
    expect(expiry(exp, Date.parse("2026-12-20T12:13:30Z"))).toEqual({ text: "In 1 min", urgent: true, expired: false });
    expect(expiry(exp, Date.parse("2026-12-20T12:14:30Z"))).toEqual({ text: "In under a minute", urgent: true, expired: false });
    expect(expiry(exp, Date.parse("2026-12-20T12:15:00Z")).expired).toBe(true);
    for (const code of ["expired", "not-pending", "unknown-code"]) expect(endsLookup(code), code).toBe(true);
    expect(endsLookup("network")).toBe(false);
  });

  it("an expired code closes the panel in activate.js: no Approve on a dead code", async () => {
    const js = await asset("/activate.js");
    // The ticker hides the result panel and puts the expiry message on the code field.
    expect(js).toMatch(/if \(x\.expired\) \{\s*clearPendingCode\(storage\);\s*showForm\(errorText\("expired"\)\);/);
    expect(js).toMatch(/function showForm\([^)]*\) \{[\s\S]*?result\.hidden = true;/);
    // An approve or deny that answers expired / not-pending does the same.
    expect(js).toMatch(/function failed\(r\) \{[\s\S]*?if \(endsLookup\(code\)\) \{[\s\S]*?showForm\(msg\);/);
    expect(js).toContain("setInterval(tick, 15000)");
  });

  it("reasons and errors read as plain sentences", () => {
    expect(view({ request, org: null, can_approve: false, reason: "no-org" }, opts).blocker?.href).toBe("/welcome");
    expect(view({ request, org: org({ in_use: 0, available: 1 }), can_approve: false, reason: "no-product-access" }, opts).blocker?.text).toBe(
      "Your membership in Acme Live doesn't include Pro. Ask an admin of Acme Live to add it, or switch organisation.",
    );
    for (const r of ["approved", "consumed", "denied"]) {
      const v = view({ request, org: org({ in_use: 0, available: 1 }), can_approve: false, reason: r }, opts);
      expect(v.approve, r).toBe("hidden");
      expect(v.deny, r).toBe(false);
    }
    expect(errorText("unknown-code", 404)).toMatch(/can't find that code/);
    expect(errorText("expired", 410)).toMatch(/expired/);
    expect(errorText("rate-limited", 429)).toMatch(/wait a minute/i);
    expect(errorText("sign-in-required", 401)).toMatch(/signed out/);
    expect(errorText("csrf", 403)).toMatch(/reload/i);
    expect(approvedText({ machine: { id: "m", name: "Studio PC" }, tier: "licensed" })[0]).toMatch(/^Approved\. Studio PC/);
    const trial = approvedText({ machine: { id: "m", name: "Studio PC" }, tier: "trial", reason: "no-free-seats" }, "venue").join(" ");
    expect(trial).toMatch(/trial with a watermark/);
    expect(trial).toMatch(/next checks in, within a day\. It doesn't need to sign in again\./);
    expect(approvedText({ machine: { id: "m", name: "C" }, tier: "trial" }, "cloud").join(" ")).toMatch(/within the hour/);
    expect(trial).not.toMatch(/renewal/);
  });
});

describe("pending activation code (activate-store.js, S9)", () => {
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

  it("keeps a well-formed code in sessionStorage and clears it", () => {
    const s = new FakeStorage();
    expect(normaliseCode("bcdf ghjk")).toBe("BCDF-GHJK");
    expect(normaliseCode("AEIO-UAEI")).toBeNull();
    savePendingCode(s, "bcdfghjk");
    expect(s.data.get(PENDING_CODE_KEY)).toBe("BCDF-GHJK");
    expect(readPendingCode(s)).toBe("BCDF-GHJK");
    clearPendingCode(s);
    expect(readPendingCode(s)).toBeNull();
    s.setItem(PENDING_CODE_KEY, "../x?y");
    expect(readPendingCode(s)).toBeNull();
    savePendingCode(s, "junk");
    expect(readPendingCode(s)).toBeNull();
  });

  it("the code survives sign-in and /welcome but never goes back into a URL", async () => {
    const store = await asset("/activate-store.js");
    expect(store).toContain("sessionStorage");
    const activate = await asset("/activate.js");
    // Read from the link once, stored, and the query taken out of the address bar.
    expect(activate).toContain("savePendingCode(storage, fromLink)");
    expect(activate).toContain('history.replaceState(null, "", "/activate")');
    expect(activate).toContain("readPendingCode(storage)");
    // Switching organisation reloads /activate without the code in the URL.
    expect(activate).toContain('location.assign("/activate")');
    for (const [name, src] of [
      ["activate.js", activate],
      ["activate-store.js", store],
    ]) {
      expect(src, name).not.toMatch(/\?code=|code=\$\{|localStorage|console\.(?:log|warn|error|info|debug)/);
    }
    // The sign-in page stores a code that rides in next; /welcome returns to /activate with it.
    const signin = await asset("/signin.js");
    expect(signin).toContain("savePendingCode");
    const welcome = await asset("/welcome.js");
    expect(welcome).toContain('location.assign(readPendingCode() ? "/activate" : "/")');
    const invite = await asset("/invite.js");
    expect(invite).toContain('setAttribute("href", "/activate")');
  });

  it("/ from a machine's link says a machine is waiting, and stores its code", async () => {
    const page = await (await pageAs(`/?next=${encodeURIComponent("/activate?code=bcdf-ghjk")}`)).text();
    expect(page).toContain("Sign in to approve your machine");
    expect(page).toContain("BCDF-GHJK");
    expect(page).toContain('data-code="BCDF-GHJK"');
    expect(page).toContain('src="/signin.js"');
    const plain = await (await pageAs("/")).text();
    expect(plain).toContain("Sign in to CoreVideo");
    expect(plain).not.toContain("signin.js");
  });
});

describe("SUPPORT_CONTACT", () => {
  it("accepts only a mailto: or https: URL", () => {
    expect(validContact("mailto:seats@corevideo.io")).toBe("mailto:seats@corevideo.io");
    expect(validContact(" https://corevideo.io/contact ")).toBe("https://corevideo.io/contact");
    for (const bad of ["", "   ", "javascript:alert(1)", "http://corevideo.io", "corevideo.io", "mailto:nobody", "https://x", 'https://a.io/"><script>', "data:text/html,x", "https://u:p@a.io/"]) {
      expect(validContact(bad), bad).toBeNull();
    }
    expect(validContact(undefined)).toBeNull();
  });

  it("privacy names the contact when set; unset, it claims no address; never a public issue tracker", async () => {
    const unset = privacyBody(null);
    expect(unset).toContain("To delete your account, ask the owner of your organisation or your contact at CoreVideo to request it.");
    expect(unset).not.toMatch(/mailto:|address shown/);
    const mail = privacyBody("mailto:privacy@example.com");
    expect(mail).toContain('email <a href="mailto:privacy@example.com">privacy@example.com</a>');
    const web = privacyBody("https://example.com/contact");
    expect(web).toContain('<a href="https://example.com/contact">');
    for (const p of [unset, mail, web]) expect(p).not.toMatch(/github/i);
    // The served page (SUPPORT_CONTACT unset in tests) uses the unset wording.
    const served = await (await pageAs("/privacy")).text();
    expect(served).toContain("ask the owner of your organisation or your contact at CoreVideo");
    expect(served).not.toMatch(/github/i);
    // /activate carries the validated value (empty when unset) for the trial notice.
    const activate = await (await pageAs("/activate", person)).text();
    expect(activate).toContain('data-support=""');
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

  it("invite.js offers Accept only after the preview loaded; a failed preview offers Try again", async () => {
    const js = await asset("/invite.js");
    const failure = js.slice(js.indexOf("async function preview()"), js.indexOf("const p = r.data.invite;"));
    // On a failed preview Accept stays hidden and a Try again button re-runs the preview.
    expect(failure).not.toContain('$("accept-actions").hidden = false');
    expect(failure).toContain('"Try again"');
    expect(failure).toMatch(/retry\.addEventListener\("click", \(\) => busy\(retry, preview\)\)/);
    // The only place Accept is revealed is after a successful preview.
    expect(js.match(/\$\("accept-actions"\)\.hidden = false/g)?.length).toBe(1);
    expect(js.indexOf('$("accept-actions").hidden = false')).toBeGreaterThan(js.indexOf("const p = r.data.invite;"));
    // The page starts with Accept hidden.
    const page = await (await pageAs("/invite", person)).text();
    expect(page).toMatch(/<div class="actions" id="accept-actions" hidden>/);
  });

  it("a stored invite whose preview cannot load never traps the tab out of /welcome (M2)", async () => {
    const js = await asset("/invite.js");
    const failure = js.slice(js.indexOf("async function preview()"), js.indexOf("const p = r.data.invite;"));
    expect(failure).toContain('"Continue without the invite"');
    // The way out drops the stored token (so /invite-gate.js stops redirecting) and goes to /welcome.
    expect(failure).toMatch(/skip\.addEventListener\("click", \(\) => \{\s*clearPendingInvite\(storage\);\s*location\.assign\("\/welcome"\);/);
    // The gate redirects only while a well-formed token is stored, so a cleared token frees /welcome.
    const gate = await asset("/invite-gate.js");
    expect(gate).toMatch(/if \(t && \/\^\[A-Za-z0-9_-\]\{32\}\$\/\.test\(t\)\) location\.replace\("\/invite"\)/);
    const store = new Map<string, string>();
    const fake = { getItem: (k: string) => store.get(k) ?? null, setItem: (k: string, v: string) => void store.set(k, v), removeItem: (k: string) => void store.delete(k) };
    savePendingInvite(fake, "A".repeat(32));
    clearPendingInvite(fake);
    expect(readPendingInvite(fake)).toBeNull();
  });

  it("/invite tags an unverified signed-in email (M1)", async () => {
    const unverified = await signInActor("invite-unverified", "microsoft");
    const page = await (await pageAs("/invite", unverified)).text();
    const line = page.slice(page.indexOf('class="as"'), page.indexOf("Accepting adds this account"));
    expect(line).toContain("not verified");
    const verified = await (await pageAs("/invite", person)).text();
    expect(verified.slice(verified.indexOf('class="as"'), verified.indexOf("Accepting adds this account"))).not.toContain("not verified");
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

describe("R51 invite preview", () => {
  it("names the organisation, role and inviter before Accept, never the token; follows R11's validity", async () => {
    const org = await smallOrg("preview");
    const { token } = await inviteAs(org.owner, { org_role: "member", crew_role: "a1", products: ["pro"] });
    const guest = await signInActor("guest");
    const res = await call(guest, "POST", "/api/invites/preview", { token });
    const text = await res.text();
    expect(res.status).toBe(200);
    expect(text).not.toContain(token);
    const { invite } = JSON.parse(text) as { invite: Record<string, unknown> };
    expect(invite).toMatchObject({ org_name: org.name, new_org: false, org_role: "member", crew_role: "a1", products: ["pro"], shows: null, invited_by: "preview-owner", accepted: false, already_member: false });
    // The creator cannot preview (nor accept) their own invite; a member sees already_member.
    expect((await call(org.owner, "POST", "/api/invites/preview", { token })).status).toBe(404);
    expect(await expectJson(await call(org.member, "POST", "/api/invites/preview", { token }), 200)).toMatchObject({ invite: { already_member: true } });
    // After accepting, the same person sees accepted; anyone else gets 404.
    await acceptAs(guest, token);
    expect(await expectJson(await call(guest, "POST", "/api/invites/preview", { token }), 200)).toMatchObject({ invite: { accepted: true } });
    expect((await call(await signInActor("late"), "POST", "/api/invites/preview", { token })).status).toBe(404);
    for (const body of [{ token: "x".repeat(32) }, { token: 1 }, {}]) expect((await call(guest, "POST", "/api/invites/preview", body)).status).toBe(404);
  });
});

describe("R51 and R11 share one rule (parity)", () => {
  type Case = { name: string; setup: () => Promise<{ token: string; caller: Actor }>; expect: 200 | 409 | 404 };

  async function inviteIn(org: Awaited<ReturnType<typeof smallOrg>>, by: Actor, input: Record<string, unknown> = {}): Promise<{ id: string; token: string }> {
    return inviteAs(by, { org_role: "member", products: ["pro"], ...input } as Parameters<typeof inviteAs>[1]);
  }

  it("R51 answers 200 exactly when R11 answers 200 or 409, and already_member exactly when R11 answers 409", async () => {
    const org = await smallOrg("parity");
    const support = await signInActor("parity-support");
    await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'platform_admin')").bind(support.person_id).run();
    const granter = await signInActor("parity-granter");
    await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'licence_granter')").bind(granter.person_id).run();
    const suspendedOrg = await smallOrg("parity-susp");
    const suspendedOrg2 = await smallOrg("parity-susp2");
    const fresh = (l: string) => signInActor(`parity-${l}`);
    const cases: Case[] = [
      { name: "open", expect: 200, setup: async () => ({ token: (await inviteIn(org, org.owner)).token, caller: await fresh("open") }) },
      {
        name: "used by me",
        expect: 200,
        setup: async () => {
          const caller = await fresh("used-me");
          const { token } = await inviteIn(org, org.owner);
          await acceptAs(caller, token);
          return { token, caller };
        },
      },
      {
        name: "used by another",
        expect: 404,
        setup: async () => {
          const { token } = await inviteIn(org, org.owner);
          await acceptAs(await fresh("used-other-first"), token);
          return { token, caller: await fresh("used-other") };
        },
      },
      {
        name: "revoked",
        expect: 404,
        setup: async () => {
          const { id, token } = await inviteIn(org, org.owner);
          expect((await call(org.owner, "POST", `/api/org/invites/${id}/revoke`)).status).toBe(200);
          return { token, caller: await fresh("revoked") };
        },
      },
      {
        name: "expired",
        expect: 404,
        setup: async () => {
          const { id, token } = await inviteIn(org, org.owner);
          await env.DB.prepare("UPDATE invites SET expires_at = ? WHERE id = ?").bind(Date.now() - 1000, id).run();
          return { token, caller: await fresh("expired") };
        },
      },
      { name: "created by me", expect: 404, setup: async () => ({ token: (await inviteIn(org, org.admin)).token, caller: org.admin }) },
      {
        name: "org suspended",
        expect: 404,
        setup: async () => {
          const { token } = await inviteIn(suspendedOrg, suspendedOrg.owner);
          expect((await call(support, "POST", `/api/platform/orgs/${suspendedOrg.org_id}/status`, { status: "suspended" })).status).toBe(200);
          return { token, caller: await fresh("suspended") };
        },
      },
      {
        name: "used by me, then org suspended (R11 retry no longer answers 200)",
        expect: 404,
        setup: async () => {
          const caller = await fresh("used-then-suspended");
          const { token } = await inviteIn(suspendedOrg2, suspendedOrg2.owner);
          await acceptAs(caller, token);
          expect((await call(support, "POST", `/api/platform/orgs/${suspendedOrg2.org_id}/status`, { status: "suspended" })).status).toBe(200);
          return { token, caller };
        },
      },
      {
        name: "owner invite whose creator is no longer an active owner",
        expect: 404,
        setup: async () => {
          const o = await smallOrg("parity-demoted");
          const { token } = await inviteIn(o, o.owner, { org_role: "owner" });
          // Straight into D1, so the invite is not revoked by R16's cascade: the claim rule itself must refuse it.
          await env.DB.prepare("UPDATE memberships SET org_role = 'admin' WHERE org_id = ? AND person_id = ?").bind(o.org_id, o.owner.person_id).run();
          return { token, caller: await fresh("demoted") };
        },
      },
      {
        name: "member invite whose creator was removed",
        expect: 200,
        setup: async () => {
          const o = await smallOrg("parity-removed");
          const { token } = await inviteIn(o, o.admin);
          await env.DB.prepare("DELETE FROM memberships WHERE org_id = ? AND person_id = ?").bind(o.org_id, o.admin.person_id).run();
          return { token, caller: await fresh("removed") };
        },
      },
      { name: "already a member", expect: 409, setup: async () => ({ token: (await inviteIn(org, org.owner)).token, caller: org.member }) },
      {
        // 404, not 409: an invite to a suspended org is valid for nobody, and 409 would confirm a
        // membership in an org the caller can no longer open.
        name: "already a member, org suspended",
        expect: 404,
        setup: async () => {
          const o = await smallOrg("parity-member-susp");
          const { token } = await inviteIn(o, o.owner);
          expect((await call(support, "POST", `/api/platform/orgs/${o.org_id}/status`, { status: "suspended" })).status).toBe(200);
          return { token, caller: o.member };
        },
      },
      {
        name: "already a member, owner invite from a demoted creator",
        expect: 404,
        setup: async () => {
          const o = await smallOrg("parity-member-demoted");
          const { token } = await inviteIn(o, o.owner, { org_role: "owner" });
          await env.DB.prepare("UPDATE memberships SET org_role = 'admin' WHERE org_id = ? AND person_id = ?").bind(o.org_id, o.owner.person_id).run();
          return { token, caller: o.member };
        },
      },
      {
        // M3: the link did its one job; an admin removed the person since. Neither route says "joined".
        name: "used by me, then removed from the org",
        expect: 404,
        setup: async () => {
          const o = await smallOrg("parity-used-removed");
          const caller = await fresh("used-removed");
          const { token } = await inviteIn(o, o.owner);
          await acceptAs(caller, token);
          expect((await call(o.owner, "POST", `/api/org/people/${caller.person_id}/remove`)).status).toBe(200);
          return { token, caller };
        },
      },
      {
        name: "used by me, then suspended in the org",
        expect: 404,
        setup: async () => {
          const o = await smallOrg("parity-used-suspended");
          const caller = await fresh("used-suspended");
          const { token } = await inviteIn(o, o.owner);
          await acceptAs(caller, token);
          expect((await call(o.owner, "POST", `/api/org/people/${caller.person_id}`, { status: "suspended" })).status).toBe(200);
          return { token, caller };
        },
      },
      {
        name: "new-organisation invite from a grant",
        expect: 200,
        setup: async () => {
          const body = await expectJson<{ invite_url: string }>(
            await call(granter, "POST", "/api/platform/grants", { email: "parity-new@example.com", new_org_name: "Parity New Org", product: "pro", quantity: 2, note: "parity" }),
            201,
          );
          return { token: body.invite_url.split("#")[1], caller: await fresh("new-org") };
        },
      },
    ];
    for (const c of cases) {
      const { token, caller } = await c.setup();
      const preview = await call(caller, "POST", "/api/invites/preview", { token });
      const previewBody = (await preview.json()) as { invite?: { already_member: boolean; accepted: boolean } };
      const accept = await call(caller, "POST", "/api/invites/accept", { token });
      await accept.body?.cancel();
      expect(accept.status, `${c.name}: R11`).toBe(c.expect);
      expect(preview.status === 200, `${c.name}: R51 200 <=> R11 200|409`).toBe(accept.status === 200 || accept.status === 409);
      if (preview.status === 200) expect(previewBody.invite?.already_member, `${c.name}: already_member <=> 409`).toBe(accept.status === 409);
      else expect(preview.status, c.name).toBe(404);
    }
  }, 20_000); // about 40 sign-ins and orgs: over 5 s on a loaded runner (flaked before Connect too)

  it("an allow-list of 150 shows previews (json_each, not 150 binds)", async () => {
    const org = await smallOrg("many-shows");
    const ids: string[] = [];
    const stmts = [];
    for (let i = 0; i < 150; i++) {
      const rand = crypto.randomUUID().replace(/-/g, "");
      const id = `s_${rand.slice(0, 16)}`;
      ids.push(id);
      stmts.push(env.DB.prepare("INSERT INTO shows (id, org_id, name, slug, archived, created_at) VALUES (?, ?, ?, ?, 0, ?)").bind(id, org.org_id, `Show ${i}`, `many-${rand.slice(0, 20)}`, Date.now()));
    }
    await env.DB.batch(stmts);
    const { token } = await inviteAs(org.owner, { org_role: "member", products: ["pro"], shows: ids });
    const body = await expectJson<{ invite: { shows: string[] } }>(await call(await signInActor("many-guest"), "POST", "/api/invites/preview", { token }), 200);
    expect(body.invite.shows).toHaveLength(150);
  });

  it("an invite made by support acting for the org names CoreVideo support, never the staff member", async () => {
    const org = await smallOrg("acting-invite");
    const support = await signInActor("Staff Person Name");
    await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'platform_admin')").bind(support.person_id).run();
    expect((await call(support, "POST", "/api/platform/act-as", { org_id: org.org_id })).status).toBe(200);
    const { token } = await inviteAs(support, { org_role: "member", products: ["pro"] });
    const res = await call(await signInActor("acting-guest"), "POST", "/api/invites/preview", { token });
    const text = await res.text();
    expect(res.status).toBe(200);
    expect((JSON.parse(text) as { invite: { invited_by: string } }).invite.invited_by).toBe("CoreVideo support");
    expect(text).not.toContain("Staff Person Name");
    // A member's own invite still names them.
    const own = await inviteAs(org.owner, { org_role: "member", products: ["pro"] });
    expect(await expectJson(await call(await signInActor("acting-guest2"), "POST", "/api/invites/preview", { token: own.token }), 200)).toMatchObject({ invite: { invited_by: "acting-invite-owner" } });
  });
});

// ---- Task 12: the organisation console (/org) and the platform console (/platform) ----

const ADMIN_SECTIONS = ["people", "requests", "invites", "machines", "tokens", "audit"];
const ALL_ORG_SECTIONS = ["overview", "people", "requests", "invites", "shows", "machines", "tokens", "audit"];
const amp = (s: string) => s.replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c] as string);

function sectionIds(page: string): string[] {
  return [...page.matchAll(/<section class="sec"[^>]*\bid="([a-z-]+)"/g)].map((m) => m[1]);
}

function headerOf(page: string): string {
  return page.slice(page.indexOf('<header class="top'), page.indexOf("</header>"));
}

describe("/org (organisation console)", () => {
  it("/org hides admin sections from members", async () => {
    const org = await smallOrg("console");
    const member = await (await pageAs("/org", org.member)).text();
    expect(sectionIds(member)).toEqual(["overview", "shows"]);
    for (const id of ADMIN_SECTIONS) {
      expect(member, id).not.toContain(`href="#${id}"`);
      expect(member, id).not.toContain(`id="${id}"`);
    }
    expect(member).toContain('data-role="member"');
    for (const actor of [org.admin, org.owner]) {
      const page = await (await pageAs("/org", actor)).text();
      expect(sectionIds(page)).toEqual(ALL_ORG_SECTIONS);
      expect(page).toContain('src="/org.js"');
      expect(page).toContain(`<meta name="csrf-token" content="${actor.csrf}">`);
    }
    // The organisation switcher sits in the header.
    const header = headerOf(member);
    expect(header).toMatch(/<form[^>]*id="org-switch"/);
    expect(header).toContain(amp(org.name));
  });

  it("a person with no organisation is sent to /welcome; one with organisations but none open is asked to choose", async () => {
    const newcomer = await signInActor("org-newcomer");
    const res = await pageAs("/org", newcomer);
    expect(res.status).toBe(303);
    expect(res.headers.get("location")).toBe("/welcome");
    const org = await smallOrg("org-stop");
    const support = await platformAdminActor("org-stop-support");
    await createOrgAs(support, "Support Own Org");
    expect((await call(support, "POST", "/api/platform/act-as", { org_id: org.org_id })).status).toBe(200);
    expect((await call(support, "POST", "/api/platform/act-as/stop", {})).status).toBe(200);
    const page = await (await pageAs("/org", support)).text();
    expect(sectionIds(page)).toEqual([]);
    expect(page).toMatch(/Choose an organisation/);
  });

  it("acting banner renders on /org while acting, with Stop, on every console page", async () => {
    const org = await smallOrg("banner");
    const support = await platformAdminActor("banner-support");
    expect((await call(support, "POST", "/api/platform/act-as", { org_id: org.org_id })).status).toBe(200);
    const joinCode = await joinCodeOf(org.owner);
    for (const p of ["/org", "/", "/activate", "/welcome", "/invite", "/platform", "/privacy", "/terms"]) {
      const page = await (await pageAs(p, support)).text();
      expect(page, p).toMatch(/<div class="acting-bar"[^>]*>/);
      expect(page, p).toContain(`Acting as <strong>${amp(org.name)}</strong>`);
      expect(page, p).toMatch(/<form id="stop-acting"[\s\S]*?Stop acting<\/button>/);
      expect(page, p).toContain('src="/acting.js"');
      expect(page, p).not.toContain(joinCode);
    }
    // An acting admin counts as an admin for the admin sections...
    const page = await (await pageAs("/org", support)).text();
    expect(sectionIds(page)).toEqual(ALL_ORG_SECTIONS);
    expect(page).toContain('data-acting="1"');
    // ...but cannot make an enrolment token: a clear message, never a broken button.
    expect(page).not.toMatch(/id="token-form"/);
    expect(page).toContain(amp(`Support can't create enrolment tokens. An admin or owner of ${org.name} can make one.`));
    // The join code is hidden while acting, and the page says so.
    expect(page).toContain("Join codes are hidden while you act as support.");
    // No banner for a person who is not acting.
    const own = await (await pageAs("/org", org.owner)).text();
    expect(own).not.toContain("acting-bar");
    expect(own).toMatch(/id="token-form"/);
    expect(await asset("/acting.js")).toContain('"/api/platform/act-as/stop"');
  });

  it("unverified emails are tagged in the header, People and Join requests", async () => {
    const ms = await signInActor("ms-person", "microsoft");
    await createOrgAs(ms, "Microsoft Org");
    const page = await (await pageAs("/org", ms)).text();
    expect(headerOf(page)).toContain(`<span class="tag tag-unverified">${UNVERIFIED}</span>`);
    const google = await (await pageAs("/org", person)).text();
    expect(headerOf(google)).not.toContain("tag-unverified");
    // People and Join requests render every email through one helper that tags an unverified one.
    const js = await asset("/org.js");
    expect(js).toMatch(/function emailNode\(email, verified\)/);
    expect(js).toMatch(/emailNode\(p\.email, p\.email_verified\)/);
    expect(js).toMatch(/emailNode\(r\.person\.email, r\.person\.email_verified\)/);
    expect(emailView("a@b.example", false)).toEqual({ text: "a@b.example", unverified: true });
    expect(emailView("a@b.example", true)).toEqual({ text: "a@b.example", unverified: false });
    expect(emailView(null, false)).toEqual({ text: "No email", unverified: false });
    expect(UNVERIFIED).toBe("not verified");
  });

  it("secrets are shown once: invite links and enrolment tokens are never stored, re-fetched or put in a URL", async () => {
    for (const s of ["/org.js", "/platform.js", "/org-model.js", "/acting.js", "/secret-state.js", "/console.js"]) {
      const js = await asset(s);
      expect(js, s).not.toMatch(/localStorage|sessionStorage|indexedDB|document\.cookie|console\.(?:log|warn|error|info|debug)|\?token|[?&]invite=|navigator\.sendBeacon|pushState|replaceState/);
    }
    const org = await asset("/org.js");
    const shared = await asset("/console.js");
    // One helper shows a secret: Copy, then Done removes it from the page and clears the field.
    expect(shared).toMatch(/export function showSecret\(/);
    expect(shared).toMatch(/const close = \(\) => \{[\s\S]*?field\.value = "";[\s\S]*?box\.remove\(\);/);
    expect(org).toMatch(/showSecret\([\s\S]{0,600}?value: r\.data\.url,/);
    expect(org).toMatch(/showSecret\([\s\S]{0,600}?value: r\.data\.token,/);
    const platform = await asset("/platform.js");
    expect(platform).toMatch(/showSecret\([\s\S]{0,600}?value: r\.data\.invite_url,/);
  });

  it("machines show their tier plainly: licensed, or a watermarked trial", () => {
    const base = { id: "m_x", name: "Studio PC", product: "pro", os: "windows", kind: "venue", status: "active", show_id: null, signed_in_by: "p_x", last_seen_at: null };
    const licensed = machineTier({ ...base, lease: { expires: "2026-12-30T00:00:00Z", renew_after: "2026-12-21T00:00:00Z" } });
    expect(licensed.tier).toBe("licensed");
    expect(licensed.label).toBe("Licensed");
    const trial = machineTier({ ...base, lease: null });
    expect(trial.tier).toBe("trial");
    expect(trial.label).toBe("Trial");
    expect(trial.detail).toMatch(/watermark/);
    expect(machineTier({ ...base, status: "released", lease: null }).tier).toBe("none");
    expect(machineTier({ ...base, status: "pending", lease: null }).label).toBe("Signing in");
    expect(machineTier({ ...base, product: "volt-server", lease: { expires: "2026-12-30T00:00:00Z", renew_after: "2026-12-21T00:00:00Z" } }).tier).toBe("licensed");
  });

  it("seats: purchased, granted, in use and available; over the count, nobody is kicked", () => {
    const v = seatView({ pro: { purchased: 0, granted: 2, in_use: 3, available: 0 }, edge: { purchased: 0, granted: 1, in_use: 0, available: 1 }, volt: { on: true } });
    expect(v.rows.map((r: { product: string }) => r.product)).toEqual(["pro", "edge"]);
    expect(v.rows[0]).toMatchObject({ name: "Pro", purchased: 0, granted: 2, in_use: 3, available: 0, seats: 2, over: true });
    expect(v.rows[1].over).toBe(false);
    expect(v.volt).toBe(true);
    const lines = overLines(v.rows[0], "Acme Live").join(" ");
    expect(lines).toMatch(/3 Pro machines hold seats, but Acme Live has 2: over by 1\./);
    expect(lines).toMatch(/Nobody is kicked/);
    expect(lines).toMatch(/keep running until their lease ends/);
    expect(lines).toMatch(/watermark/);
    // Add seats: SUPPORT_CONTACT is linked only when set (Task 11's wording).
    expect(addSeatsText("", true)).toEqual({ before: "To add seats, ", link: { text: "contact your CoreVideo representative", href: null }, after: "." });
    expect(addSeatsText("mailto:seats@example.com", true).link).toEqual({ text: "contact CoreVideo", href: "mailto:seats@example.com" });
    expect(addSeatsText("", false)).toEqual({ before: "An admin of your organisation can free or add a seat.", link: null, after: "" });
  });

  it("states and errors read as plain words", () => {
    const now = Date.parse("2026-12-20T12:00:00Z");
    expect(inviteState({ used_at: null, revoked_at: null, expires_at: "2026-12-30T00:00:00Z" }, now)).toBe("open");
    expect(inviteState({ used_at: "2026-12-19T00:00:00Z", revoked_at: null, expires_at: "2026-12-30T00:00:00Z" }, now)).toBe("used");
    expect(inviteState({ used_at: null, revoked_at: "2026-12-19T00:00:00Z", expires_at: "2026-12-30T00:00:00Z" }, now)).toBe("revoked");
    expect(inviteState({ used_at: null, revoked_at: null, expires_at: "2026-12-19T00:00:00Z" }, now)).toBe("expired");
    expect(tokenState({ revoked_at: null, expires_at: "2026-12-30T00:00:00Z", uses: 1, max_uses: 1 }, now)).toBe("used-up");
    expect(tokenState({ revoked_at: null, expires_at: "2026-12-30T00:00:00Z", uses: 0, max_uses: 1 }, now)).toBe("active");
    expect(grantState({ starts_at: "2026-12-19T00:00:00Z", ends_at: null, active: true, pending: null }, now)).toBe("active");
    expect(grantState({ starts_at: "2026-12-19T00:00:00Z", ends_at: null, active: false, pending: { email: "x@y.example", new_org_name: "New" } }, now)).toBe("pending");
    expect(grantState({ starts_at: "2026-12-29T00:00:00Z", ends_at: null, active: false, pending: null }, now)).toBe("scheduled");
    expect(grantState({ starts_at: "2026-12-01T00:00:00Z", ends_at: "2026-12-10T00:00:00Z", active: false, pending: null }, now)).toBe("ended");
    expect(auditView({ id: 1, at: "2026-12-20T00:00:00Z", actor_kind: "platform", actor: { id: "p_x", label: "s@corevideo.io" }, action: "machine.revoke", target: "m_x", outcome: "ok" }).actor).toBe(
      "CoreVideo support (s@corevideo.io)",
    );
    expect(orgErrorText("acting-not-allowed", 403)).toBe("Support can't create enrolment tokens. An admin or owner of this organisation can make one.");
    expect(orgErrorText("last-owner", 409)).toMatch(/last owner/);
    expect(orgErrorText("owner-only", 403)).toMatch(/owner/);
    expect(orgErrorText("slug-taken", 409)).toMatch(/taken/);
    expect(orgErrorText("invite-open", 409)).toBe("Invite open");
  });

  it("Release uses Task 11's wording and R29; ending a grant says it never touches machines", async () => {
    const org = await asset("/org.js");
    expect(org).toContain("releaseWarning");
    expect(org).toMatch(/\/api\/org\/machines\/\$\{encodeURIComponent\([^)]*\)\}\/release/);
    const platform = await asset("/platform.js");
    expect(platform).toMatch(/\/api\/platform\/grants\/\$\{encodeURIComponent\([^)]*\)\}\/end/);
    expect(platform).toMatch(/never touches machines/);
    // A new-organisation grant's invite has no revoke button (it cannot be revoked).
    expect(platform).not.toMatch(/invites\/[^"`]*revoke/);
  });
});

describe("/platform (platform console)", () => {
  it("/platform is 404 for people without platform roles", async () => {
    const org = await smallOrg("platform-404");
    for (const actor of [org.owner, org.admin, org.member, person]) {
      const res = await pageAs("/platform", actor);
      expect(res.status).toBe(404);
      const page = await res.text();
      expect(page).not.toMatch(/grant-form|platform\.js/);
    }
    const support = await platformAdminActor("platform-page-admin");
    const ok = await pageAs("/platform", support);
    expect(ok.status).toBe(200);
    const page = await ok.text();
    expect(page).toContain('src="/platform.js"');
    expect(sectionIds(page)).toEqual(["orgs", "grants"]);
  });

  it("grant form only renders for licence_granter", async () => {
    const support = await platformAdminActor("grant-form-admin");
    const supportPage = await (await pageAs("/platform", support)).text();
    expect(supportPage).not.toMatch(/id="grant-form"/);
    expect(supportPage).toContain('data-granter="0"');
    const granter = await licenceGranterActor("grant-form-granter");
    const granterPage = await (await pageAs("/platform", granter)).text();
    expect(granterPage).toMatch(/<form[^>]*id="grant-form"/);
    expect(granterPage).toContain('data-granter="1"');
    // A granter without platform_admin cannot list organisations (R44): no Organisations section.
    expect(sectionIds(granterPage)).toEqual(["grants"]);
    // Both roles: both sections and the form.
    await env.DB.prepare("INSERT INTO platform_roles (person_id, role) VALUES (?, 'licence_granter')").bind(support.person_id).run();
    const both = await (await pageAs("/platform", support)).text();
    expect(sectionIds(both)).toEqual(["orgs", "grants"]);
    expect(both).toMatch(/id="grant-form"/);
    // Volt is fixed at quantity 1.
    const js = await asset("/platform.js");
    expect(js).toMatch(/product\.value === "volt"[\s\S]{0,200}quantity/);
  });
});

describe("Task 12 design fix round", () => {
  it("MF1: a secret not yet copied asks before it is dismissed; Copy or selecting it counts as copied", async () => {
    const shared = await asset("/console.js");
    const fn = shared.slice(shared.indexOf("export function showSecret("));
    // The title is the label with a "Shown once" status (labels only), and the panel is not a success notice.
    expect(fn).toContain('el("span", { text: label }), el("span", { class: "pill pill-warn", text: SHOWN_ONCE })');
    expect(shared).toContain('export const SHOWN_ONCE = "Shown once";');
    expect(fn).not.toMatch(/You won't see it again/);
    expect(fn).not.toMatch(/notice\("ok"/);
    // Done closes only once copied; otherwise it asks, with focus on "Back to the ...".
    expect(fn).toMatch(/done\.addEventListener\("click", \(\) => \{\s*if \(state\.done\(\) === "close"\) return close\(\);/);
    expect(fn).toContain("`Not copied. This ${noun} can't be shown again.`");
    expect(fn).toMatch(/backBtn\.focus\(\);/);
    expect(fn).toMatch(/escapeCancels\(q, back\)/);
    // The copied signal: a successful clipboard write, a copy event, or selecting the whole value.
    expect(fn).toMatch(/await navigator\.clipboard\.writeText\(field\.value\);\s*ok = true;/);
    expect(fn).toMatch(/if \(ok && state\.copySucceeded\(\)\)/);
    expect(fn).toMatch(/field\.addEventListener\("copy"/);
    expect(fn).toMatch(/field\.addEventListener\("select"/);
    // Leaving the page with a secret on screen asks the browser to confirm.
    expect(shared).toMatch(/addEventListener\("beforeunload"/);
    // The value wraps (a textarea), so it can be read on a phone.
    expect(fn).toMatch(/el\("textarea"/);
    // The grant owner link says it can't be revoked and what ending the grant leaves.
    const platform = await asset("/platform.js");
    expect(platform).toContain("It can't be revoked. Ending the grant leaves the link working: it would create the organisation with no seats.");
  });

  it("SF4: destructive confirms focus Cancel and Escape cancels, on both consoles and /activate", async () => {
    const shared = await asset("/console.js");
    const fn = shared.slice(shared.indexOf("export function confirmIn("), shared.indexOf("let confirmSeq"));
    expect(fn).toMatch(/if \(danger\) no\.focus\(\);\s*else yes\.focus\(\);/);
    expect(fn).toMatch(/escapeCancels\(box, \(\) => close\(true\)\)/);
    expect(fn).toMatch(/back\.setAttribute\("aria-expanded", "true"\)/);
    for (const s of ["/org.js", "/platform.js"]) {
      const js = await asset(s);
      expect(js, s).toMatch(/const confirmIn = \(panel, o\) => sharedConfirm\(panel, \{ errorText, \.\.\.o \}\);/);
      expect(js, s).not.toMatch(/function confirmIn\(/);
      // Row triggers are quiet; the red button is only the one inside the confirm.
      expect(js, s).not.toContain("btn-danger");
    }
    // Every edit panel cancels on Escape.
    const org = await asset("/org.js");
    expect(org.match(/row\.panel\.replaceChildren\(form\);\s*escapeCancels\(form, \(\) => cancel\.click\(\)\);/g)?.length).toBe(4);
    // /activate's release confirm (Task 11) does the same.
    const activate = await asset("/activate.js");
    const rel = activate.slice(activate.indexOf("function confirmRelease("), activate.indexOf("function renderSeatHelp("));
    // \r? : a Windows checkout (core.autocrlf) serves the asset with CRLF line endings.
    expect(rel).toMatch(/\r?\n  no\.focus\(\);\r?\n/);
    expect(rel).not.toMatch(/\r?\n  yes\.focus\(\);\r?\n/);
    expect(rel).toMatch(/ev\.key !== "Escape"/);
  });

  it("SF5: release copy follows the tier: only a licensed Pro or Edge machine frees a seat", () => {
    const base = { id: "m_x", name: "Old Edit Bay", product: "pro", os: "windows", kind: "venue", status: "active", show_id: null, signed_in_by: "p_x", last_seen_at: null };
    const lease = { expires: "2026-12-30T00:00:00Z", renew_after: "2026-12-21T00:00:00Z" };
    expect(releaseSeat({ ...base, lease })).toBe("Pro");
    expect(releaseSeat({ ...base, product: "edge", lease })).toBe("Edge");
    expect(releaseSeat({ ...base, lease: null })).toBe("");
    expect(releaseSeat({ ...base, product: "volt-server", lease })).toBe("");
    expect(releaseWarning("Old Edit Bay", "Pro")).toBe(
      "Release Old Edit Bay? It signs out now and its Pro seat comes free. A show running on it keeps going; it has to sign in again before its next launch.",
    );
    expect(releaseWarning("Field Laptop", "")).toBe("Release Field Laptop? It signs out now. A show running on it keeps going; it has to sign in again before its next launch.");
    expect(releaseDone("Old Edit Bay", "Pro")).toBe("Released Old Edit Bay. 1 Pro seat is free.");
    expect(releaseDone("Field Laptop", "")).toBe("Released Field Laptop.");
  });

  it("SF7, SF12, SF14: seat totals, full versus over, and who is told what", () => {
    const row = (in_use: number, seats: number) => ({ product: "pro", name: "Pro", purchased: 0, granted: seats, in_use, available: Math.max(0, seats - in_use), seats, over: in_use > seats });
    expect(seatHeadline(row(3, 2))).toEqual({ text: "3 of 2 seats in use", state: "over", pill: "Over by 1" });
    expect(seatHeadline(row(2, 2))).toEqual({ text: "2 of 2 seats in use", state: "full", pill: "Full" });
    expect(seatHeadline(row(1, 3))).toEqual({ text: "1 of 3 seats in use", state: "free", pill: "2 free" });
    expect(seatHeadline(row(0, 0)).state).toBe("none");
    expect(overLines(row(3, 2), "Acme").at(-1)).toMatch(/watermark/);
    expect(overLines(row(3, 2), "Acme", "member").at(-1)).toBe("An admin can release machines that aren't in use.");
    // Acting support is CoreVideo: never told to contact a representative.
    for (const granter of [true, false]) {
      expect(JSON.stringify(addSeatsText("", true, true, granter))).not.toMatch(/representative|contact/i);
    }
    expect(addSeatsText("", true, true, true).link).toEqual({ text: "Platform console", href: "/platform#grants" });
  });

  it("SF10, SF11: pulsing only for in-progress states; audit tags an unverified actor", () => {
    const t = (tier: string, label: string) => tierTone({ tier, label, detail: "" });
    expect(t("trial", "Trial")).toBe("warn");
    expect(t("licensed", "Licensed")).toBe("live");
    expect(t("none", "Signing in")).toBe("wait");
    expect(t("none", "Released")).toBe("off");
    const v = auditView({ id: 1, at: "2026-12-20T00:00:00Z", actor_kind: "person", actor: { id: "p_x", label: "sam@x.example (unverified)" }, action: "invite.create", target: null, outcome: "ok" });
    expect(v).toMatchObject({ actor: "sam@x.example", label: "sam@x.example", unverified: true });
  });

  it("SF1, SF3: R44 counts live machines; suspend and act-as confirm first and say what they do", async () => {
    const org = await smallOrg("suspend-count");
    const now = Date.now();
    const statuses = ["active", "pending", "released"];
    for (let i = 0; i < statuses.length; i++) {
      await env.DB.prepare(
        "INSERT INTO machines (id, org_id, product, name, os, kind, jkt, public_jwk, signed_in_by, status, created_at) VALUES (?, ?, 'pro', ?, 'windows', 'venue', ?, '{}', ?, ?, ?)",
      )
        .bind(`m_cnt${i}${org.org_id.slice(2, 14)}`, org.org_id, `PC ${i}`, `jkt-count-${i}-${org.org_id}`, org.owner.person_id, statuses[i], now)
        .run();
    }
    const support = await platformAdminActor("suspend-count-support");
    const body = await expectJson<{ orgs: { id: string; machines: number; members: number }[] }>(await call(support, "GET", "/api/platform/orgs"), 200);
    expect(body.orgs.find((o) => o.id === org.org_id)).toMatchObject({ members: 3, machines: 2 });
    const js = await asset("/platform.js");
    const suspend = js.slice(js.indexOf("function suspendText("));
    expect(suspend).toMatch(/o\.members/);
    expect(suspend).toMatch(/o\.machines/);
    expect(suspend).toContain("A show already running on one keeps going; each must sign in again before its next launch");
    // Act as: a confirm, not a one-click redirect, that says the org's admins will see it.
    expect(js).toContain("`${o.name}'s admins see this in their audit log.`");
    expect(js).toMatch(/run: \(\) => api\("\/api\/platform\/act-as", \{ org_id: o\.id \}\),\s*done: \(\) => location\.assign\("\/org"\)/);
  });

  it("SF2, SF13: no org switcher while acting; the grant form summarises before it commits", async () => {
    const org = await smallOrg("no-switch");
    const support = await platformAdminActor("no-switch-support");
    await createOrgAs(support, "No Switch Own");
    expect((await call(support, "POST", "/api/platform/act-as", { org_id: org.org_id })).status).toBe(200);
    const page = await (await pageAs("/org", support)).text();
    expect(headerOf(page)).not.toContain('id="org-switch"');
    expect(page).toContain('<span class="acting-short">(support)</span>');
    const granter = await licenceGranterActor("summary-granter");
    const gp = await (await pageAs("/platform", granter)).text();
    expect(gp).toMatch(/<p class="grant-summary" id="grant-summary" aria-live="polite"><\/p>/);
    expect(gp).toContain("It's checked when you grant.");
    const js = await asset("/platform.js");
    expect(js).toContain('"Turn Volt on"');
    expect(js).toContain("(the id is checked when you grant)");
    expect(js).toContain("You'll get a one-time owner link");
  });
});

describe("Task 12 fix round 2", () => {
  it("N-S2a: a failed copy, and the page's own select() after it, never count as copied", () => {
    const tracker = createSecretTracker();
    const s = secretState(tracker);
    expect(tracker.pending).toBe(1);
    s.copyFailed();
    // The fallback selects the whole value for them: not their selection, so it doesn't count.
    expect(s.selected(false, true)).toBe(false);
    expect(s.copied).toBe(false);
    expect(s.done()).toBe("ask");
    expect(tracker.pending).toBe(1);
    // A part of the value selected by the person doesn't count either.
    expect(s.selected(true, false)).toBe(false);
    expect(s.done()).toBe("ask");
    // The person selecting all of it themselves does; so does a successful write or their own copy.
    expect(s.selected(true, true)).toBe(true);
    expect(s.copied).toBe(true);
    expect(tracker.pending).toBe(0);
    expect(s.done()).toBe("close");
    expect(tracker.pending).toBe(0);
    const w = secretState(tracker);
    expect(w.copySucceeded()).toBe(true);
    expect(w.copySucceeded()).toBe(false);
    const c = secretState(tracker);
    expect(c.userCopied()).toBe(true);
    expect(tracker.pending).toBe(0);
  });

  it("N-S2b: secrets are counted until each is copied or closed, never below zero", () => {
    const tracker = createSecretTracker();
    const first = secretState(tracker);
    const second = secretState(tracker);
    expect(tracker.pending).toBe(2);
    // Closing the uncopied one anyway takes it off; doing it twice changes nothing.
    first.closeAnyway();
    first.closeAnyway();
    expect(tracker.pending).toBe(1);
    expect(first.closed).toBe(true);
    // Copying the other takes it off; closing it after that doesn't count it again.
    second.copySucceeded();
    expect(tracker.pending).toBe(0);
    expect(second.done()).toBe("close");
    second.closeAnyway();
    expect(tracker.pending).toBe(0);
    // Copying a secret already closed changes nothing.
    first.copySucceeded();
    expect(tracker.pending).toBe(0);
  });

  it("showSecret wires the state: user selections only, a new secret never replaces an open one, the leave prompt follows the count", async () => {
    const shared = await asset("/console.js");
    const fn = shared.slice(shared.indexOf("export function showSecret("));
    expect(shared).toContain('import { createSecretTracker, secretState } from "/secret-state.js";');
    expect(shared).toMatch(/function guardUnload\(ev\) \{\s*if \(secrets\.pending > 0\)/);
    expect(fn).toMatch(/const state = secretState\(secrets\);/);
    // Only the person's own pointer or keyboard in the field makes a selection count.
    expect(fn).toMatch(/field\.addEventListener\("pointerdown", \(\) => \(byPerson = true\)\);/);
    expect(fn).toMatch(/state\.selected\(byPerson,/);
    // The fallback selection after a failed write is marked as the page's own.
    expect(fn).toMatch(/state\.copyFailed\(\);[\s\S]*?byPerson = false;\s*field\.focus\(\);\s*field\.select\(\);/);
    expect(fn).toContain("Couldn't copy the ${noun}.");
    // Added above any open secret, never in its place.
    expect(fn).toContain("slot.prepend(box);");
    expect(fn).not.toMatch(/slot\.replaceChildren\(/);
    // Done closes only when copied; Close anyway goes through the same close path.
    expect(fn).toMatch(/if \(state\.done\(\) === "close"\) return close\(\);/);
    expect(fn).toMatch(/state\.closeAnyway\(\);/);
    // The box goes whatever the state already says (done() closes the state first).
    expect(fn).toMatch(/const close = \(\) => \{\s*if \(removed\) return;\s*removed = true;/);
    expect(fn).not.toMatch(/if \(state\.closed\) return;/);
    const store = await asset("/secret-state.js");
    expect(store).not.toMatch(/localStorage|sessionStorage|document|window/);
  });

  it("N-S1 and SF3: the acting page clears its sticky bar; Act as while acting says it ends the current one", async () => {
    const org = await smallOrg("round2");
    const support = await platformAdminActor("round2-support");
    expect((await call(support, "POST", "/api/platform/act-as", { org_id: org.org_id })).status).toBe(200);
    for (const p of ["/org", "/platform", "/"]) {
      const page = await (await pageAs(p, support)).text();
      expect(page, p).toContain('<html lang="en" class="is-acting">');
    }
    const platform = await (await pageAs("/platform", support)).text();
    expect(platform).toContain(`data-acting-org="${amp(org.name)}"`);
    expect(await (await pageAs("/org", org.owner)).text()).toContain('<html lang="en">');
    const css = await asset("/manage.css");
    expect(css).toMatch(/html\.is-acting \{ scroll-padding-top: \d+px; \}/);
    const js = await asset("/platform.js");
    expect(js).toContain("`This ends acting for ${actingFor}.`");
  });
});

describe("local dev origin (M5): production config never relaxes the Origin check", () => {
  const prod = (allow: string | undefined) => ({ PUBLIC_ORIGIN: "https://manage.corevideo.io", ALLOW_DEV_ORIGINS: allow }) as unknown as Env;
  const req = (url: string, origin: string | null) => new Request(url, { method: "POST", headers: origin ? { origin } : {} });

  it("with ALLOW_DEV_ORIGINS \"0\" or unset, a request on another host is refused whatever its Origin", () => {
    for (const allow of ["0", undefined, "", "true"]) {
      // The request's own origin, the dev origin, a cross site, and no Origin at all.
      expect(sameOrigin(req("http://localhost:8788/api/session/org", "http://localhost:8788"), prod(allow)), `${allow} own`).toBe(false);
      expect(sameOrigin(req("https://evil.example/api/session/org", "https://evil.example"), prod(allow)), `${allow} evil own`).toBe(false);
      expect(sameOrigin(req("https://manage.corevideo.io/api/session/org", "https://evil.example"), prod(allow)), `${allow} cross`).toBe(false);
      expect(sameOrigin(req("https://manage.corevideo.io/api/session/org", null), prod(allow)), `${allow} none`).toBe(false);
      // Production itself still works.
      expect(sameOrigin(req("https://manage.corevideo.io/api/session/org", "https://manage.corevideo.io"), prod(allow)), `${allow} prod`).toBe(true);
    }
  });

  it("the dev origin is followed only with ALLOW_DEV_ORIGINS \"1\", and only for http://localhost:8788", () => {
    expect(sameOrigin(req("http://localhost:8788/api/session/org", "http://localhost:8788"), prod("1"))).toBe(true);
    expect(sameOrigin(req("http://localhost:8788/api/session/org", "https://evil.example"), prod("1"))).toBe(false);
    expect(sameOrigin(req("http://127.0.0.1:8788/api/session/org", "http://127.0.0.1:8788"), prod("1"))).toBe(false);
  });

});

// ---- CoreVideo Connect pages (Task 9): /org/shows/:id/connect (org admins) and /platform/servers ----

describe("/org/shows/:id/connect (Intercom)", () => {
  /** The page body between <main> and </main>: what a visitor learns from it. */
  const mainOf = (page: string) => page.slice(page.indexOf("<main"), page.indexOf("</main>"));

  it("connect_page_404_for_member_and_unknown_show", async () => {
    const org = await smallOrg("connect-page");
    const show = await createShowAs(org.admin, { name: "Late Show Intercom" });
    const path = `/org/shows/${show.id}/connect`;
    expect(matchRoute("GET", path)?.def.id).toBe("R3-connect");
    for (const actor of [org.admin, org.owner]) {
      const res = await pageAs(path, actor);
      expect(res.status).toBe(200);
      const page = await res.text();
      expect(page).toContain('src="/connect-show.js"');
      expect(page).toContain(`data-show="${show.id}"`);
      expect(page).toContain(`data-slug="${show.slug}"`);
      expect(page).toContain("Late Show Intercom");
      // IFB has no tab of its own (owner 2026-12-24): it lives in the crew matrix.
      expect(sectionIds(page)).toEqual(["settings", "crew", "channels", "roles", "guests", "feeds"]);
      expect(page).not.toContain('href="#ifbs"');
    }
    // A member, an unknown id, a malformed id and another org's admin: the same not-found page.
    const other = await smallOrg("connect-page-other");
    const nf = await pageAs("/org/shows/s_AAAAAAAAAAAAAAAA/connect", org.admin);
    expect(nf.status).toBe(404);
    const nfMain = mainOf(await nf.text());
    expect(nfMain).toContain("Page not found");
    for (const [actor, p] of [
      [org.member, path],
      [other.admin, path],
      [other.owner, path],
      [org.admin, "/org/shows/not-an-id/connect"],
    ] as const) {
      const res = await pageAs(p, actor);
      expect(res.status, p).toBe(404);
      const page = await res.text();
      expect(mainOf(page)).toBe(nfMain);
      expect(page).not.toContain("Late Show Intercom");
      expect(page).not.toContain(show.slug);
      expect(page).not.toContain("connect-show.js");
    }
    // Signed out: sign in first, then back here.
    const out = await pageAs(path);
    expect(out.status).toBe(303);
    expect(out.headers.get("location")).toBe(`/?next=${encodeURIComponent(path)}`);
  });

  it("an acting platform admin gets the page, marked acting (no guest link action)", async () => {
    const org = await smallOrg("connect-acting");
    const show = await createShowAs(org.admin, { name: "Acting Show" });
    const support = await platformAdminActor("connect-acting-support");
    expect((await call(support, "POST", "/api/platform/act-as", { org_id: org.org_id })).status).toBe(200);
    const page = await (await pageAs(`/org/shows/${show.id}/connect`, support)).text();
    expect(page).toContain('data-acting="1"');
    const js = await asset("/connect-show.js");
    // R61 answers 403 to an acting platform admin: the page never offers the action.
    expect(js).toMatch(/if \(!acting\)[\s\S]{0,400}Guest link/);
  });

  it("pages_escape_names", async () => {
    const org = await smallOrg("connect-escape");
    const show = await createShowAs(org.admin, { name: EVIL });
    const page = await (await pageAs(`/org/shows/${show.id}/connect`, org.admin)).text();
    expect(page).not.toContain(EVIL);
    expect(page).toContain(amp(EVIL));
    // The scripts build every name with textContent (console.js el), never an HTML sink.
    for (const s of ["/connect-show.js", "/connect-show-model.js", "/servers.js", "/servers-model.js"]) {
      const js = await asset(s);
      expect(js, s).not.toMatch(/innerHTML|outerHTML|insertAdjacentHTML|document\.write|eval\(|new Function/);
      expect(js, s).not.toMatch(/localStorage|sessionStorage|indexedDB|document\.cookie|console\.(?:log|warn|error|info|debug)/);
    }
  });

  it("intercom_action_hidden_for_members", async () => {
    const show = { id: "s_AAAAAAAAAAAAAAAA", name: "Show", archived: false };
    expect(showActions(show, { admin: false })).toEqual([]);
    const admin = showActions(show, { admin: true });
    expect(admin.map((a: { id: string }) => a.id)).toEqual(["intercom", "edit", "archive"]);
    expect(admin[0]).toMatchObject({ label: "Intercom", href: "/org/shows/s_AAAAAAAAAAAAAAAA/connect" });
    // An archived show refuses joins: no Intercom action on it.
    expect(showActions({ ...show, archived: true }, { admin: true }).map((a: { id: string }) => a.id)).toEqual(["edit", "archive"]);
    // org.js renders a show row's actions from showActions only.
    const js = await asset("/org.js");
    expect(js).toMatch(/showActions\(s, \{ admin: isAdmin \}\)/);
    expect(js).not.toMatch(/\/connect`/);
    // The member's /org page carries no Intercom link either.
    const org = await smallOrg("connect-members");
    await createShowAs(org.admin, { name: "Members Show" });
    expect(await (await pageAs("/org", org.member)).text()).not.toContain("/connect");
  });
});

describe("/platform/servers (Connect Servers)", () => {
  it("servers_page_404_without_platform_admin", async () => {
    expect(matchRoute("GET", "/platform/servers")?.def.id).toBe("R3-servers");
    const org = await smallOrg("servers-page");
    const granter = await licenceGranterActor("servers-granter");
    for (const actor of [org.owner, org.admin, org.member, granter]) {
      const res = await pageAs("/platform/servers", actor);
      expect(res.status).toBe(404);
      const page = await res.text();
      expect(page).toContain("Page not found");
      expect(page).not.toContain("servers.js");
    }
    const support = await platformAdminActor("servers-support");
    const ok = await pageAs("/platform/servers", support);
    expect(ok.status).toBe(200);
    const page = await ok.text();
    expect(page).toContain('src="/servers.js"');
    expect(sectionIds(page)).toEqual(["nodes", "fleet", "alerts"]);
    // /platform links to it for a platform admin only.
    expect(await (await pageAs("/platform", support)).text()).toContain('href="/platform/servers"');
    expect(await (await pageAs("/platform", granter)).text()).not.toContain('href="/platform/servers"');
  });
});

describe("connect-show-model.js", () => {
  const A = (channel: number, talk: boolean, listen: boolean, level_db = 0, pan = 0) => ({ channel, talk, listen, level_db, pan });
  const NONE = { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null };
  const row = (over: Record<string, unknown> = {}) => ({ id: "mb_aaaaaaaaaaaaaaaa", kind: "person", person: "p_AAAAAAAAAAAAAAAA", name: "Kim", role: "producer", tally_pin: null, ...over });
  const role = (over: Record<string, unknown> = {}) => ({ id: "producer", assigns: [], feeds: [], ifbs: [], controller: false, all_talk: false, ...over });
  const feed = (id: number) => ({ id, name: `F${id}`, color: "#112233", publisher: "mb_bbbbbbbbbbbbbbbb" });
  const ifb = (id: number) => ({ id, name: `I${id}`, talent: "mb_bbbbbbbbbbbbbbbb" });
  const EMPTY = { feeds: [], ifbs: [] };

  it("override_grid_derives_effective_from_role_and_overrides", () => {
    // Connect's resolveMember fixtures (services/connect/test/roles.test.ts), same answers.
    let r = role({ assigns: [A(1, true, true), A(2, false, true), A(3, true, true, -3, 0.5)] });
    expect(resolveMember(row(), r, { ...NONE, assigns: [A(2, true, true, -10, -1), A(4, false, true)] }, EMPTY).assigns).toEqual([A(1, true, true), A(2, true, true, -10, -1), A(3, true, true, -3, 0.5), A(4, false, true)]);
    r = role({ assigns: [A(1, true, true), A(2, false, true)] });
    expect(resolveMember(row(), r, { ...NONE, assigns: [A(1, false, false), A(9, false, false)] }, EMPTY).assigns).toEqual([A(2, false, true)]);
    r = role({ feeds: "all" });
    expect(resolveMember(row(), r, NONE, { feeds: [feed(1)], ifbs: [] }).feeds).toEqual([{ feed: 1, level_db: 0, pan: 0 }]);
    expect(resolveMember(row(), r, { ...NONE, feeds: [{ feed: 2, level_db: -6, pan: 1 }] }, { feeds: [feed(1), feed(2), feed(3)], ifbs: [] }).feeds).toEqual([
      { feed: 1, level_db: 0, pan: 0 },
      { feed: 2, level_db: -6, pan: 1 },
      { feed: 3, level_db: 0, pan: 0 },
    ]);
    const listed = role({ feeds: [{ feed: 3, level_db: -1, pan: 0 }, { feed: 7, level_db: 0, pan: 0 }] });
    expect(resolveMember(row(), listed, NONE, { feeds: [feed(1), feed(3)], ifbs: [] }).feeds).toEqual([{ feed: 3, level_db: -1, pan: 0 }]);
    r = role({ ifbs: "all" });
    expect(resolveMember(row(), r, NONE, { feeds: [], ifbs: [ifb(1), ifb(2), ifb(5)] }).ifb_talk).toEqual([1, 2, 5]);
    expect(resolveMember(row(), r, { ...NONE, ifbs: [{ ifb: 2, allow: false }] }, { feeds: [], ifbs: [ifb(1), ifb(2)] }).ifb_talk).toEqual([1]);
    expect(resolveMember(row(), role({ ifbs: [1] }), { ...NONE, ifbs: [{ ifb: 2, allow: true }] }, { feeds: [], ifbs: [ifb(1), ifb(2)] }).ifb_talk).toEqual([1, 2]);
    r = role({ controller: true, all_talk: true });
    expect(resolveMember(row(), r, NONE, EMPTY)).toMatchObject({ controller: true, all_talk: true });
    expect(resolveMember(row(), r, { ...NONE, controller: false, all_talk: false }, EMPTY)).toMatchObject({ controller: false, all_talk: false });
    expect(resolveMember(row({ role: null }), null, { ...NONE, controller: true }, EMPTY)).toMatchObject({ controller: true, all_talk: false, role: null });
    expect(resolveMember(row({ role: "director" }), role({ id: "director" }), NONE, EMPTY).role).toBe("Director");

    // The grid draws from Connect's own effective config per member (`effective` in R52's answer,
    // written out here as Connect computes it); the copied resolver only previews unsaved edits, and
    // must agree with Connect on every member.
    const ANA = "mb_aaaaaaaaaaaaaaaa";
    const KIM = "mb_kkkkkkkkkkkkkkkk";
    const HOST = "mb_cccccccccccccccc";
    const show = {
      channels: [{ id: 1, name: "Production", color: "#e8606f" }, { id: 2, name: "Cameras", color: "#d9a326" }, { id: 3, name: "Audio", color: "#5bbd6a" }],
      roles: [
        role({ id: "camera", assigns: [A(1, false, true), A(2, true, true)] }),
        role({ id: "producer", assigns: [A(1, true, true)], feeds: "all", ifbs: "all", controller: true, all_talk: true }),
      ],
      feeds: [{ id: 1, name: "Program", color: "#4f8fe0", publisher: ANA }],
      ifbs: [{ id: 1, name: "Host", talent: HOST }, { id: 2, name: "Ana", talent: ANA }],
      live: { state: "ready", sessions: 2 },
      members: [
        {
          member: ANA, kind: "person", person: "p_A", name: "Ana", role: "camera", tally_pin: 3, overrides: { ...NONE, assigns: [A(3, true, false), A(1, false, false)] },
          effective: { id: ANA, kind: "person", person: "p_A", name: "Ana", assigns: [A(2, true, true), A(3, true, false)], role: "Camera", feeds: [], ifb_talk: [], controller: false, all_talk: false, tally_pin: 3 },
        },
        {
          member: KIM, kind: "person", person: "p_K", name: "Kim", role: "producer", tally_pin: null, overrides: { ...NONE, ifbs: [{ ifb: 1, allow: false }], all_talk: false },
          effective: { id: KIM, kind: "person", person: "p_K", name: "Kim", assigns: [A(1, true, true)], role: "Producer", feeds: [{ feed: 1, level_db: 0, pan: 0 }], ifb_talk: [2], controller: true, all_talk: false, tally_pin: null },
        },
        {
          member: HOST, kind: "guest_link", person: null, name: "Host", role: null, tally_pin: null, overrides: NONE,
          effective: { id: HOST, kind: "guest_link", person: null, name: "Host", assigns: [], role: null, feeds: [], ifb_talk: [], controller: false, all_talk: false, tally_pin: null },
        },
      ],
    };
    for (const m of show.members) expect(effectiveOf(show, m), m.name).toEqual(m.effective);
    const g = gridView(show);
    expect(g.channels.map((c: { id: number }) => c.id)).toEqual([1, 2, 3]);
    expect(g.rows.map((r: { name: string }) => r.name)).toEqual(["Ana", "Kim", "Host"]);
    expect(g.rows[0].cells).toEqual([
      { channel: 1, mode: "", override: true },
      { channel: 2, mode: "TL", override: false },
      { channel: 3, mode: "T", override: true },
    ]);
    expect(g.rows[0]).toMatchObject({ name: "Ana", roleName: "Camera", noRole: false, tally_pin: 3, ifbIn: ["Ana"] });
    expect(g.rows[0].feedCells).toEqual([{ feed: 1, listen: false, publisher: true }]);
    expect(g.rows[1]).toMatchObject({ ifbTalk: ["Ana"], controller: true, all_talk: false });
    expect(g.rows[1].feedCells).toEqual([{ feed: 1, listen: true, publisher: false }]);
    expect(g.rows[2]).toMatchObject({ name: "Host", roleName: null, noRole: true, guest: true, ifbIn: ["Host"] });
    expect(g.noRole).toBe(1);
    // The grid trusts Connect's answer: a different effective shows, whatever the copy computes.
    const drift = { ...show, members: [{ ...show.members[0], effective: { ...show.members[0].effective, assigns: [A(1, true, true)] } }] };
    expect(gridView(drift).rows[0].cells[0]).toEqual({ channel: 1, mode: "TL", override: true });
    // An unsaved edit resolves the same way (the editor previews before Save).
    expect(effectiveOf(show, { ...show.members[0], overrides: NONE }).assigns).toEqual([A(1, false, true), A(2, true, true)]);

    // Crosspoints cycle off -> L -> T -> TL -> off, saved as the member's override (none when the
    // next mode is the role's own).
    expect(["", "L", "T", "TL"].map(cycleMode)).toEqual(["L", "T", "TL", ""]);
    const ana = show.members[0];
    let x = crosspointSettings(show, ana, 1);
    expect(x.next).toBe("L");
    expect(x.body.overrides.assigns).toEqual([A(3, true, false)]); // the role gives L on 1: override dropped
    x = crosspointSettings(show, ana, 2);
    expect(x.next).toBe("");
    expect(x.body.overrides.assigns).toEqual([A(1, false, false), A(2, false, false), A(3, true, false)]);
    x = crosspointSettings(show, ana, 3);
    expect(x.next).toBe("TL");
    expect(x.body).toEqual({ role: "camera", overrides: { ...NONE, assigns: [A(1, false, false), A(3, true, true)] }, tally_pin: 3 });
    // Who may talk into each IFB.
    expect([...ifbTalkers(show)]).toEqual([[1, []], [2, ["Kim"]]]);
    expect(liveConfirm(show, "member", "Ana")).toBe("Ana hears this change now.");
    expect(PALETTE.length).toBeGreaterThanOrEqual(12);
    expect(new Set(PALETTE).size).toBe(PALETTE.length);
    expect(MODE_TEXT).toMatchObject({ TL: "Talk + listen", T: "Talk", L: "Listen", "": "Off" });

    // IFB in the matrix (owner 2026-12-24): one column per IFB, headed by its talent's name; a
    // member's cell says whether they may talk into that ear (Connect's effective ifb_talk), and the
    // talent's own cell is their ear.
    expect(g.ifbs).toEqual([{ id: 1, talent: HOST, label: "Host" }, { id: 2, talent: ANA, label: "Ana" }]);
    expect(g.rows[0].ifbCells).toEqual([{ ifb: 1, talk: false, ear: false, override: false }, { ifb: 2, talk: false, ear: true, override: false }]);
    expect(g.rows[1].ifbCells).toEqual([{ ifb: 1, talk: false, ear: false, override: true }, { ifb: 2, talk: true, ear: false, override: false }]);
    expect(g.rows[2].ifbCells).toEqual([{ ifb: 1, talk: false, ear: true, override: false }, { ifb: 2, talk: false, ear: false, override: false }]);
    // An IFB crosspoint toggles talk as the member's ifb_talk override (none when it equals the role).
    const kim = show.members[1];
    expect(ifbCrosspointSettings(show, kim, 1)).toEqual({ next: true, body: { role: "producer", overrides: { ...kim.overrides, ifbs: [] }, tally_pin: null } });
    expect(ifbCrosspointSettings(show, kim, 2).body.overrides.ifbs).toEqual([{ ifb: 1, allow: false }, { ifb: 2, allow: false }]);
    expect(ifbCrosspointSettings(show, ana, 1)).toMatchObject({ next: true, body: { overrides: { ifbs: [{ ifb: 1, allow: true }] } } });
    // Talent ear on / off from the member's row: the show's IFB list after the change, or null.
    expect(talentEar(show, ana, false)).toEqual([{ id: 1, name: "Host", talent: HOST }]);
    expect(talentEar(show, ana, true)).toBeNull();
    expect(talentEar(show, kim, true)).toEqual([...show.ifbs, { id: 3, name: "Kim", talent: KIM }]);
    expect(talentEar(show, kim, false)).toBeNull();
    expect(liveConfirm(show, "ifbs")).toBe("2 connected hear this change now.");
  });

  it("removing_a_talent_ear_leaves_no_reference_to_it", () => {
    const A1 = (channel: number) => ({ channel, talk: true, listen: true, level_db: 0, pan: 0 });
    const NO = { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null };
    const X = "mb_xxxxxxxxxxxxxxxx";
    const eff = (id: string, ifb_talk: number[]) => ({ id, kind: "person", person: null, name: id, assigns: [], role: null, feeds: [], ifb_talk, controller: false, all_talk: false, tally_pin: null });
    const show = {
      channels: [{ id: 1, name: "PL", color: "#e8606f" }],
      feeds: [],
      ifbs: [{ id: 1, name: "Xena", talent: X }, { id: 2, name: "Other", talent: "mb_oooooooooooooooo" }],
      roles: [
        { id: "producer", assigns: [A1(1)], feeds: "all", ifbs: [1, 2], controller: true, all_talk: false },
        { id: "director", assigns: [], feeds: "all", ifbs: "all", controller: true, all_talk: true },
      ],
      live: { state: "idle", sessions: 0 },
      members: [
        { member: X, kind: "guest_link", person: null, name: "Xena", role: "talent", tally_pin: 4, overrides: NO, effective: eff(X, []) },
        { member: "mb_aaaaaaaaaaaaaaaa", kind: "person", person: "p_A", name: "Ann", role: null, tally_pin: null, overrides: { ...NO, ifbs: [{ ifb: 1, allow: true }, { ifb: 2, allow: true }] }, effective: eff("mb_aaaaaaaaaaaaaaaa", [1, 2]) },
        { member: "mb_bbbbbbbbbbbbbbbb", kind: "person", person: "p_B", name: "Bo", role: null, tally_pin: null, overrides: { ...NO, ifbs: [{ ifb: 1, allow: true }] }, effective: eff("mb_bbbbbbbbbbbbbbbb", [1]) },
        { member: "mb_oooooooooooooooo", kind: "person", person: "p_O", name: "Other", role: null, tally_pin: null, overrides: NO, effective: eff("mb_oooooooooooooooo", []) },
      ],
    };
    const xena = show.members[0];
    const steps = earSteps(show, xena, false, { role: "talent", overrides: { ...NO, ifbs: [{ ifb: 1, allow: true }] }, tally_pin: 4 });
    // The IFB list first, then every role and member that named IFB 1, then the edited member.
    expect(steps.map((s: { path: string }) => s.path)).toEqual(["/ifbs", "/roles/producer", "/members/mb_aaaaaaaaaaaaaaaa", "/members/mb_bbbbbbbbbbbbbbbb", `/members/${X}`]);
    expect(steps[0].body).toEqual({ ifbs: [{ id: 2, name: "Other", talent: "mb_oooooooooooooooo" }] });
    expect(steps[1].body).toEqual({ assigns: [A1(1)], feeds: "all", ifbs: [2], controller: true, all_talk: false });
    expect(steps[2].body.overrides.ifbs).toEqual([{ ifb: 2, allow: true }]);
    expect(steps[3].body.overrides.ifbs).toEqual([]);
    // Nothing in the saved payload names IFB 1 any more.
    const refs = (v: unknown): boolean => {
      if (Array.isArray(v)) return v.some(refs);
      if (v && typeof v === "object") {
        const o = v as Record<string, unknown>;
        if (o.ifb === 1 || (o.id === 1 && "talent" in o)) return true;
        if (Array.isArray(o.ifbs) && o.ifbs.includes(1)) return true;
        return Object.values(o).some(refs);
      }
      return false;
    };
    expect(steps.some((s: { body: unknown }) => refs(s.body))).toBe(false);
    // No ear change: just the member.
    expect(earSteps(show, show.members[2], false, { role: null, overrides: NO, tally_pin: null }).map((s: { path: string }) => s.path)).toEqual(["/members/mb_bbbbbbbbbbbbbbbb"]);
  });

  it("ifb_tab_gone_and_columns_render_from_the_model", async () => {
    const js = await asset("/connect-show.js");
    expect(js).not.toMatch(/renderIfbs|Save IFB|Add IFB|"IFB talk"|"IFB in ear"/);
    expect(js).toContain("for (const c of r.ifbCells)");
    expect(js).toContain("ifbCrosspointSettings(show, m, c.ifb)");
    expect(js).toMatch(/"Talent ear"/);
    const page = await asset("/connect-show-model.js");
    expect(page).toContain("export function talentEar(");
  });

  it("link_url_shown_once_then_cleared", () => {
    const slot = linkOnce();
    expect(slot.take()).toBeNull();
    slot.put("https://connect.example/g#code");
    expect(slot.take()).toBe("https://connect.example/g#code");
    expect(slot.take()).toBeNull();
    // Link states as values.
    const now = 1_000_000;
    expect(linkState({ revoked: true, expires_at: now + 10, uses: 0, max_uses: 1 }, now)).toBe("revoked");
    expect(linkState({ revoked: false, expires_at: now - 1, uses: 0, max_uses: 1 }, now)).toBe("expired");
    expect(linkState({ revoked: false, expires_at: now + 10, uses: 1, max_uses: 1 }, now)).toBe("used-up");
    expect(linkState({ revoked: false, expires_at: now + 10, uses: 0, max_uses: 3 }, now)).toBe("active");
  });

  it("live writes ask first, in one line; crew over 100 and refusals read plainly", () => {
    expect(liveConfirm({ live: { state: "idle", sessions: 0 } }, "channels")).toBeNull();
    expect(liveConfirm({ live: { state: "ready", sessions: 7 } }, "channels")).toBe("7 connected hear this change now.");
    expect(liveConfirm({ live: { state: "ready", sessions: 1 } }, "remove", "Kim")).toBe("Kim is cut off now.");
    expect(liveView({ state: "ready", sessions: 7 })).toEqual({ text: "Live", tone: "live", sessions: 7 });
    expect(liveView({ state: "at_capacity", sessions: 0 }).tone).toBe("warn");
    expect(connectError("crew_too_large", 409)).toMatch(/100/);
    expect(connectError("connect-unavailable", 503)).toMatch(/Intercom/);
    expect(connectError("acting-not-allowed", 403)).toMatch(/Support/);
  });
});

describe("servers-model.js", () => {
  const node = (over: Record<string, unknown> = {}) => ({
    id: "aaaaaaaaaaaaaaaa", region: "us-east-1", name: "n-aaaa", instance_id: "i-1", state: "running", state_since: 0, keep_on: false, flag: null, public_ip: null,
    shows: [{ show: "s_A", reserved: 10, sessions: 4 }, { show: "s_B", reserved: 5, sessions: 3 }], unplaced_sessions: [],
    slots: { used: 15, place_limit: 70, cap: 100 }, health: { last_report_age_s: 8, overruns_per_min: 0, cpu: 0.31 }, hours_month: 12.345, cost_month_usd: 2.4691, ...over,
  });

  it("servers_model_formats_slots_and_cost", () => {
    expect(slotsText({ used: 15, place_limit: 70, cap: 100 })).toBe("15 / 70 / 100");
    expect(costText(2.4691)).toBe("$2.47");
    expect(costText(null)).toBe("—");
    expect(hoursText(12.345)).toBe("12.3 h");
    expect(healthView(node().health)).toEqual({ age: "8 s", overruns: "0/min", cpu: "31%", stale: false });
    expect(healthView({ last_report_age_s: 45, overruns_per_min: 2.5, cpu: null })).toEqual({ age: "45 s", overruns: "2.5/min", cpu: "—", stale: true });
    expect(healthView({ last_report_age_s: null, overruns_per_min: null, cpu: null }).age).toBe("—");
    expect(nodeSessions(node({ unplaced_sessions: [{ show: "s_C", sessions: 2 }] }))).toBe(9);
    expect(nodeActions(node()).map((a: { id: string }) => a.id)).toEqual(["stop", "keep_on"]);
    // A node with sessions (or live shows) never offers a working Stop: disabled, the count as a value.
    expect(nodeActions(node())[0]).toMatchObject({ id: "stop", disabled: true, value: "7 sessions" });
    expect(nodeActions(node({ shows: [{ show: "s_A", reserved: 3, sessions: 0 }] }))[0]).toMatchObject({ disabled: true, value: "1 live show" });
    expect(nodeActions(node({ shows: [] }))[0]).toMatchObject({ id: "stop", disabled: false });
    // Confirms state the consequence, never a question.
    expect(actionConfirm("stop", node({ shows: [] }))).toBe("n-aaaa stops.");
    expect(actionConfirm("forget", node())).toBe("n-aaaa is forgotten and its instance terminated.");
    for (const t of [actionConfirm("stop", node()), actionConfirm("forget", node())]) expect(t).not.toContain("?");
    // Clean labels for Connect's codes, with plain fallbacks.
    expect(flagLabel("missed_reports")).toBe("Missed reports");
    expect(flagLabel("forgotten")).toBe("Forgotten");
    expect(flagLabel("weird_new_flag")).toBe("Flagged");
    expect(NODE_STATE.unhealthy[0]).toBe("Unhealthy");
    expect(alertLabel("at_capacity")).toBe("At capacity");
    expect(alertLabel("weird")).toBe("Alert");
    // A show is named by its platform name and organisation (R64 shows), the id only when unknown.
    expect(showLabel("s_A", { s_A: { name: "Late Night Live", org: "Acme" } })).toEqual({ name: "Late Night Live", org: "Acme" });
    expect(showLabel("s_Z", {})).toEqual({ name: "s_Z", org: null });
    expect(nodeActions(node({ state: "stopped", keep_on: true })).map((a: { id: string }) => a.id)).toEqual(["start", "keep_off", "forget"]);
  });

  it("stop_refused_shows_sessions", () => {
    expect(actionRefusal("stop", "has_sessions", node())).toBe("Refused: 7 sessions");
    expect(actionRefusal("stop", "has_sessions", node({ shows: [{ show: "s_A", reserved: 1, sessions: 1 }] }))).toBe("Refused: 1 session");
    expect(actionRefusal("stop", "live_shows", node())).toBe("Refused: 2 live shows");
    expect(actionRefusal("start", "max_nodes", node())).toMatch(/max/i);
    expect(actionRefusal("forget", "in_service", node())).toMatch(/in service/i);
    expect(actionRefusal("stop", "some_new_code", node())).toBe("Refused");
  });
});

describe("Add crew (Crew tab, R68) and Org invites", () => {
  const NONE = { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null };
  const eff = (id: string, name: string) => ({ id, kind: "person", person: null, name, assigns: [], role: null, feeds: [], ifb_talk: [], controller: false, all_talk: false, tally_pin: null });
  const member = (id: string, kind: string, name: string, over: Record<string, unknown> = {}) => ({
    member: id, kind, person: kind === "person" ? `p_${id.slice(3)}` : null, invite: kind === "invited" ? `i_${"A".repeat(16)}` : null, restored_at: null,
    name, role: null, tally_pin: null, overrides: NONE, effective: eff(id, name), ...over,
  });
  const showWith = (members: unknown[], sessions = 0) => ({ channels: [{ id: 1, name: "PL", color: "#112233" }], roles: [], feeds: [], ifbs: [], live: { state: sessions ? "ready" : "idle", sessions }, members });

  it("org_invites_have_no_explanatory_hints", async () => {
    const o = await smallOrg("pages-hints");
    const html = await (await pageAs("/org", o.owner)).text();
    expect(html).toContain('id="invite-email"');
    expect(html).not.toContain("verified address joins");
    expect(html).not.toContain("Whoever opens the link");
    expect(html).not.toContain("invite-email-hint");
  });

  it("add_crew_combobox_filters_members_by_name_or_email", () => {
    const people = [
      { person_id: "p_ANN", name: "Ann Lee", email: "ann@example.com", status: "active" },
      { person_id: "p_BOB", name: "Bob", email: "x.ann@y.example", status: "active" },
      { person_id: "p_CY", name: "Cy", email: "cy@example.com", status: "active" },
      { person_id: "p_OFF", name: "Annette", email: "off@example.com", status: "suspended" },
    ];
    const show = showWith([member("mb_aaaaaaaaaaaaaaaa", "person", "Ann Lee", { person: "p_ANN" })]);
    expect(crewCandidates(people, show, "ANN")).toEqual([
      { person_id: "p_ANN", name: "Ann Lee", email: "ann@example.com", crew: true },
      { person_id: "p_BOB", name: "Bob", email: "x.ann@y.example", crew: false },
    ]);
    expect(crewCandidates(people, show, "").map((c: { person_id: string }) => c.person_id)).toEqual(["p_ANN", "p_BOB", "p_CY"]);
    // 409 pick-member: that member alone.
    expect(crewCandidates(people, show, "whatever", "p_CY")).toEqual([{ person_id: "p_CY", name: "Cy", email: "cy@example.com", crew: false }]);
    // Picked → person_id; typed → email with the org role.
    expect(addCrewBody({ person_id: "p_BOB" }, "Bob", "a1", "admin")).toEqual({ person_id: "p_BOB", crew_role: "a1" });
    expect(addCrewBody(null, "  new@example.com ", "", "")).toEqual({ email: "new@example.com", crew_role: null, org_role: "member" });
  });

  it("add_crew_answers_and_refusals_are_short_labels", () => {
    expect(addCrewDone({ added: "member", person: { name: "Ann" } })).toBe("Added: Ann");
    const inv = { id: "i_X" };
    expect(addCrewDone({ added: "invite", invite: inv, url: null, connect: null })).toBe("Invite updated");
    expect(addCrewDone({ added: "invite", invite: inv, url: "https://m/invite#t", connect: { members: [{ invite: "i_X", kind: "invited", restored_at: 5 }] } })).toBe("Settings restored");
    expect(addCrewDone({ added: "invite", invite: inv, url: "https://m/invite#t", connect: { members: [{ invite: "i_X", kind: "invited", restored_at: null }] } })).toBe("");
    const want: Record<string, string> = {
      "already-crew": "Already crew", suspended: "Suspended", "owner-only": "Owner only", crew_too_large: "Show full",
      ambiguous: "Two people have this email", "connect-unavailable": "Intercom unavailable", "pick-member": "Pick member",
      "invite-open": "Invite open", archived: "Archived",
    };
    for (const [code, text] of Object.entries(want)) expect(addCrewError(code, 409), code).toBe(text);
    // No sentences: every label is short and ends without a full stop.
    for (const text of Object.values(want)) expect(text).not.toMatch(/\.$/);
  });

  it("invited_editor_hides_link_controls_and_never_live_confirms", async () => {
    const invited = member("mb_iiiiiiiiiiiiiiii", "invited", "cy@example.com");
    const person = member("mb_pppppppppppppppp", "person", "Pat");
    const show = showWith([invited, person], 3);
    expect(liveConfirm(show, "member", "cy@example.com", invited)).toBeNull();
    expect(liveConfirm(show, "member", "Pat", person)).toBe("Pat hears this change now.");
    const js = await asset("/connect-show.js");
    // The editor of an invited row: Revoke invite (R20), no talent ear and no link controls.
    expect(js).toContain("Revoke invite");
    expect(js).toMatch(/\/api\/org\/invites\/\$\{encodeURIComponent\(m\.invite\)\}\/revoke/);
    expect(js).toMatch(/const invited = m\.kind === "invited"/);
    expect(js).toMatch(/invited \? null : field\("Talent ear"/);
    // Invited rows are not offered as feed publishers or IFB talent.
    expect(js).toMatch(/memberOptions[\s\S]{0,200}kind === "invited"/);
  });

  it("grid_view_marks_invited_rows_and_counts_them", () => {
    const show = showWith([
      member("mb_gggggggggggggggg", "guest_link", "Guest"),
      member("mb_iiiiiiiiiiiiiiii", "invited", "cy@example.com"),
      member("mb_pppppppppppppppp", "person", "Pat"),
    ]);
    const g = gridView(show);
    expect(g.rows.map((r: { name: string }) => r.name)).toEqual(["Pat", "cy@example.com", "Guest"]);
    expect(g.rows[1]).toMatchObject({ invited: true, guest: false, invite: `i_${"A".repeat(16)}` });
    expect(g.rows[0]).toMatchObject({ invited: false, guest: false });
    expect(g.counts).toEqual({ crew: 1, invited: 1, guests: 1 });
    expect(memberOrder(show.members).map((m: { kind: string }) => m.kind)).toEqual(["person", "invited", "guest_link"]);
  });

  it("add_crew_form_wiring", async () => {
    const js = await asset("/connect-show.js");
    expect(js).toContain('role: "combobox"');
    expect(js).toContain('"aria-autocomplete": "list"');
    expect(js).toContain("/api/org/people");
    expect(js).toContain("`${base}/crew`");
    expect(js).toContain('"pick-member"');
    expect(js).toContain("Copy");
    // The invite URL goes through the one-shot holder, never kept.
    expect(js).toMatch(/inviteUrl\.put\(r\.data\.url\)/);
  });

  it("new_link_on_invited_rows_and_org_invites", async () => {
    const js = await asset("/connect-show.js");
    expect(js).toContain('"New link"');
    expect(js).toMatch(/\/api\/org\/invites\/\$\{encodeURIComponent\(m\.invite\)\}\/rotate/);
    const org = await asset("/org.js");
    expect(org).toContain('"New link"');
    expect(org).toMatch(/\/api\/org\/invites\/\$\{encodeURIComponent\(inv\.id\)\}\/rotate/);
    // One-line confirm first, in the Revoke confirm's style.
    expect(js).toContain("text: `New link for ${m.name}? The old link stops working now.`");
    expect(org).toContain("text: `New link for ${who}? The old link stops working now.`");
  });

  it("batch_add_returns_focus_to_the_field", async () => {
    const js = await asset("/connect-show.js");
    // After an add (flash or link shown) and on the link box's Done, focus goes back to Email or member.
    expect(js).toMatch(/onDone: \(\) => input\.focus\(\)/);
    expect(js).toMatch(/flash\(msg, "ok", done \|\| `Added: \$\{who\}`\);\s*input\.focus\(\);/);
  });
});

