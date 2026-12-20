// R3 `/org` (session): the organisation console (spec 6-8). The server renders the frame for the
// session's current organisation: the header switcher (R8), the section nav and one <section> per
// area the caller may see. Members (and show-restricted members) get Overview and Shows only; owners,
// admins and a platform admin acting for the org get every section. org.js loads each section's data
// from its API route (R12-R33) and renders it with textContent only.
//
// Acting (R45): the "Acting as" bar shows on every page (layout), the join code is never shown (R12
// omits it), and the enrolment token form is replaced by a plain message (R31 answers 403
// acting-not-allowed), never a button that fails.

import { escapeHtml as e, html, redirect } from "../lib/http";
import { resolveOrg, type OrgCtx } from "../orgs/guards";
import type { Ctx } from "../router";
import { LIVE, notice, pageSession, shell, supportContact } from "./layout";
import { myOrgs, type OrgRow } from "./signIn";

const ROLE_LABEL: Record<string, string> = { owner: "Owner", admin: "Admin", member: "Member" };

type Section = { id: string; label: string; admin: boolean };

export const ORG_SECTIONS: Section[] = [
  { id: "overview", label: "Overview", admin: false },
  { id: "people", label: "People", admin: true },
  { id: "requests", label: "Join requests", admin: true },
  { id: "invites", label: "Invites", admin: true },
  { id: "shows", label: "Shows", admin: false },
  { id: "machines", label: "Machines", admin: true },
  { id: "tokens", label: "Enrolment tokens", admin: true },
  { id: "audit", label: "Audit log", admin: true },
];

/** The message an acting platform admin sees instead of the enrolment token form (R31). */
export function actingTokenText(orgName: string): string {
  return `Support can't create enrolment tokens. An admin or owner of ${orgName} can make one.`;
}

/** A list's placeholder row while its data loads. */
function loading(what: string): string {
  return `<li class="rec rec-empty loading">Loading ${e(what)}…</li>`;
}

function sectionBody(id: string, org: OrgCtx, isAdmin: boolean): string {
  switch (id) {
    case "overview":
      return `<div class="flash" id="overview-msg"></div>
  <h3 class="sub">Seats</h3>
  <div id="seats"><p class="loading">Loading seats…</p></div>
  ${
    isAdmin
      ? org.acting
        ? `<h3 class="sub">Join code</h3>${notice("info", "<p>Join codes are hidden while you act as support.</p>")}`
        : `<h3 class="sub" id="join-code-title">Join code</h3>
  <div class="joincode" id="join-code-box">
    <p class="hint">Someone who enters this code asks to join. You approve them under Join requests and choose their role.</p>
    <div class="joincode-row"><span class="mono code-value" id="join-code">Loading…</span>
    <button class="btn btn-quiet btn-small" type="button" id="rotate-code">Change code</button></div>
    <div id="rotate-confirm"></div>
  </div>`
      : ""
  }
  <h3 class="sub">${org.acting ? "Your access" : "Your membership"}</h3>
  <dl class="facts" id="me"></dl>
  ${
    isAdmin
      ? `<details class="disclose" id="rename">
    <summary>Rename organisation</summary>
    <form id="rename-form" class="stack" novalidate>
      <label for="org-name">Organisation name</label>
      <div class="field-row"><input class="input" id="org-name" name="name" maxlength="80" value="${e(org.name)}" aria-describedby="org-name-error" required>
      <button class="btn btn-quiet" type="submit">Save name</button></div>
      <p class="field-error" id="org-name-error"></p>
    </form>
  </details>`
      : ""
  }`;
    case "people":
      return `<div class="flash" id="people-msg"></div>
  <ul class="recs" id="people-list" aria-label="People">${loading("people")}</ul>`;
    case "requests":
      return `<p class="lede-sm">People who entered your join code. They get nothing until you approve them.</p>
  <div class="flash" id="requests-msg"></div>
  <ul class="recs" id="requests-list" aria-label="Join requests">${loading("join requests")}</ul>`;
    case "invites":
      return `<details class="disclose" id="invite-new">
    <summary>Make an invite link</summary>
    <form id="invite-form" class="stack" novalidate>
      <p class="hint">Whoever opens the link while it's open joins with this membership. Links last 14 days and work once.</p>
      <label for="invite-email">Email <span class="muted">(optional)</span></label>
      <input class="input" id="invite-email" name="email" type="email" autocomplete="off" maxlength="254" aria-describedby="invite-email-hint invite-email-error">
      <p class="hint" id="invite-email-hint">A Google account with this verified address joins when it signs in. Anyone else needs the link.</p>
      <p class="field-error" id="invite-email-error"></p>
      <div id="invite-fields"></div>
      <div class="flash" id="invite-form-msg"></div>
      <div class="actions"><button class="btn btn-primary" type="submit">Make invite link</button></div>
    </form>
  </details>
  <div id="invite-secret"></div>
  <div class="flash" id="invites-msg"></div>
  <ul class="recs" id="invites-list" aria-label="Invites">${loading("invites")}</ul>`;
    case "shows":
      return `${
        isAdmin
          ? `<details class="disclose" id="show-new">
    <summary>New show</summary>
    <form id="show-form" class="stack" novalidate>
      <label for="show-name">Name</label>
      <input class="input" id="show-name" name="name" maxlength="80" aria-describedby="show-name-error" required>
      <p class="field-error" id="show-name-error"></p>
      <label for="show-slug">Address</label>
      <input class="input mono" id="show-slug" name="slug" maxlength="48" spellcheck="false" autocapitalize="off" aria-describedby="show-slug-hint show-slug-error" required>
      <p class="hint" id="show-slug-hint">Names the show's tally and remote addresses. 3 to 48 lower-case letters, digits and hyphens.</p>
      <p class="field-error" id="show-slug-error"></p>
      <label for="show-mukana">Mukana event <span class="muted">(optional)</span></label>
      <input class="input mono" id="show-mukana" name="mukana_event" maxlength="64" spellcheck="false" autocapitalize="off">
      <div class="flash" id="show-form-msg"></div>
      <div class="actions"><button class="btn btn-primary" type="submit">Create show</button></div>
    </form>
  </details>`
          : `<p class="lede-sm">${org.shows === null ? "You can work on every show in this organisation." : "The shows you can work on."}</p>`
      }
  <div class="flash" id="shows-msg"></div>
  <ul class="recs" id="shows-list" aria-label="Shows">${loading("shows")}</ul>`;
    case "machines":
      return `<div id="machines-over"></div>
  <div class="toolbar">
    <div class="toolbar-field"><label for="machines-product">Product</label>
    <select class="input input-small" id="machines-product"><option value="">All</option><option value="pro">Pro</option><option value="edge">Edge</option><option value="volt-server">Volt server</option></select></div>
    <label class="check"><input type="checkbox" id="machines-all"> Show signed-out and released machines</label>
  </div>
  <div class="flash" id="machines-msg"></div>
  <ul class="recs" id="machines-list" aria-label="Machines">${loading("machines")}</ul>`;
    case "tokens":
      return `${
        org.acting
          ? notice("info", `<p>${e(actingTokenText(org.name))}</p>`)
          : `<details class="disclose" id="token-new">
    <summary>Make an enrolment token</summary>
    <form id="token-form" class="stack" novalidate>
      <p class="hint">A token signs machines in without anyone at the screen, for cloud machines and scripted installs. Machines it signs in take a free seat, or run as a trial with a watermark when none is free.</p>
      <label for="token-product">Product</label>
      <select class="input" id="token-product" name="product">
        <option value="pro">Pro</option><option value="edge">Edge</option><option value="volt-server">Volt server</option>
      </select>
      <label for="token-show">Show</label>
      <select class="input" id="token-show" name="show_id" aria-describedby="token-show-hint"><option value="">Every show</option></select>
      <p class="hint" id="token-show-hint">Machines signed in with this token reach only this show.</p>
      <div class="two">
        <div><label for="token-life">Valid for</label>
        <select class="input" id="token-life" name="expires_in_hours"></select></div>
        <div><label for="token-uses">Machines</label>
        <input class="input" id="token-uses" name="max_uses" type="number" inputmode="numeric" min="1" max="1000" value="1" aria-describedby="token-uses-error" required>
        <p class="field-error" id="token-uses-error"></p></div>
      </div>
      <label for="token-note">Name</label>
      <input class="input" id="token-note" name="note" maxlength="200" placeholder="Render farm" aria-describedby="token-note-hint token-note-error" required>
      <p class="hint" id="token-note-hint">Where it's used, so you can tell tokens apart.</p>
      <p class="field-error" id="token-note-error"></p>
      <div class="flash" id="token-form-msg"></div>
      <div class="actions"><button class="btn btn-primary" type="submit">Make token</button></div>
    </form>
  </details>`
      }
  <div id="token-secret"></div>
  <div class="flash" id="tokens-msg"></div>
  <ul class="recs" id="tokens-list" aria-label="Enrolment tokens">${loading("tokens")}</ul>`;
    case "audit":
      return `<p class="lede-sm">What happened in this organisation, newest first. Support's actions are marked.</p>
  <div class="flash" id="audit-msg"></div>
  <ol class="log" id="audit-list" aria-label="Audit entries">${loading("the log")}</ol>
  <div class="actions"><button class="btn btn-quiet" type="button" id="audit-more" hidden>Load older entries</button></div>`;
  }
  return "";
}

function choosePage(orgs: OrgRow[]): string {
  return `<h1>Choose an organisation</h1>
<p class="lede">You're not working in an organisation right now. Open one of yours.</p>
<section class="panel" aria-labelledby="orgs-title">
  <h2 id="orgs-title">Your organisations</h2>
  <div class="flash" id="orgs-msg"></div>
  <ul class="rows">${orgs
    .map(
      (o) => `<li class="row"><div class="row-main"><span class="row-title">${e(o.name)}</span><span class="row-meta">${e(ROLE_LABEL[o.org_role] ?? o.org_role)}</span></div>
      <form class="open-org" data-org="${e(o.id)}"><button class="btn btn-quiet btn-small" type="submit">Open<span class="sr-only"> ${e(o.name)}</span></button></form></li>`,
    )
    .join("")}</ul>
</section>
${LIVE}`;
}

export async function orgPage(ctx: Ctx): Promise<Response> {
  const s = await pageSession(ctx);
  if (s instanceof Response) return s;
  const db = ctx.env.DB;
  const [orgs, org] = await Promise.all([myOrgs(db, s.person.id), resolveOrg(db, s)]);
  // While acting, Stop acting (in the bar) is the way out; the switcher would end acting quietly.
  const switcher = org?.acting ? null : { current: org ? { id: org.id, name: org.name } : null, orgs };
  if (!org) {
    if (!orgs.length) return redirect("/welcome", 303);
    return html(shell("Choose an organisation · CoreVideo", choosePage(orgs), { session: s, switcher, scripts: ["/home.js"] }));
  }
  const isAdmin = org.role !== "member";
  const visible = ORG_SECTIONS.filter((x) => isAdmin || !x.admin);
  const roleLine = org.acting ? "CoreVideo support, with an admin's access" : ROLE_LABEL[org.role];
  const nav = visible
    .map(
      (x, i) =>
        `<li><a href="#${x.id}"${i === 0 ? ' aria-current="page"' : ""}>${e(x.label)}${x.id === "requests" ? `<span class="count" id="requests-count" hidden></span>` : ""}</a></li>`,
    )
    .join("");
  const sections = visible
    .map(
      (x, i) => `<section class="sec" id="${x.id}" aria-labelledby="${x.id}-title"${i === 0 ? "" : " hidden"}>
  <h2 id="${x.id}-title" tabindex="-1">${e(x.label)}</h2>
  ${sectionBody(x.id, org, isAdmin)}
</section>`,
    )
    .join("\n");
  const body = `<div class="console-head">
  <h1>${e(org.name)}</h1>
  <p class="role-line">${e(roleLine)}</p>
</div>
<div class="console">
  <nav class="secnav" aria-label="Organisation sections"><ul>${nav}</ul></nav>
  <div class="sections">
${sections}
  </div>
</div>
${LIVE}`;
  return html(
    shell(`${org.name} · CoreVideo`, body, {
      session: s,
      acting: org.acting ? { name: org.name } : null,
      switcher,
      width: "wide",
      scripts: ["/org.js"],
      data: {
        role: org.role,
        acting: org.acting ? "1" : "0",
        org: org.name,
        support: supportContact(ctx.env) ?? "",
        me: s.person.id,
        granter: s.platform_roles.includes("licence_granter") ? "1" : "0",
      },
    }),
  );
}
