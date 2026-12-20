// R3 `/platform` (session): the platform console, for CoreVideo staff (spec 6.3, 8.3). Anyone without
// a platform role gets the same 404 page as an unknown path, so the page confirms nothing.
// - Organisations (platform_admin, R44): status, members, seats; Act as (R45); suspend or reactivate
//   (R47).
// - Grants: the list is platform_admin's (R48); the grant form and End are licence_granter's only
//   (R49, R50). A granter without platform_admin cannot list organisations, so their form takes an
//   organisation id. A grant to an email answers an invite link once (shown once, never stored).
// platform.js loads the data and renders it with textContent only.

import { escapeHtml as e, html } from "../lib/http";
import type { Ctx } from "../router";
import { actingOrg, LIVE, notice, pageSession, shell } from "./layout";

function notFound(): string {
  return `<section class="panel" aria-labelledby="nf-title">
  <h1 id="nf-title">Page not found</h1>
  <p class="lede">There's nothing here.</p>
  <p><a class="btn btn-primary" href="/">Go to your organisations</a></p>
</section>`;
}

function grantForm(isAdmin: boolean): string {
  return `<details class="disclose" id="grant-new">
    <summary>Grant seats</summary>
    <form id="grant-form" class="stack" novalidate>
      <fieldset class="checks">
        <legend>Grant to</legend>
        <label class="check" for="grant-to-org"><input type="radio" name="target" id="grant-to-org" value="org" checked> An existing organisation</label>
        <label class="check" for="grant-to-email"><input type="radio" name="target" id="grant-to-email" value="email"> Someone new, by email</label>
      </fieldset>
      <div id="grant-org-fields">
        ${
          isAdmin
            ? `<label for="grant-org">Organisation</label>
        <select class="input" id="grant-org" name="org_id" aria-describedby="grant-org-error"><option value="">Choose an organisation</option></select>`
            : `<label for="grant-org">Organisation ID</label>
        <input class="input mono" id="grant-org" name="org_id" spellcheck="false" autocomplete="off" placeholder="o_…" aria-describedby="grant-org-hint grant-org-error">
        <p class="hint" id="grant-org-hint">Listing organisations needs the support role, so enter the id. It's checked when you grant.</p>`
        }
        <p class="field-error" id="grant-org-error"></p>
      </div>
      <div id="grant-email-fields" hidden>
        <label for="grant-email">Email</label>
        <input class="input" id="grant-email" name="email" type="email" autocomplete="off" maxlength="254" aria-describedby="grant-email-error">
        <p class="field-error" id="grant-email-error"></p>
        <label for="grant-new-org">New organisation's name</label>
        <input class="input" id="grant-new-org" name="new_org_name" maxlength="80" aria-describedby="grant-new-org-hint grant-new-org-error">
        <p class="hint" id="grant-new-org-hint">You get a link to send them. Whoever opens it owns the new organisation, with these seats already on it.</p>
        <p class="field-error" id="grant-new-org-error"></p>
      </div>
      <div class="two">
        <div><label for="grant-product">Product</label>
        <select class="input" id="grant-product" name="product"><option value="pro">Pro</option><option value="edge">Edge</option><option value="volt">Volt</option></select></div>
        <div><label for="grant-quantity">Seats</label>
        <input class="input" id="grant-quantity" name="quantity" type="number" inputmode="numeric" min="1" max="1000" value="1" aria-describedby="grant-quantity-hint grant-quantity-error">
        <p class="hint" id="grant-quantity-hint"></p>
        <p class="field-error" id="grant-quantity-error"></p></div>
      </div>
      <div class="two">
        <div><label for="grant-starts">Starts <span class="muted">(optional)</span></label>
        <input class="input" id="grant-starts" name="starts_at" type="datetime-local" aria-describedby="grant-dates-hint"></div>
        <div><label for="grant-ends">Ends <span class="muted">(optional)</span></label>
        <input class="input" id="grant-ends" name="ends_at" type="datetime-local" aria-describedby="grant-dates-hint grant-dates-error"></div>
      </div>
      <p class="hint" id="grant-dates-hint">Empty start means now. Empty end means it doesn't end. Your local time.</p>
      <p class="field-error" id="grant-dates-error"></p>
      <label for="grant-note">Note</label>
      <input class="input" id="grant-note" name="note" maxlength="500" aria-describedby="grant-note-hint grant-note-error" required>
      <p class="hint" id="grant-note-hint">Why, for the record. For example "Beta partner, free until launch".</p>
      <p class="field-error" id="grant-note-error"></p>
      <p class="grant-summary" id="grant-summary" aria-live="polite"></p>
      <div class="flash" id="grant-form-msg"></div>
      <div class="actions"><button class="btn btn-primary" type="submit">Grant seats</button></div>
    </form>
  </details>
  <div id="grant-secret"></div>`;
}

export async function platformPage(ctx: Ctx): Promise<Response> {
  const s = await pageSession(ctx);
  if (s instanceof Response) return s;
  const isAdmin = s.platform_roles.includes("platform_admin");
  const isGranter = s.platform_roles.includes("licence_granter");
  const acting = await actingOrg(ctx.env.DB, s);
  if (!isAdmin && !isGranter) {
    return html(shell("Page not found · CoreVideo", notFound(), { session: s, acting }), 404);
  }
  const sections: { id: string; label: string; body: string }[] = [];
  if (isAdmin) {
    sections.push({
      id: "orgs",
      label: "Organisations",
      body: `<p class="lede-sm">Every organisation, oldest first. Act as one to see and change what its admins can.</p>
  <div class="flash" id="orgs-msg"></div>
  <ul class="recs" id="orgs-list" aria-label="Organisations"><li class="rec rec-empty loading">Loading organisations…</li></ul>`,
    });
  }
  sections.push({
    id: "grants",
    label: "Grants",
    body: `${isGranter ? grantForm(isAdmin) : `<p class="lede-sm">Only a licence granter can grant or end seats.</p>`}
  <div class="flash" id="grants-msg"></div>
  ${
    isAdmin
      ? `<ul class="recs" id="grants-list" aria-label="Grants"><li class="rec rec-empty loading">Loading grants…</li></ul>`
      : notice("info", "<p>Listing grants needs the support role. A grant you make is confirmed here.</p>")
  }`,
  });
  const nav = sections.map((x, i) => `<li><a href="#${x.id}"${i === 0 ? ' aria-current="page"' : ""}>${e(x.label)}</a></li>`).join("");
  const body = `<div class="console-head">
  <h1>Platform</h1>
  <p class="role-line">${e([isAdmin ? "Support" : "", isGranter ? "Licence granter" : ""].filter(Boolean).join(" · "))}</p>
</div>
<div class="console">
  <nav class="secnav" aria-label="Platform sections"><ul>${nav}</ul></nav>
  <div class="sections">
${sections
  .map(
    (x, i) => `<section class="sec" id="${x.id}" aria-labelledby="${x.id}-title"${i === 0 ? "" : " hidden"}>
  <h2 id="${x.id}-title" tabindex="-1">${e(x.label)}</h2>
  ${x.body}
</section>`,
  )
  .join("\n")}
  </div>
</div>
${LIVE}`;
  return html(
    shell("Platform · CoreVideo", body, {
      session: s,
      acting,
      width: "wide",
      scripts: ["/platform.js"],
      data: { admin: isAdmin ? "1" : "0", granter: isGranter ? "1" : "0", "acting-org": acting?.name ?? "" },
    }),
  );
}
