// R3 `/`: signed out, the sign-in page (Google or Microsoft, nothing else). Signed in, `next` is
// followed (same-origin paths only, safeNext), else the person's organisations: open one, activate
// a machine, or join or create another. With no organisation at all, /welcome.

import { getSession, siteOrigin, type SessionCtx } from "../auth/session";
import { safeNext } from "../auth/routes";
import { escapeHtml as e, html, redirect } from "../lib/http";
import { resolveOrg } from "../orgs/guards";
import type { Ctx } from "../router";
import { notice, providerButtons, shell } from "./layout";

const ROLE_LABEL: Record<string, string> = { owner: "Owner", admin: "Admin", member: "Member" };

export type OrgRow = { id: string; name: string; org_role: string };

/** The person's active memberships in active organisations (R7 `orgs`). */
export async function myOrgs(db: D1Database, person_id: string): Promise<OrgRow[]> {
  const { results } = await db
    .prepare(
      "SELECT o.id AS id, o.name AS name, m.org_role AS org_role FROM memberships m JOIN orgs o ON o.id = m.org_id WHERE m.person_id = ? AND m.status = 'active' AND o.status = 'active' ORDER BY o.name, o.id",
    )
    .bind(person_id)
    .all<OrgRow>();
  return results;
}

function signInPage(next: string | null): string {
  return shell(
    "Sign in · CoreVideo",
    `<section class="panel signin" aria-labelledby="signin-title">
  <h1 id="signin-title">Sign in to CoreVideo</h1>
  <p class="lede">Manage your organisation, its people and the machines that run your shows.</p>
  ${providerButtons(next)}
  <p class="fine">New here? Signing in creates your account. You can then join an organisation or start one.</p>
</section>`,
  );
}

async function homePage(ctx: Ctx, s: SessionCtx, orgs: OrgRow[]): Promise<string> {
  const current = await resolveOrg(ctx.env.DB, s);
  const acting = current?.acting ? current : null;
  const rows = orgs
    .map((o) => {
      const isCurrent = !acting && current?.id === o.id;
      return `<li class="row">
      <div class="row-main"><span class="row-title">${e(o.name)}</span><span class="row-meta">${e(ROLE_LABEL[o.org_role] ?? o.org_role)}</span></div>
      ${
        isCurrent
          ? `<span class="pill pill-live">Open now</span>`
          : `<form class="open-org" data-org="${e(o.id)}"><button class="btn btn-quiet btn-small" type="submit">Open<span class="sr-only"> ${e(o.name)}</span></button></form>`
      }
    </li>`;
    })
    .join("");
  const actingNotice = acting
    ? notice(
        "warn",
        `<p>You're acting for <strong>${e(acting.name)}</strong> as support. You can see and change what an admin can, but not approve machines.</p>
         <form id="stop-acting"><button class="btn btn-quiet btn-small" type="submit">Stop acting</button></form>`,
      )
    : "";
  const lead = acting
    ? `Acting for ${e(acting.name)}`
    : current
      ? `You're in ${e(current.name)}`
      : "Choose an organisation";
  return shell(
    "CoreVideo",
    `<h1>${lead}</h1>
${actingNotice}
<section class="panel" aria-labelledby="actions-title">
  <h2 id="actions-title" class="sr-only">Actions</h2>
  <a class="action" href="/activate">
    <span class="action-title">Activate a machine</span>
    <span class="action-text">Approve the code a CoreVideo app shows when it signs in.</span>
  </a>
  <a class="action" href="/welcome">
    <span class="action-title">Join or create an organisation</span>
    <span class="action-text">Use a join code or an invite link, or start a new organisation.</span>
  </a>
</section>
${
  orgs.length
    ? `<section class="panel" aria-labelledby="orgs-title">
  <h2 id="orgs-title">Your organisations</h2>
  <ul class="rows">${rows}</ul>
</section>`
    : ""
}
<div class="status" id="status" role="status" aria-live="polite"></div>`,
    { session: s, scripts: ["/home.js"] },
  );
}

export async function rootPage(ctx: Ctx): Promise<Response> {
  const origin = siteOrigin(ctx.req, ctx.env);
  const raw = ctx.url.searchParams.get("next");
  const next = raw === null ? null : safeNext(raw, origin);
  const s = await getSession(ctx);
  if (!s) return html(signInPage(next === "/" ? null : next));
  if (next && next !== "/") return redirect(next, 303);
  const orgs = await myOrgs(ctx.env.DB, s.person.id);
  if (orgs.length === 0 && !s.current_org) return redirect("/welcome", 303);
  return html(await homePage(ctx, s, orgs));
}
