// R3 `/activate?code=` (session): approve or deny a machine's device sign-in (spec 7.2; R34-R36).
// The server renders the organisation the approval goes into (with a "Change" switcher, R8), the
// code form (pre-filled from ?code, normalised, never echoed raw) and the scripts' hooks.
// activate.js keeps the code in this tab's sessionStorage (never in a URL), looks it up (R34),
// shows the machine, the seat state and the show picker, and approves (R35), denies (R36) or
// releases a seat holder (R29). With no free seat approval still completes and the machine runs as
// a watermarked trial (spec 8.6); the page says so before Approve.

import { escapeHtml as e, html } from "../lib/http";
import { resolveOrg } from "../orgs/guards";
import type { Ctx } from "../router";
import { LIVE, notice, pageSession, shell, supportContact } from "./layout";
import { myOrgs } from "./signIn";

const USER_CODE_ALPHABET = /^[BCDFGHJKLMNPQRSTVWXZ]{8}$/;

/** `?code=` as the page shows it (XXXX-XXXX), or "" for anything that is not a user code. */
export function prefillCode(raw: string | null): string {
  if (!raw || raw.length > 32) return "";
  const v = raw.toUpperCase().replace(/[\s-]/g, "");
  return USER_CODE_ALPHABET.test(v) ? `${v.slice(0, 4)}-${v.slice(4)}` : "";
}

export async function activatePage(ctx: Ctx): Promise<Response> {
  const s = await pageSession(ctx);
  if (s instanceof Response) return s;
  const db = ctx.env.DB;
  const [orgs, current] = await Promise.all([myOrgs(db, s.person.id), resolveOrg(db, s)]);
  const code = prefillCode(ctx.url.searchParams.get("code"));
  const acting = current?.acting === true;

  let orgBlock: string;
  if (acting && current) {
    orgBlock = notice("warn", `<p>You're acting for <strong>${e(current.name)}</strong> as support. Support can't approve machines. You can look up and deny a request.</p>`);
  } else if (!orgs.length) {
    orgBlock = notice(
      "info",
      `<p>You're not in an organisation yet. <a href="/welcome">Join or create one</a>. Your code stays in this tab, and you'll come back here to approve it.</p>`,
    );
  } else {
    const others = orgs.filter((o) => o.id !== current?.id);
    const choices = current ? others : orgs;
    const switcher = choices.length
      ? `<form class="switch-org" id="switch-org"${current ? " hidden" : ""}>
        <label for="org-pick">${current ? "Approve into another organisation" : "Choose the organisation to approve into"}</label>
        <div class="field-row">
          <select class="input" id="org-pick" name="org_id" required>
            <option value="">Choose an organisation</option>
            ${choices.map((o) => `<option value="${e(o.id)}">${e(o.name)}</option>`).join("")}
          </select>
          <button class="btn btn-quiet" type="submit">Switch</button>
        </div>
        <p class="field-error" id="org-error" aria-live="polite"></p>
      </form>`
      : "";
    orgBlock = `<div class="org-line">
      <p class="org-label" id="org-label">${current ? "Approving into" : "No organisation chosen"}</p>
      ${
        current
          ? `<div class="org-current"><span class="org-name">${e(current.name)}</span>${
              choices.length ? `<button class="link-btn" type="button" id="org-change" aria-expanded="false" aria-controls="switch-org">Change<span class="sr-only"> organisation</span></button>` : ""
            }</div>`
          : ""
      }
      ${switcher}
    </div>`;
  }

  const body = `<h1>Activate a machine</h1>
<p class="lede" id="lede">Enter the code shown on the CoreVideo app you're signing in.</p>
<section class="panel" aria-label="Organisation and code">
  ${orgBlock}
  <form id="code-form" class="code-form" novalidate>
    <label for="user-code">Code from the machine</label>
    <div class="field-row">
      <input class="input mono code code-lg" id="user-code" name="user_code" value="${e(code)}" autocomplete="one-time-code" autocapitalize="characters" spellcheck="false" placeholder="XXXX-XXXX" maxlength="12" aria-describedby="code-error" required>
      <button class="btn btn-primary" type="submit" id="lookup">Continue</button>
    </div>
    <p class="field-error" id="code-error" aria-live="polite"></p>
  </form>
  <div class="code-summary" id="code-summary" hidden>
    <p>Code <span class="mono code-chip" id="code-shown"></span></p>
    <button class="link-btn" type="button" id="code-change">Use another code</button>
  </div>
</section>
<section class="panel result" id="result" aria-labelledby="machine-title" hidden>
  <div class="flash" id="flash"></div>
  <h2 id="machine-title" tabindex="-1">Machine</h2>
  <p class="machine-meta" id="machine-meta"></p>
  <dl class="facts" id="facts"></dl>
  <div id="notices"></div>
  <div class="show-pick" id="show-pick" hidden>
    <label for="show">Show</label>
    <select class="input" id="show" name="show_id" aria-describedby="show-error show-hint"></select>
    <p class="field-error" id="show-error" aria-live="polite"></p>
    <p class="hint" id="show-hint"></p>
  </div>
  <div class="flash" id="decide-msg"></div>
  <div class="actions" id="decide">
    <button class="btn btn-primary btn-wrap" type="button" id="approve">Approve</button>
    <button class="btn btn-quiet" type="button" id="deny">Deny</button>
  </div>
  <details class="seat-help" id="seat-help" hidden>
    <summary id="seat-help-summary">When does the watermark go?</summary>
    <p id="when-free"></p>
    <div id="holders" hidden>
      <h3 id="holders-title">Machines holding seats</h3>
      <p class="hint">Oldest first. Releasing signs a machine out; a show running on it keeps going.</p>
      <ul class="rows" id="holder-list" aria-labelledby="holders-title"></ul>
    </div>
  </details>
</section>
<section class="panel done" id="done" tabindex="-1" hidden aria-labelledby="done-title">
  <h2 id="done-title"></h2>
  <div id="done-body"></div>
  <p><a class="btn btn-quiet" href="/activate">Activate another machine</a></p>
</section>
${LIVE}`;
  return html(
    shell("Activate a machine · CoreVideo", body, {
      session: s,
      acting: acting && current ? { name: current.name } : null,
      scripts: ["/activate.js"],
      data: { acting: acting ? "1" : "0", org: current?.name ?? "", "has-org": orgs.length || acting ? "1" : "0", support: supportContact(ctx.env) ?? "" },
    }),
  );
}
