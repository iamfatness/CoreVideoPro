// R3 `/invite#<token>` (public): accept an invite link (R11). The token is in the fragment, so the
// server never sees it: invite.js reads location.hash, keeps the token in sessionStorage (this tab
// only) and takes it out of the address bar, and sends it only in the R11 POST body. Signed out,
// the page offers sign-in with next=/invite; after sign-in the script restores the token from
// storage (a first-time person lands on /welcome, whose head script sends them back here).

import { getSession } from "../auth/session";
import { escapeHtml as e, html } from "../lib/http";
import type { Ctx } from "../router";
import { notice, providerButtons, shell } from "./layout";

export async function invitePage(ctx: Ctx): Promise<Response> {
  const s = await getSession(ctx);
  const missing = `<div id="missing" hidden>${notice("error", "<p>This invite link is incomplete. Open the whole link from the message you got, or ask whoever sent it for a new one.</p>")}</div>`;
  const body = s
    ? `<h1>Accept your invite</h1>
<section class="panel" id="invite" aria-labelledby="invite-title">
  <h2 id="invite-title" class="sr-only">Invite</h2>
  <p>This link adds you to an organisation on CoreVideo, with the role it was made for.</p>
  <p class="as">You're signed in as <strong>${e(s.person.name || s.person.email || "this account")}</strong>${s.person.email && s.person.name ? ` <span class="muted">(${e(s.person.email)})</span>` : ""}. Accepting adds this account. Not you? Sign out first.</p>
  ${missing}
  <div class="actions" id="accept-actions">
    <button class="btn btn-primary" type="button" id="accept">Accept invite</button>
  </div>
</section>
<section class="panel done" id="done" tabindex="-1" hidden aria-labelledby="done-title">
  <h2 id="done-title"></h2>
  <p id="done-body"></p>
  <p><a class="btn btn-primary" href="/">Continue</a></p>
</section>
<div class="status" id="status" role="status" aria-live="polite"></div>`
    : `<section class="panel signin" aria-labelledby="invite-title">
  <h1 id="invite-title">You've been invited</h1>
  <p class="lede">Sign in to accept. Use the account the invite was meant for. You'll come back here after signing in.</p>
  ${missing}
  ${providerButtons("/invite")}
</section>`;
  return html(
    shell("Invite · CoreVideo", body, {
      session: s,
      scripts: ["/invite.js"],
      data: { "signed-in": s ? "1" : "0" },
    }),
  );
}
