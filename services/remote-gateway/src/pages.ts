// Server-rendered pages: landing (/), the sign-in outcomes, and the admin shell (/admin).
// No inline script anywhere (the CSP forbids it); the admin page's behaviour is /admin.js.
// Every dynamic value goes through escapeHtml.

import type { AccountView } from "./directory";
import { escapeHtml as e } from "./http";
import type { Role } from "./roles";

// CoreVideo's Multiview mark (public/logo.svg = the Studio header mark; public/favicon.svg = same badge), the same on every remote page.
const FAVICON = "/favicon.svg";

export const ROLE_LABEL: Record<Role, string> = { td: "TD", a1: "A1", a2: "A2", gfx: "GFX", producer: "Producer", eic: "EIC" };

function shell(title: string, body: string, opts: { head?: string; bodyClass?: string } = {}): string {
  return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="color-scheme" content="dark">
<title>${e(title)}</title>
<link rel="icon" href="${FAVICON}" type="image/svg+xml">
<link rel="stylesheet" href="/cvp.css">
<link rel="stylesheet" href="/app.css">
${opts.head ?? ""}
</head>
<body class="app ${opts.bodyClass ?? ""}">
${body}
<footer class="foot"><a href="/privacy">Privacy</a><a href="/terms">Terms</a></footer>
</body>
</html>`;
}

function topBar(right = ""): string {
  return `<header class="top"><a class="brand" href="/"><img class="logo" src="/logo.svg" alt="" width="28" height="28">CoreVideo <small>Remote</small></a><span class="sp"></span>${right}</header>`;
}

function signOutForm(csrf: string): string {
  return `<form method="post" action="/auth/logout" class="inline"><input type="hidden" name="csrf" value="${e(csrf)}"><button class="b" type="submit">Sign out</button></form>`;
}

function whoPill(account: AccountView): string {
  return `<span class="pill who"><b>${e(account.name || account.email)}</b><span class="hide-s">${e(account.email)}</span><span class="role-tag">${e(ROLE_LABEL[account.role])}</span></span>`;
}

export function signedOutPage(notice?: string): string {
  return shell(
    "CoreVideo Remote",
    `${topBar()}
<main class="center">
  <section class="card hero">
    <h1>CoreVideo Remote</h1>
    <p>Run a CoreVideo Pro show from your browser: TD, framing and audio.</p>
    ${notice ? `<p class="note">${e(notice)}</p>` : ""}
    <a class="b go big-b" href="/auth/login">Sign in with Google</a>
    <p class="fine">Only accounts your producer has added can sign in. Guests with an invite link can open it directly.</p>
  </section>
</main>`,
  );
}

export function deniedPage(): string {
  return shell(
    "Not authorized · CoreVideo Remote",
    `${topBar()}
<main class="center">
  <section class="card hero" role="alert">
    <h1>Not authorized</h1>
    <p>This Google account isn't authorized for CoreVideo Remote. Ask your producer to add it.</p>
    <a class="b" href="/auth/login">Use a different Google account</a>
  </section>
</main>`,
  );
}

export function messagePage(title: string, message: string, action: { href: string; label: string } = { href: "/", label: "Back" }): string {
  return shell(
    `${title} · CoreVideo Remote`,
    `${topBar()}
<main class="center">
  <section class="card hero" role="alert">
    <h1>${e(title)}</h1>
    <p>${e(message)}</p>
    <a class="b" href="${e(action.href)}">${e(action.label)}</a>
  </section>
</main>`,
  );
}

/** An invite link opened on a browser other than the device that claimed it. Label only (owner rule: no explanatory copy). */
export function inUsePage(): string {
  return shell(
    "In use on another device · CoreVideo Remote",
    `${topBar()}
<main class="center">
  <section class="card hero" role="alert">
    <h1>In use on another device</h1>
  </section>
</main>`,
  );
}

export type LandingShow ={ id: string; name: string; cvp: "up" | "down" | "unknown" };

/** Which remote pages an account opens, by role. */
export function pagesForRole(role: Role): { page: string; label: string; primary?: boolean; query?: Record<string, string> }[] {
  switch (role) {
    case "td":
      return [
        { page: "td", label: "Open TD", primary: true },
        { page: "frame", label: "Framing" },
      ];
    case "gfx":
      return [{ page: "td", label: "Open TD · graphics", primary: true }];
    case "a1":
    case "a2":
      return [{ page: "a1", label: role === "a1" ? "Open A1" : "Open A2", primary: true }];
    case "eic":
      return [
        { page: "td", label: "Open TD", primary: true },
        { page: "frame", label: "Framing" },
        { page: "a1", label: "Open A1" },
      ];
    case "producer":
      return [
        { page: "td", label: "Watch TD", primary: true },
        { page: "a1", label: "Watch audio" },
      ];
  }
}

export function pageHref(page: string, showId: string, extra: Record<string, string> = {}): string {
  return `/${page}?${new URLSearchParams({ show: showId, session: "1", ...extra })}`;
}

export function landingPage(account: AccountView, csrf: string, shows: LandingShow[]): string {
  const links = pagesForRole(account.role);
  const items = shows
    .map(
      (s) => `<li class="card show">
    <div class="show-head">
      <div><b class="show-name">${e(s.name)}</b><span class="mono dim">${e(s.id)}</span></div>
      <span class="pill link-state ${s.cvp === "up" ? "up" : "down"}"><span class="dot"></span>${s.cvp === "up" ? "CVP connected" : s.cvp === "down" ? "CVP offline" : "CVP unknown"}</span>
    </div>
    <div class="acts">${links
      .map((l) => `<a class="b ${l.primary ? "go" : ""}" href="${e(pageHref(l.page, s.id, l.query))}">${e(l.label)}</a>`)
      .join("")}</div>
  </li>`,
    )
    .join("\n");
  return shell(
    "Your shows · CoreVideo Remote",
    `${topBar(`${whoPill(account)}${account.admin ? '<a class="b" href="/admin">Admin</a>' : ""}${signOutForm(csrf)}`)}
<main class="wrap">
  <h1>Your shows</h1>
  <p class="dim">You are signed in as ${e(ROLE_LABEL[account.role])}${account.admin ? " and an admin" : ""}.</p>
  ${
    shows.length
      ? `<ul class="shows">${items}</ul>`
      : `<section class="card empty"><p>No shows for you yet.</p><p class="dim">${
          account.admin ? 'Create one on the <a href="/admin#shows">admin page</a>.' : "Ask your producer to give you access to a show."
        }</p></section>`
  }
</main>`,
  );
}

export function adminPage(account: AccountView, csrf: string): string {
  return shell(
    "Admin · CoreVideo Remote",
    `${topBar(`${whoPill(account)}<a class="b" href="/">Shows</a>${signOutForm(csrf)}`)}
<nav class="nav tabs" aria-label="Admin sections">
  <a href="#people" data-tab="people">People</a>
  <a href="#shows" data-tab="shows">Shows</a>
  <a href="#invites" data-tab="invites">Invites</a>
  <a href="#audit" data-tab="audit">Audit log</a>
</nav>
<main class="wrap admin" id="admin" data-me="${e(account.id)}">
  <section id="tab-people" class="tab" hidden>
    <form class="card form" id="addPerson">
      <h2>Add a person</h2>
      <div class="grid">
        <label>Google email<input name="email" type="email" required autocomplete="off" placeholder="name@gmail.com"></label>
        <label>Role<select name="role" required>${roleOptions()}</select></label>
        <label class="wide">Shows <small>(blank = every show)</small><input name="shows" placeholder="friday-show, office-hours"></label>
        <label class="check"><input type="checkbox" name="admin"> Admin</label>
      </div>
      <button class="b go" type="submit">Add person</button>
    </form>
    <div class="list" id="people" aria-live="polite"></div>
  </section>
  <section id="tab-shows" class="tab" hidden>
    <form class="card form" id="addShow">
      <h2>Create a show</h2>
      <div class="grid">
        <label>Show id<input name="id" required pattern="[A-Za-z0-9_\\-]{3,64}" placeholder="friday-show" autocomplete="off"></label>
        <label>Name<input name="name" placeholder="Friday Show"></label>
      </div>
      <button class="b go" type="submit">Create show</button>
    </form>
    <div id="secretBox" class="card secret" hidden role="alert"></div>
    <div class="list" id="shows" aria-live="polite"></div>
  </section>
  <section id="tab-invites" class="tab" hidden>
    <form class="card form" id="addInvite">
      <h2>Invite a guest</h2>
      <p class="dim">One-off link for someone without an account. It expires and you can revoke it.</p>
      <div class="grid">
        <label>Show<select name="showId" required id="inviteShow"></select></label>
        <label>Role<select name="role" required>${roleOptions()}</select></label>
        <label>Name<input name="name" required maxlength="64" placeholder="Sam (A1)"></label>
        <label>Expires in<select name="ttlHours"><option value="12">12 hours</option><option value="24" selected>1 day</option><option value="72">3 days</option><option value="168">7 days</option><option value="720">30 days</option></select></label>
      </div>
      <button class="b go" type="submit">Create invite link</button>
    </form>
    <div id="inviteBox" class="card secret" hidden role="alert"></div>
    <div class="list" id="invites" aria-live="polite"></div>
  </section>
  <section id="tab-audit" class="tab" hidden>
    <div class="list" id="audit" aria-live="polite"></div>
    <button class="b" id="auditMore" hidden>Older entries</button>
  </section>
  <div class="notes" id="notes" aria-live="assertive"></div>
</main>
<script type="module" src="/admin.js"></script>`,
    { bodyClass: "admin-body", head: `<meta name="csrf-token" content="${e(csrf)}">` },
  );
}

function roleOptions(): string {
  return (Object.keys(ROLE_LABEL) as Role[]).map((r) => `<option value="${r}">${ROLE_LABEL[r]}</option>`).join("");
}

function legal(title: string, sections: [string, string][]): string {
  return shell(
    `${title} · CoreVideo Remote`,
    `${topBar()}
<main class="wrap legal">
  <h1>${e(title)}</h1>
  <p class="dim">CoreVideo Remote (remote.corevideo.io) lets an authorized production crew control a CoreVideo Pro show from a browser. Last updated 19 December 2026.</p>
  ${sections.map(([h, body]) => `<h2>${e(h)}</h2>${body}`).join("")}
</main>`,
  );
}

export function privacyPage(): string {
  return legal("Privacy", [
    [
      "What we store",
      `<ul>
    <li><b>Your Google account identity</b> when you sign in with Google: email address, display name and Google's account identifier (the OpenID "sub"). We ask Google only for the <span class="mono">openid email profile</span> scopes. We do not receive or store your Google password, contacts, files or anything else in your Google account.</li>
    <li><b>The access an admin gave you</b>: your role (TD, A1, A2, GFX or Producer), which shows you may open, and whether you are an admin.</li>
    <li><b>Sessions</b>: a random session identifier in a cookie, with the time it was created and last used. Sessions end after 12 hours idle or 7 days, or when you sign out.</li>
    <li><b>Invite device</b>: opening an invite link stores a random device identifier in a cookie, so the link works only in the browser that opened it first. The gateway keeps only a hash of it, with the time of that first use.</li>
    <li><b>An audit log</b> for the people who run the show: sign-ins (allowed or refused), admin changes, and which switcher commands were sent (the command name, who, which show and when; never the command's contents).</li>
    <li><b>Invite links</b> an admin creates for one-off guests: the guest's display name, role, show and expiry.</li>
  </ul>`,
    ],
    [
      "What we do not do",
      `<ul>
    <li>No advertising, analytics, tracking pixels or third-party trackers. The only cookies are the sign-in and invite device cookies this site needs to work.</li>
    <li>We do not sell or share your information. Your display name is shown to the rest of the crew and to the CoreVideo Pro show you connect to.</li>
  </ul>`,
    ],
    [
      "Where it is kept",
      `<p>On Cloudflare (Workers and Durable Objects), which runs this site. While you watch, the show's video and audio stream live to your browser through Cloudflare Realtime (WebRTC). They are forwarded, never recorded or stored by this site.</p>`,
    ],
    [
      "Removing your data",
      `<p>An admin can remove your account, which deletes your account record and sessions at once. Audit entries are kept for the show's records and are deleted oldest-first as the log grows. To ask for removal, contact the producer who invited you.</p>`,
    ],
  ]);
}

export function termsPage(): string {
  return legal("Terms of use", [
    [
      "Who may use it",
      `<p>Only people an admin has authorized, or guests holding a valid invite link. Do not share your access or invite links.</p>`,
    ],
    [
      "What it is for",
      `<p>Remote control of CoreVideo Pro shows by their production crew. Commands you send can change what goes on air, so use the controls with the same care as at the venue.</p>`,
    ],
    [
      "No guarantee",
      `<p>The service is provided as is, without warranty. If the link between this site and the show drops, the show holds its current picture and sound; commands are not queued or replayed.</p>`,
    ],
    [
      "Changes and ending access",
      `<p>Admins may change or remove your access at any time. These terms may be updated; the date above shows the latest version.</p>`,
    ],
  ]);
}
