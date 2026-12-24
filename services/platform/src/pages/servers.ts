// R3 `/platform/servers` (session): the CoreVideo Connect Servers page (Connect spec 5), for platform
// admins only. Anyone else gets the same 404 page as an unknown show or /platform without a role.
// servers.js loads R64 and renders it with textContent only; actions go through R65 and R66.

import { html } from "../lib/http";
import type { Ctx } from "../router";
import { notFoundBody } from "./connectShow";
import { actingOrg, LIVE, pageSession, shell } from "./layout";

const SECTIONS = [
  { id: "nodes", label: "Nodes" },
  { id: "fleet", label: "Fleet" },
  { id: "alerts", label: "Alerts" },
];

export function serversBody(): string {
  const nav = SECTIONS.map((x, i) => `<li><a href="#${x.id}"${i === 0 ? ' aria-current="page"' : ""}>${x.label}<span class="count" id="${x.id}-count" hidden></span></a></li>`).join("");
  const sections = SECTIONS.map(
    (x, i) => `<section class="sec" id="${x.id}" aria-labelledby="${x.id}-title"${i === 0 ? "" : " hidden"}>
  <h2 id="${x.id}-title" tabindex="-1">${x.label}</h2>
  <div class="flash" id="${x.id}-msg"></div>
  <div id="${x.id}-body"><p class="loading">Loading…</p></div>
</section>`,
  ).join("\n");
  return `<div class="console-head">
  <p class="crumb"><a href="/platform">Platform</a></p>
  <h1>Connect servers</h1>
  <p class="role-line" id="fleet-line"></p>
</div>
<div class="console">
  <nav class="secnav" aria-label="Servers sections"><ul>${nav}</ul></nav>
  <div class="sections">
${sections}
  </div>
</div>
${LIVE}`;
}

export async function serversPage(ctx: Ctx): Promise<Response> {
  const s = await pageSession(ctx);
  if (s instanceof Response) return s;
  const acting = await actingOrg(ctx.env.DB, s);
  if (!s.platform_roles.includes("platform_admin")) return html(shell("Page not found · CoreVideo", notFoundBody(), { session: s, acting }), 404);
  return html(shell("Connect servers · CoreVideo", serversBody(), { session: s, acting, width: "wide", scripts: ["/servers.js"] }));
}
