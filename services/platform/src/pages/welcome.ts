// R3 `/welcome` (session): the first-sign-in choice (spec 7.1). Join with a join code (R10, a
// request an admin approves), open an invite link (R11 via /invite), or create an organisation
// (R9). Pending join requests show as waiting. A person who arrived through an invite link and
// signed in for the first time lands here (R5 sends anyone with no organisation to /welcome); the
// classic head script /invite-gate.js sends them straight back to /invite before this paints.

import { escapeHtml as e, html } from "../lib/http";
import { myJoinRequests } from "../orgs/joinRequests";
import type { Ctx } from "../router";
import { actingOrg, LIVE, pageSession, shell } from "./layout";
import { myOrgs } from "./signIn";

const STATUS_TEXT: Record<string, string> = {
  pending: "Waiting for approval",
  approved: "Approved",
  declined: "Declined",
};

function requestsBlock(requests: { id: string; org_name: string; status: string }[]): string {
  const pending = requests.filter((r) => r.status === "pending");
  const items = requests
    .slice(0, 10)
    .map(
      (r) => `<li class="row" data-request="${e(r.id)}" data-status="${e(r.status)}">
      <div class="row-main"><span class="row-title">${e(r.org_name)}</span>
      <span class="row-meta">${r.status === "pending" ? "An admin of this organisation needs to approve your request." : r.status === "approved" ? "You're in. Open it from your organisations." : "Your request wasn't approved. You can ask again."}</span></div>
      <span class="pill ${r.status === "pending" ? "pill-wait" : r.status === "approved" ? "pill-live" : "pill-off"}">${e(STATUS_TEXT[r.status] ?? r.status)}</span>
    </li>`,
    )
    .join("");
  return `<section class="panel" id="requests" aria-labelledby="requests-title"${requests.length ? "" : " hidden"}>
  <h2 id="requests-title">Your join requests</h2>
  <ul class="rows" id="request-list" data-pending="${pending.length}">${items}</ul>
</section>`;
}

export async function welcomePage(ctx: Ctx): Promise<Response> {
  const s = await pageSession(ctx);
  if (s instanceof Response) return s;
  const db = ctx.env.DB;
  const [orgs, requests] = await Promise.all([myOrgs(db, s.person.id), myJoinRequests(db, s.person.id)]);
  const first = (s.person.name || "").trim().split(/\s+/)[0];
  const title = orgs.length ? "Join or create an organisation" : first ? `Welcome, ${e(first)}` : "Welcome to CoreVideo";
  const lede = orgs.length
    ? `You're in ${orgs.length === 1 ? "one organisation" : `${orgs.length} organisations`}. <a href="/">Back to your organisations</a>`
    : "CoreVideo works inside an organisation. Join your team's, or start your own.";
  const body = `<h1>${title}</h1>
<p class="lede">${lede}</p>
<div class="flash" id="code-waiting"></div>
${requestsBlock(requests)}
<section class="panel choices" aria-label="Ways to join">
  <form class="choice" id="join-form" aria-labelledby="join-title" novalidate>
    <h2 id="join-title">Join with a code</h2>
    <p>Ask an admin of the organisation for its join code. They approve your request and choose your role.</p>
    <label for="join-code">Join code</label>
    <div class="field-row">
      <input class="input mono code" id="join-code" name="code" autocomplete="off" autocapitalize="characters" spellcheck="false" placeholder="XXXXX-XXXXX" maxlength="24" aria-describedby="join-error" required>
      <button class="btn btn-primary" type="submit">Ask to join</button>
    </div>
    <p class="field-error" id="join-error" aria-live="polite"></p>
    <div class="flash" id="join-msg"></div>
  </form>
  <form class="choice" id="invite-form" aria-labelledby="invite-title" novalidate>
    <h2 id="invite-title">Open an invite link</h2>
    <p>Got an invite link by email or message? Open it, or paste it here. It joins you at once.</p>
    <label for="invite-link">Invite link</label>
    <div class="field-row">
      <input class="input" id="invite-link" name="link" autocomplete="off" spellcheck="false" placeholder="https://manage.corevideo.io/invite#…" aria-describedby="invite-error" required>
      <button class="btn btn-quiet" type="submit">Open</button>
    </div>
    <p class="field-error" id="invite-error" aria-live="polite"></p>
  </form>
  <form class="choice" id="create-form" aria-labelledby="create-title" novalidate>
    <h2 id="create-title">Create an organisation</h2>
    <p>You'll be its owner and can invite your team. A new organisation has no seats yet, so its machines run as a trial with a watermark on their outputs. Once seats are added, the watermark goes when each machine next checks in: within a day for a venue machine, within the hour for a cloud machine. Machines don't need to sign in again.</p>
    <label for="org-name">Organisation name</label>
    <div class="field-row">
      <input class="input" id="org-name" name="name" autocomplete="organization" maxlength="80" aria-describedby="create-error" required>
      <button class="btn btn-quiet" type="submit">Create</button>
    </div>
    <p class="field-error" id="create-error" aria-live="polite"></p>
  </form>
</section>
${LIVE}`;
  return html(shell("Welcome · CoreVideo", body, { session: s, acting: await actingOrg(db, s), scripts: ["/welcome.js"], headScripts: ["/invite-gate.js"] }));
}
