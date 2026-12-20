// R3 `/invite#<token>` (public): accept an invite link (R11). The token is in the fragment, so the
// server never sees it: invite.js reads location.hash, keeps the token in sessionStorage (this tab
// only) and takes it out of the address bar, and sends it only in POST bodies: R51 (preview: the
// organisation, role and inviter, shown before Accept) and R11. Signed out, the page offers sign-in
// with next=/invite; after sign-in the script restores the token from storage (a first-time person
// lands on /welcome, whose head script sends them back here).

import { getSession } from "../auth/session";
import { escapeHtml as e, html } from "../lib/http";
import type { Ctx } from "../router";
import { actingOrg, emailHtml, LIVE, notice, providerButtons, shell, UNVERIFIED_TAG } from "./layout";

export async function invitePage(ctx: Ctx): Promise<Response> {
  const s = await getSession(ctx);
  const missing = `<div id="missing" hidden>${notice("error", "<p>This invite link is incomplete. Open the whole link from the message you got, or ask whoever sent it for a new one.</p>")}</div>`;
  const who = s ? e(s.person.name || s.person.email || "this account") : "";
  const body = s
    ? `<h1 id="invite-heading">Your invite</h1>
<section class="panel" id="invite" aria-labelledby="invite-heading" aria-busy="true">
  ${missing}
  <p id="checking" class="muted">Checking your invite…</p>
  <div id="preview" hidden>
    <p class="invite-line" id="invite-line"></p>
    <dl class="facts" id="invite-facts"></dl>
  </div>
  <div class="flash" id="invite-msg"></div>
  <p class="as">You're signed in as <strong>${who}</strong>${s.person.email && s.person.name ? ` <span class="muted">(${emailHtml(s.person.email, s.person.email_verified)})</span>` : !s.person.email_verified && s.person.email ? ` ${UNVERIFIED_TAG}` : ""}. Accepting adds this account.</p>
  <div class="actions" id="accept-actions" hidden>
    <button class="btn btn-primary" type="button" id="accept">Accept invite</button>
    <button class="btn btn-quiet" type="button" id="switch-account">Use another account</button>
  </div>
</section>
<section class="panel" id="invalid" hidden aria-labelledby="invite-heading" tabindex="-1">
  <h2 id="invalid-title">This invite link doesn't work</h2>
  <p>It may have expired, been used, or been revoked. Ask whoever sent it for a new one.</p>
  <div class="actions">
    <a class="btn btn-primary" href="/">Go to your organisations</a>
    <a class="btn btn-quiet" href="/welcome">Join another way</a>
  </div>
</section>
<section class="panel done" id="done" tabindex="-1" hidden aria-labelledby="invite-heading">
  <h2 id="done-title"></h2>
  <div id="done-body"></div>
  <p><a class="btn btn-primary" id="continue" href="/">Continue</a></p>
</section>
<form id="logout" method="post" action="/auth/logout" hidden><input type="hidden" name="csrf" value="${e(s.csrf)}"></form>
${LIVE}`
    : `<section class="panel signin" aria-labelledby="invite-title">
  <h1 id="invite-title">You've been invited</h1>
  <p class="lede">Sign in to see who invited you and accept. Use the account the invite was meant for. You'll come back here after signing in.</p>
  ${missing}
  ${providerButtons("/invite", ctx.env)}
</section>`;
  return html(
    shell("Invite · CoreVideo", body, {
      session: s,
      acting: await actingOrg(ctx.env.DB, s),
      scripts: ["/invite.js"],
      data: { "signed-in": s ? "1" : "0" },
    }),
  );
}
