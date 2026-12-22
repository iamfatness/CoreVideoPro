// R3 `/`: signed out, the sign-in page (Google or Microsoft, nothing else). Signed in, `next` is
// followed (same-origin paths only, safeNext), else the person's organisations: open one, activate
// a machine, or join or create another. With no organisation at all, /welcome.

import { getSession, siteOrigin, type SessionCtx } from "../auth/session";
import { safeNext } from "../auth/routes";
import { escapeHtml as e, html, redirect } from "../lib/http";
import { resolveOrg } from "../orgs/guards";
import type { Ctx } from "../router";
import { prefillCode } from "./activate";
import { LIVE, notice, providerButtons, shell } from "./layout";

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

/** The user code inside `next` when it is /activate?code=..., else "". */
function codeInNext(next: string | null): string {
  if (!next || !next.startsWith("/activate")) return "";
  try {
    return prefillCode(new URL(next, "https://x.invalid").searchParams.get("code"));
  } catch {
    return "";
  }
}

function signInPage(next: string | null, env: Env): string {
  const activating = next !== null && (next === "/activate" || next.startsWith("/activate?"));
  const code = codeInNext(next);
  const heading = activating ? "Sign in to approve your machine" : "Sign in to CoreVideo";
  const lede = activating
    ? code
      ? `Code <span class="mono code-chip">${e(code)}</span> is waiting. Sign in with the account you use for CoreVideo, then approve it.`
      : "Sign in with the account you use for CoreVideo, then enter the code from the machine."
    : "Manage your organisation, its people and the machines that run your shows.";
  return shell(
    "Sign in · CoreVideo",
    `<section class="panel signin" aria-labelledby="signin-title">
  <h1 id="signin-title">${heading}</h1>
  <p class="lede">${lede}</p>
  ${providerButtons(next, env)}
  <p class="fine">New here? Signing in creates your account. You can then join an organisation or start one.</p>
</section>`,
    // A first-time person goes through /welcome before /activate; the code waits in this tab.
    code ? { scripts: ["/signin.js"], data: { code } } : {},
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
          ? `<span class="pill pill-off">Current</span>`
          : `<form class="open-org" data-org="${e(o.id)}"><button class="btn btn-quiet btn-small" type="submit">${acting ? "Stop acting and switch" : "Switch to"}<span class="sr-only"> ${acting ? "to " : ""}${e(o.name)}</span></button></form>`
      }
    </li>`;
    })
    .join("");
  const actingNotice = acting
    ? notice("info", `<p>You can see and change what an admin of ${e(acting.name)} can, except approving machines, making enrolment tokens and seeing the join code.</p>`)
    : "";
  const lead = acting ? `Acting for ${e(acting.name)}` : current ? e(current.name) : "Choose an organisation";
  const sub = acting ? "" : current ? `<p class="lede">You're working in this organisation.${orgs.length > 1 ? " Switch below." : ""}</p>` : `<p class="lede">Switch to one of your organisations below.</p>`;
  return shell(
    "CoreVideo",
    `<h1>${lead}</h1>
${sub}
${actingNotice}
<div class="home-actions">
  ${current ? `<a class="btn btn-primary" href="/org">Open ${e(current.name)}</a><a class="btn btn-quiet" href="/activate">Activate a machine</a>` : `<a class="btn btn-primary" href="/activate">Activate a machine</a>`}
  ${s.platform_roles.length ? `<a href="/platform">Platform console</a>` : ""}
  <a href="/welcome">Join or create an organisation</a>
</div>
${
  orgs.length
    ? `<section class="panel" aria-labelledby="orgs-title">
  <h2 id="orgs-title">Your organisations</h2>
  <div class="flash" id="orgs-msg"></div>
  <ul class="rows">${rows}</ul>
</section>`
    : ""
}
${LIVE}`,
    { session: s, acting: acting ? { name: acting.name } : null, scripts: ["/home.js"] },
  );
}

export async function rootPage(ctx: Ctx): Promise<Response> {
  const origin = siteOrigin(ctx.req, ctx.env);
  const raw = ctx.url.searchParams.get("next");
  const next = raw === null ? null : safeNext(raw, origin);
  const s = await getSession(ctx);
  if (!s) return html(signInPage(next === "/" ? null : next, ctx.env));
  if (next && next !== "/") return redirect(next, 303);
  const orgs = await myOrgs(ctx.env.DB, s.person.id);
  if (orgs.length === 0 && !s.current_org) return redirect("/welcome", 303);
  return html(await homePage(ctx, s, orgs));
}
