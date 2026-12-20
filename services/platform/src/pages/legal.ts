// R3 `/privacy` and `/terms` (public). Adapted from the remote gateway's pages for this service.
// Google's consent screen links to both, so they must stay reachable signed out.

import { getSession } from "../auth/session";
import { escapeHtml as e, html } from "../lib/http";
import type { Ctx } from "../router";
import { shell, supportContact, actingOrg } from "./layout";

const UPDATED = "20 December 2026";

function legal(title: string, intro: string, sections: [string, string][]): string {
  return `<article class="legal">
  <h1>${e(title)}</h1>
  <p class="lede">${intro}</p>
  <p class="muted">Last updated ${UPDATED}.</p>
  ${sections.map(([h, body]) => `<h2>${e(h)}</h2>\n${body}`).join("\n")}
</article>`;
}

const INTRO =
  "CoreVideo Manage (manage.corevideo.io) is where people sign in to CoreVideo, belong to organisations, and approve the machines that run CoreVideo apps.";

/** How to ask for account deletion: SUPPORT_CONTACT when set, else who can ask (no address is claimed). */
function deletionLine(contact: string | null): string {
  // Unset: no address is claimed. The people who can ask are named instead.
  if (!contact) return "To delete your account, ask the owner of your organisation or your contact at CoreVideo to request it.";
  const label = contact.startsWith("mailto:") ? contact.slice("mailto:".length) : contact;
  return `To delete your account, ${contact.startsWith("mailto:") ? "email" : "contact us at"} <a href="${e(contact)}">${e(label)}</a>.`;
}

export function privacyBody(contact: string | null = null): string {
  return legal("Privacy", INTRO, [
    [
      "What we store",
      `<ul>
  <li><strong>Your sign-in identity.</strong> With Google: Google's account identifier, your email address, whether Google has verified it, and your name. With Microsoft: your account's tenant and object identifiers, your email address or username, and your name. We ask only for the <code>openid email profile</code> scopes. We never receive your password, contacts, files or anything else in your account.</li>
  <li><strong>Organisations.</strong> Organisation names, your role in each, which products and shows you may use, invites (the email address if one was given), and join requests.</li>
  <li><strong>Sessions.</strong> A random session identifier in a cookie, when it started and when it was last used. A session ends after 12 hours idle, after 7 days, or when you sign out.</li>
  <li><strong>Machines.</strong> For each machine signed in to an organisation: its name, operating system, product, whether it is a venue or cloud machine, its show, who signed it in, when it was last seen, its public key fingerprint, and its seat. Machine credentials are stored only as one-way hashes.</li>
  <li><strong>An audit log</strong> for each organisation: sign-ins, and changes to the organisation, its people, invites, shows, machines and seats. Each entry records who, what and when. It never holds passwords, tokens, codes or invite links.</li>
</ul>`,
    ],
    [
      "Who sees it",
      `<ul>
  <li>The admins of an organisation see the name and email address of its members and of anyone asking to join it, and its machines and audit log.</li>
  <li>CoreVideo support can view an organisation to help it. Every change support makes is recorded in that organisation's audit log.</li>
  <li>We do not sell or share your information. There is no advertising, analytics or third-party tracking. The only cookies are the ones sign-in needs.</li>
</ul>`,
    ],
    [
      "Where it is kept",
      `<p>On Cloudflare (Workers and D1), which runs this service. Signing in goes through Google or Microsoft, under their own privacy policies.</p>`,
    ],
    [
      "Removing your data",
      `<p>An admin can remove you from their organisation at any time. ${deletionLine(contact)} Audit entries are kept for the organisation's records.</p>`,
    ],
  ]);
}

export function termsBody(): string {
  return legal("Terms of use", INTRO, [
    [
      "Your account and organisation",
      `<p>Anyone with a Google or Microsoft account can sign in. An organisation's owners and admins decide who joins it and what each person can do. Keep invite links and join codes private: an invite link joins whoever opens it first.</p>`,
    ],
    [
      "Machines and seats",
      `<p>Approving a machine signs it in to your organisation and gives it a seat when one is free. With no free seat it runs as a trial, with a CoreVideo watermark on its outputs, until a seat is free. Signing a machine out, or releasing it here, frees its seat at once.</p>`,
    ],
    [
      "Fair use",
      `<p>Do not try to reach another organisation's data, get around seats or the trial watermark, or overload the service. We may suspend accounts or organisations that do.</p>`,
    ],
    [
      "No guarantee",
      `<p>The service is provided as is, without warranty. A signed-in machine keeps running on its licence when this service can't be reached, but we can't promise the service is always available.</p>`,
    ],
    [
      "Changes",
      `<p>These terms may change; the date above shows the latest version. Admins may change or remove your access to their organisation at any time.</p>`,
    ],
  ]);
}

export async function privacyPage(ctx: Ctx): Promise<Response> {
  const s = await getSession(ctx);
  return html(shell("Privacy · CoreVideo", privacyBody(supportContact(ctx.env)), { session: s, acting: await actingOrg(ctx.env.DB, s), width: "prose" }));
}

export async function termsPage(ctx: Ctx): Promise<Response> {
  const s = await getSession(ctx);
  return html(shell("Terms of use · CoreVideo", termsBody(), { session: s, acting: await actingOrg(ctx.env.DB, s), width: "prose" }));
}
