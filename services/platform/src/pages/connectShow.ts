// R3 `/org/shows/:id/connect` (session): a show's CoreVideo Connect intercom, for the org's owners
// and admins (and a platform admin acting for the org). Members, an unknown or malformed show id
// and another organisation's show all get the same 404 page as /platform without a role, so the
// page confirms nothing. The server renders the frame (show name, slug, section nav); connect-show.js
// loads R52 and renders every value with textContent only, and writes through R53-R63.

import { escapeHtml as e, html } from "../lib/http";
import { resolveOrg } from "../orgs/guards";
import type { Ctx } from "../router";
import { showInOrg } from "../shows/shows";
import { actingOrg, LIVE, pageSession, shell } from "./layout";

/** The same not-found page /platform answers to a person without a platform role. */
export function notFoundBody(): string {
  return `<section class="panel" aria-labelledby="nf-title">
  <h1 id="nf-title">Page not found</h1>
  <p class="lede">There's nothing here.</p>
  <p><a class="btn btn-primary" href="/">Go to your organisations</a></p>
</section>`;
}

export const CONNECT_SECTIONS: { id: string; label: string }[] = [
  { id: "settings", label: "Settings" },
  { id: "crew", label: "Crew" },
  { id: "channels", label: "Channels" },
  { id: "roles", label: "Roles" },
  { id: "guests", label: "Guests" },
  { id: "feeds", label: "Feeds" },
  { id: "ifbs", label: "IFB" },
];

/** The page frame: head, nav and one empty section per area (connect-show.js fills them). */
export function connectShowBody(show: { name: string; slug: string; archived: boolean }): string {
  const nav = CONNECT_SECTIONS.map(
    (x, i) => `<li${i === 0 ? "" : ' class="needs-enabled"'}><a href="#${x.id}"${i === 0 ? ' aria-current="page"' : ""}>${e(x.label)}</a></li>`,
  ).join("");
  const sections = CONNECT_SECTIONS.map(
    (x, i) => `<section class="sec" id="${x.id}" aria-labelledby="${x.id}-title"${i === 0 ? "" : " hidden"}>
  <h2 id="${x.id}-title" tabindex="-1">${e(x.label)}</h2>
  <div class="flash" id="${x.id}-msg"></div>
  <div id="${x.id}-body"><p class="loading">Loading…</p></div>
</section>`,
  ).join("\n");
  return `<div class="console-head">
  <p class="crumb"><a href="/org#shows">Shows</a></p>
  <h1>${e(show.name)}</h1>
  <p class="role-line" id="live-line"><span>Intercom</span>${show.archived ? ' <span class="pill pill-off">Archived</span>' : ""}</p>
</div>
<div class="console console-top">
  <nav class="secnav" aria-label="Intercom sections"><ul>${nav}</ul></nav>
  <div class="sections">
${sections}
  </div>
</div>
${LIVE}`;
}

export async function connectShowPage(ctx: Ctx): Promise<Response> {
  const s = await pageSession(ctx);
  if (s instanceof Response) return s;
  const db = ctx.env.DB;
  const org = await resolveOrg(db, s);
  const acting = org?.acting ? { name: org.name } : await actingOrg(db, s);
  const show = org && org.role !== "member" ? await showInOrg(db, org.id, ctx.params.id) : null;
  if (!org || !show) return html(shell("Page not found · CoreVideo", notFoundBody(), { session: s, acting }), 404);
  return html(
    shell(`${show.name} · Intercom · CoreVideo`, connectShowBody({ name: show.name, slug: show.slug, archived: show.archived === 1 }), {
      session: s,
      acting,
      width: "wide",
      scripts: ["/connect-show.js"],
      data: { show: show.id, slug: show.slug, acting: org.acting ? "1" : "0", me: s.person.id },
    }),
  );
}
