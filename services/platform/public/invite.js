// /invite#<token>: see what an invite does (R51) and accept it (R11). The token comes from
// location.hash (never sent to the server by the browser), is kept in sessionStorage across
// sign-in, is taken out of the address bar, and is sent only in the R51 and R11 POST bodies.
// Cleared once the invite is accepted or refused.
import { announce, api, busy, commonError, el, flash, notice } from "/console.js";
import { readPendingCode } from "/activate-store.js";
import { clearPendingInvite, pageStore, readPendingInvite, savePendingInvite, tokenFromHash } from "/invite-store.js";

const main = document.getElementById("main");
const signedIn = main.dataset.signedIn === "1";
const storage = pageStore();
const $ = (id) => document.getElementById(id);

const fromHash = tokenFromHash(location.hash);
if (fromHash) savePendingInvite(storage, fromHash);
if (location.hash) history.replaceState(null, "", "/invite");
const token = fromHash || readPendingInvite(storage);

const ROLE = { owner: "Owner", admin: "Admin", member: "Member" };
const CREW = { td: "TD", a1: "A1", a2: "A2", gfx: "GFX", producer: "Producer" };
const PRODUCT = { pro: "Pro", edge: "Edge", volt: "Volt" };

if (!token) {
  $("missing").hidden = false;
  const checking = $("checking");
  if (checking) checking.hidden = true;
  for (const a of document.querySelectorAll(".providers")) a.hidden = true;
  const inv = $("invite");
  if (inv) inv.removeAttribute("aria-busy");
} else if (signedIn) {
  preview();
}

async function preview() {
  $("invite").setAttribute("aria-busy", "true");
  $("checking").hidden = false;
  flash($("invite-msg"), "error", "");
  const r = await api("/api/invites/preview", { token });
  $("invite").removeAttribute("aria-busy");
  $("checking").hidden = true;
  if (!r.ok) {
    if (r.data.error === "invite-invalid") return invalid();
    // The preview failed for another reason (network, rate limit, server). Accept is offered only
    // once the person can see what they are joining, so the page offers Try again instead.
    const retry = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Try again");
    retry.addEventListener("click", () => busy(retry, preview));
    // The way out: without it, /welcome's gate would keep sending this tab back here while the
    // token is stored. Dropping the token never touches the invite itself; the link still works.
    const skip = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Continue without the invite");
    skip.addEventListener("click", () => {
      clearPendingInvite(storage);
      location.assign("/welcome");
    });
    flash($("invite-msg"), "error", commonError(r.data.error, r.status) || "Couldn't load the invite's details.", el("p", { class: "btn-row" }, retry, " ", skip));
    retry.focus();
    return;
  }
  const p = r.data.invite;
  if (p.accepted) {
    clearPendingInvite(storage);
    return done("You've already accepted this invite", `You're in ${p.org_name}.`);
  }
  if (p.already_member) {
    clearPendingInvite(storage);
    return done("You're already a member", `This account is already in ${p.org_name}. The invite stays open for whoever it was meant for.`);
  }
  $("invite-heading").textContent = p.new_org ? `Set up ${p.org_name}` : `Join ${p.org_name}`;
  const line = $("invite-line");
  if (p.new_org) {
    line.append("You're invited to set up ", el("strong", { text: p.org_name }), " on CoreVideo as its owner, with the seats CoreVideo granted it.");
  } else {
    line.append(p.invited_by ? el("strong", { text: p.invited_by }) : "You were", p.invited_by ? " invited you to " : " invited to ", el("strong", { text: p.org_name }), " as ", el("strong", { text: ROLE[p.org_role] || p.org_role }), ".");
  }
  const facts = [
    ["Products", p.products.length ? p.products.map((x) => PRODUCT[x] || x).join(", ") : "None"],
    ...(p.crew_role ? [["Crew role", CREW[p.crew_role] || p.crew_role]] : []),
    ...(p.new_org ? [] : [["Shows", p.shows === null ? "Every show" : p.shows.length ? p.shows.join(", ") : "None yet"]]),
    ["Link expires", new Date(p.expires_at).toLocaleDateString(undefined, { day: "numeric", month: "short", year: "numeric" })],
  ];
  $("invite-facts").replaceChildren(...facts.flatMap(([k, v]) => [el("dt", { text: k }), el("dd", { text: v })]));
  $("preview").hidden = false;
  $("accept-actions").hidden = false;
  announce("info", line.textContent);
}

function invalid() {
  clearPendingInvite(storage);
  $("invite").hidden = true;
  // The page's h1 carries the state; the panel's own heading would repeat it.
  $("invite-heading").textContent = "This invite link doesn't work";
  $("invalid-title").hidden = true;
  const panel = $("invalid");
  panel.hidden = false;
  panel.focus();
  announce("error", "This invite link doesn't work.");
}

function done(title, text) {
  $("invite").hidden = true;
  $("invite-heading").textContent = title;
  $("done-title").hidden = true;
  $("done-body").replaceChildren(notice("ok", text));
  // A machine's code waiting in this tab: go back to approve it.
  if (readPendingCode()) {
    $("continue").textContent = "Approve your machine";
    $("continue").setAttribute("href", "/activate");
  }
  const panel = $("done");
  panel.hidden = false;
  panel.focus();
  announce("ok", `${title}. ${text}`);
}

const accept = $("accept");
if (signedIn && token && accept) {
  accept.addEventListener("click", () =>
    busy(accept, async () => {
      const r = await api("/api/invites/accept", { token });
      if (r.ok) {
        clearPendingInvite(storage);
        done(`You've joined ${r.data.org.name}`, "You can now use CoreVideo with this organisation.");
        return;
      }
      const code = r.data.error;
      if (code === "invite-invalid") return invalid();
      if (code === "already-member") {
        clearPendingInvite(storage);
        done("You're already a member", "This account is already in that organisation.");
        return;
      }
      flash($("invite-msg"), "error", commonError(code, r.status) || "Something went wrong. Try again in a moment.");
    }),
  );
}

// Use another account: sign out (R6) and come straight back to /invite, which offers sign-in.
// The token stays in this tab's storage.
const other = $("switch-account");
if (other) {
  other.addEventListener("click", () =>
    busy(other, async () => {
      const csrf = $("logout").querySelector('input[name="csrf"]').value;
      try {
        await fetch("/auth/logout", { method: "POST", credentials: "same-origin", headers: { "content-type": "application/x-www-form-urlencoded" }, body: new URLSearchParams({ csrf }) });
      } catch {
        // Fall through: the sign-in page shows whoever is signed in.
      }
      // Back to the invite: signed out, it offers sign-in and returns here.
      location.assign("/invite");
    }),
  );
}
