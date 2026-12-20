// The console's page shell (R3 pages and the sign-in outcome pages). Server-rendered HTML; the
// behaviour is in same-origin modules in public/ (the CSP allows no inline script or style).
// Every dynamic value goes through escapeHtml. Look: the corevideo.io family (public/manage.css).

import { getSession, type SessionCtx } from "../auth/session";
import { resolveOrg } from "../orgs/guards";
import { escapeHtml as e, html, redirect } from "../lib/http";
import type { Ctx } from "../router";
import { providerConfigured } from "../auth/providers";

/** The CoreVideo Multiview mark (as on corevideo.io): a monitor split 2x2, top-right tile live. */
export const MARK =
  '<svg class="mark" viewBox="0 0 32 24" width="28" height="21" fill="none" aria-hidden="true" focusable="false">' +
  '<rect x="1" y="1" width="30" height="22" rx="4" stroke="currentColor" stroke-width="1.6"/>' +
  '<line x1="16" y1="2" x2="16" y2="22" stroke="currentColor" stroke-width="1.2" opacity=".45"/>' +
  '<line x1="2" y1="12" x2="30" y2="12" stroke="currentColor" stroke-width="1.2" opacity=".45"/>' +
  '<rect x="17.4" y="2.6" width="12.8" height="8.6" rx="1.6" fill="#22c86e"/></svg>';

const FAVICON =
  "data:image/svg+xml,%3Csvg xmlns=%27http://www.w3.org/2000/svg%27 viewBox=%270 0 32 24%27%3E%3Crect x=%271%27 y=%271%27 width=%2730%27 height=%2722%27 rx=%274%27 fill=%27%230a0b0c%27 stroke=%27%23e9edef%27 stroke-width=%271.6%27/%3E%3Crect x=%2717.4%27 y=%272.6%27 width=%2712.8%27 height=%278.6%27 rx=%271.6%27 fill=%27%2322c86e%27/%3E%3C/svg%3E";

/** Provider marks, drawn as the providers publish them (their sign-in button guidelines). */
export const GOOGLE_G =
  '<svg class="pmark" viewBox="0 0 48 48" width="20" height="20" aria-hidden="true" focusable="false">' +
  '<path fill="#EA4335" d="M24 9.5c3.54 0 6.71 1.22 9.21 3.6l6.85-6.85C35.9 2.38 30.47 0 24 0 14.62 0 6.51 5.38 2.56 13.22l7.98 6.19C12.43 13.72 17.74 9.5 24 9.5z"/>' +
  '<path fill="#4285F4" d="M46.98 24.55c0-1.57-.15-3.09-.38-4.55H24v9.02h12.94c-.58 2.96-2.26 5.48-4.78 7.18l7.73 6c4.51-4.18 7.09-10.36 7.09-17.65z"/>' +
  '<path fill="#FBBC05" d="M10.53 28.59c-.48-1.45-.76-2.99-.76-4.59s.27-3.14.76-4.59l-7.98-6.19C.92 16.46 0 20.12 0 24c0 3.88.92 7.54 2.56 10.78l7.97-6.19z"/>' +
  '<path fill="#34A853" d="M24 48c6.48 0 11.93-2.13 15.89-5.81l-7.73-6c-2.15 1.45-4.92 2.3-8.16 2.3-6.26 0-11.57-4.22-13.47-9.91l-7.98 6.19C6.51 42.62 14.62 48 24 48z"/>' +
  "</svg>";

export const MICROSOFT_MARK =
  '<svg class="pmark" viewBox="0 0 21 21" width="20" height="20" aria-hidden="true" focusable="false">' +
  '<rect x="1" y="1" width="9" height="9" fill="#f25022"/><rect x="11" y="1" width="9" height="9" fill="#7fba00"/>' +
  '<rect x="1" y="11" width="9" height="9" fill="#00a4ef"/><rect x="11" y="11" width="9" height="9" fill="#ffb900"/></svg>';

/** Status icons: one 1.75 stroke family, inheriting the notice's colour. */
const ICON_PATHS: Record<Tone, string> = {
  info: '<circle cx="12" cy="12" r="9"/><path d="M12 11v5"/><path d="M12 8h.01"/>',
  warn: '<path d="M10.3 3.9 2.4 17.6A2 2 0 0 0 4.1 20.6h15.8a2 2 0 0 0 1.7-3L13.7 3.9a2 2 0 0 0-3.4 0z"/><path d="M12 9v4"/><path d="M12 17h.01"/>',
  error: '<circle cx="12" cy="12" r="9"/><path d="m15 9-6 6"/><path d="m9 9 6 6"/>',
  ok: '<circle cx="12" cy="12" r="9"/><path d="m8 12.5 2.8 2.8L16 10"/>',
};

export type Tone = "info" | "warn" | "error" | "ok";

export function icon(tone: Tone): string {
  return `<svg class="icon" viewBox="0 0 24 24" width="20" height="20" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true" focusable="false">${ICON_PATHS[tone]}</svg>`;
}

/** A server-rendered notice (the scripts build the same markup with DOM calls). */
export function notice(tone: Tone, body: string, opts: { role?: "alert" | "status" } = {}): string {
  return `<div class="notice ${tone}"${opts.role ? ` role="${opts.role}"` : ""}>${icon(tone)}<div>${body}</div></div>`;
}

export type ShellOpts = {
  /** The signed-in session: the header shows who and Sign out, and the page gets the CSRF meta. */
  session?: SessionCtx | null;
  /** Module scripts loaded at the end of <body> (same-origin paths). */
  scripts?: string[];
  /** Classic scripts loaded in <head>, before the body paints (same-origin paths). */
  headScripts?: string[];
  /** Data attributes on <main> for the scripts (`data-${k}`), escaped. */
  data?: Record<string, string>;
  /** "narrow" for task pages (default), "prose" for privacy and terms, "wide" for the consoles. */
  width?: "narrow" | "prose" | "wide";
  /** The org a platform admin is acting for: every page shows the "Acting as" bar with Stop. */
  acting?: { name: string } | null;
  /** The organisation switcher in the header (/org): the current org and the others to open (R8). */
  switcher?: { current: { id: string; name: string } | null; orgs: { id: string; name: string }[] } | null;
};

/** Shown beside an email that is only a claim (`email_verified: false`; Microsoft never verifies). */
export const UNVERIFIED_TAG = '<span class="tag tag-unverified">not verified</span>';

/** An email with its "not verified" tag when it is only a claim. */
export function emailHtml(email: string | null, verified: boolean): string {
  if (!email) return "";
  return `<span class="email">${e(email)}</span>${verified ? "" : ` ${UNVERIFIED_TAG}`}`;
}

/** The org a platform admin is acting for, or null (the session's current org in acting mode). */
export async function actingOrg(db: D1Database, s: SessionCtx | null | undefined): Promise<{ name: string } | null> {
  if (!s || !s.acting || !s.current_org) return null;
  const org = await resolveOrg(db, s);
  return org?.acting ? { name: org.name } : null;
}

function switcherHtml(sw: NonNullable<ShellOpts["switcher"]>): string {
  const others = sw.orgs.filter((o) => o.id !== sw.current?.id);
  return `<form class="org-switch" id="org-switch">
    <label class="sr-only" for="org-switch-pick">Organisation</label>
    <select class="input input-small" id="org-switch-pick" name="org_id"${others.length ? "" : " disabled"}>
      ${sw.current ? `<option value="" selected>${e(sw.current.name)}</option>` : `<option value="" selected>Choose an organisation</option>`}
      ${others.map((o) => `<option value="${e(o.id)}">${e(o.name)}</option>`).join("")}
    </select>
    <button class="btn btn-quiet btn-small" type="submit"${others.length ? "" : " hidden"}>Switch</button>
  </form>`;
}

function actingBar(acting: { name: string }): string {
  return `<div class="acting-bar" role="region" aria-label="Support access">
  <div class="acting-in">${icon("warn")}<p>Acting as <strong>${e(acting.name)}</strong> <span class="acting-sub">as CoreVideo support</span><span class="acting-short">(support)</span></p>
  <form id="stop-acting"><button class="btn btn-quiet btn-small" type="submit">Stop acting</button></form></div>
  <div class="flash acting-msg" id="acting-msg"></div>
</div>`;
}

function header(session: SessionCtx | null | undefined, switcher: ShellOpts["switcher"]): string {
  const who = session
    ? `<div class="who">
      <span class="who-id"><span class="who-name">${e(session.person.name || session.person.email || "Signed in")}</span>${
        session.person.email ? `<span class="who-email">${emailHtml(session.person.email, session.person.email_verified)}</span>` : ""
      }</span>
      <form method="post" action="/auth/logout"><input type="hidden" name="csrf" value="${e(session.csrf)}"><button class="btn btn-quiet btn-small" type="submit">Sign out</button></form>
    </div>`
    : "";
  return `<header class="top${switcher ? " has-switch" : ""}">
  <a class="brand" href="/">${MARK}<span>CoreVideo</span><span class="brand-sub">Manage</span></a>
  ${switcher ? switcherHtml(switcher) : ""}
  ${who}
</header>`;
}

export function shell(title: string, body: string, opts: ShellOpts = {}): string {
  const data = Object.entries(opts.data ?? {})
    .map(([k, v]) => ` data-${k}="${e(v)}"`)
    .join("");
  return `<!doctype html>
<html lang="en"${opts.acting ? ' class="is-acting"' : ""}>
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="color-scheme" content="light dark">
<meta name="referrer" content="no-referrer">
<title>${e(title)}</title>
<link rel="icon" href="${FAVICON}">
<link rel="preload" href="/fonts/SpaceGrotesk-var.woff2" as="font" type="font/woff2" crossorigin>
<link rel="stylesheet" href="/manage.css">
${opts.session ? `<meta name="csrf-token" content="${e(opts.session.csrf)}">` : ""}
${(opts.headScripts ?? []).map((s) => `<script src="${e(s)}"></script>`).join("\n")}
</head>
<body>
<a class="skip" href="#main">Skip to content</a>
${header(opts.session, opts.switcher)}
${opts.acting ? actingBar(opts.acting) : ""}
<main id="main" class="main ${opts.width ?? "narrow"}"${data}>
${body}
</main>
<footer class="foot"><a href="/privacy">Privacy</a><a href="/terms">Terms</a><a href="https://corevideo.io">corevideo.io</a></footer>
${[...(opts.acting ? ["/acting.js"] : []), ...(opts.switcher ? ["/org-switch.js"] : []), ...(opts.scripts ?? [])].map((s) => `<script type="module" src="${e(s)}"></script>`).join("\n")}
</body>
</html>`;
}

/**
 * SUPPORT_CONTACT (wrangler var): a "mailto:" or "https:" URL, else null (unset). Anything else,
 * including "javascript:" or "http:", is treated as unset, so the pages never link to it.
 */
export function validContact(raw: string | undefined | null): string | null {
  const v = (raw ?? "").trim();
  if (!v || v.length > 300 || /[\s"'<>`\\]/.test(v)) return null;
  if (/^mailto:[^@/?#]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}$/i.test(v)) return v;
  let u: URL;
  try {
    u = new URL(v);
  } catch {
    return null;
  }
  return u.protocol === "https:" && u.hostname.includes(".") && !u.username && !u.password ? u.href : null;
}

export function supportContact(env: Env): string | null {
  return validContact(env.SUPPORT_CONTACT);
}

/**
 * The page's screen-reader live region. Visible feedback is rendered next to the control that
 * caused it (the scripts); this region repeats it for assistive technology.
 */
export const LIVE = `<div class="sr-only" id="status" role="status" aria-live="polite"></div>`;

/** A one-message page (sign-in outcomes, errors). No script. */
export function messagePage(title: string, message: string, action: { href: string; label: string }, status: number, headers: HeadersInit = {}): Response {
  const body = `<section class="panel" aria-labelledby="msg-title">
  <h1 id="msg-title">${e(title)}</h1>
  <p class="lede">${e(message)}</p>
  <p><a class="btn btn-primary" href="${e(action.href)}">${e(action.label)}</a></p>
</section>`;
  return html(shell(`${title} · CoreVideo`, body), status, headers);
}

/**
 * The session for a page that needs one, or the redirect to `/` with `next` (this path and query,
 * which R4 later checks with safeNext).
 */
export async function pageSession(ctx: Ctx): Promise<SessionCtx | Response> {
  const s = await getSession(ctx);
  if (s) return s;
  return redirect(`/?next=${encodeURIComponent(ctx.url.pathname + ctx.url.search)}`, 303);
}

/** "Continue with Google / Microsoft" links, carrying `next` when there is one, for the providers that
 * are configured: a provider without a real client id or secret is left out rather than offered and
 * refused. None configured: a plain notice. */
export function providerButtons(next: string | null, env: Env): string {
  const q = next && next !== "/" ? `?next=${encodeURIComponent(next)}` : "";
  const buttons = [
    providerConfigured(env, "google") ? `<a class="btn btn-provider" href="/auth/google/login${e(q)}">${GOOGLE_G}<span>Continue with Google</span></a>` : "",
    providerConfigured(env, "microsoft") ? `<a class="btn btn-provider" href="/auth/microsoft/login${e(q)}">${MICROSOFT_MARK}<span>Continue with Microsoft</span></a>` : "",
  ].filter(Boolean);
  if (buttons.length === 0) return notice("info", "Sign-in isn't available yet. Please try again later.", { role: "status" });
  return `<div class="providers">
    ${buttons.join("\n    ")}
  </div>`;
}
