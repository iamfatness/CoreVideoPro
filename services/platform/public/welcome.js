// /welcome: join with a code (R10), open an invite link (stored like /invite does, then /invite),
// create an organisation (R9), and watch pending join requests (R7) until an admin decides.
// (A stored invite token has already sent the person to /invite: /invite-gate.js, in <head>.)
import { api, busy, commonError, el, fieldError, flash } from "/console.js";
import { readPendingCode } from "/activate-store.js";
import { pageStore, savePendingInvite, tokenFromLink } from "/invite-store.js";

// A machine's code waiting in this tab (from /activate or the sign-in link): say so, and go back
// to /activate once the person is in an organisation.
const pendingCode = readPendingCode();
if (pendingCode) {
  const code = el("span", { class: "mono code-chip", text: pendingCode });
  flash(
    document.getElementById("code-waiting"),
    "info",
    "A machine is waiting for you to approve it.",
    el("p", {}, "Code ", code, ". Join or create an organisation, then you'll go back to approve it. Codes last 15 minutes; if it runs out, start signing in again on the machine."),
  );
}

function wire(formId, inputId, errorId, submit) {
  const form = document.getElementById(formId);
  const input = document.getElementById(inputId);
  const error = document.getElementById(errorId);
  const button = form.querySelector('button[type="submit"]');
  input.addEventListener("input", () => input.getAttribute("aria-invalid") && fieldError(input, error, ""));
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const value = input.value.trim();
    if (!value) {
      fieldError(input, error, input.dataset.empty || "Fill this in first.");
      input.focus();
      return;
    }
    fieldError(input, error, "");
    busy(button, async () => {
      const msg = await submit(value);
      if (msg) {
        fieldError(input, error, msg);
        input.focus();
      }
    });
  });
}

const requestList = document.getElementById("request-list");
const requests = document.getElementById("requests");

function addPending(orgName) {
  requests.hidden = false;
  const row = el(
    "li",
    { class: "row" },
    el("div", { class: "row-main" }, el("span", { class: "row-title", text: orgName }), el("span", { class: "row-meta", text: "An admin of this organisation needs to approve your request." })),
    el("span", { class: "pill pill-wait", text: "Waiting for approval" }),
  );
  requestList.prepend(row);
  requestList.dataset.pending = String(Number(requestList.dataset.pending || "0") + 1);
  watch();
}

document.getElementById("join-code").dataset.empty = "Enter the join code an admin gave you.";
wire("join-form", "join-code", "join-error", async (code) => {
  const r = await api("/api/onboarding/join", { code });
  if (r.ok) {
    document.getElementById("join-code").value = "";
    addPending(r.data.request.org_name);
    flash(
      document.getElementById("join-msg"),
      "ok",
      `Request sent to ${r.data.request.org_name}. You'll get access once an admin approves it.`,
      ...(pendingCode ? [el("p", {}, "Your machine's code stays in this tab. Once you're approved, go to ", el("a", { href: "/activate", text: "Activate a machine" }), ".")] : []),
    );
    return null;
  }
  switch (r.data.error) {
    case "unknown-code":
      return "We don't recognise that code. Check it with an admin of the organisation.";
    case "already-member":
      return "You're already in that organisation.";
    case "already-requested":
      return "You've already asked to join. Wait for an admin to approve it.";
  }
  return commonError(r.data.error, r.status) || "Something went wrong. Try again in a moment.";
});

document.getElementById("invite-link").dataset.empty = "Paste the invite link you were sent.";
wire("invite-form", "invite-link", "invite-error", async (link) => {
  const token = tokenFromLink(link);
  if (!token) return "That doesn't look like an invite link. Paste the whole link, including the part after #.";
  savePendingInvite(pageStore(), token);
  location.assign("/invite");
  return null;
});

document.getElementById("org-name").dataset.empty = "Give your organisation a name.";
wire("create-form", "org-name", "create-error", async (name) => {
  if (name.length > 80) return "Use 80 characters or fewer.";
  const r = await api("/api/onboarding/orgs", { name });
  if (r.ok) {
    location.assign(readPendingCode() ? "/activate" : "/");
    return null;
  }
  switch (r.data.error) {
    case "bad-name":
      return "Use 1 to 80 characters, without line breaks.";
    case "too-many-orgs":
      return "You already own 20 organisations, the most one person can.";
  }
  return commonError(r.data.error, r.status) || "Something went wrong. Try again in a moment.";
});

// While a join request is pending, check every 20 s (only while the page is visible) and say so
// when an admin decides.
let timer = null;
function watch() {
  if (timer || Number(requestList.dataset.pending || "0") === 0) return;
  timer = setInterval(async () => {
    if (document.visibilityState !== "visible") return;
    const r = await api("/api/me");
    if (!r.ok) return;
    const list = Array.isArray(r.data.join_requests) ? r.data.join_requests : [];
    const pending = list.filter((j) => j.status === "pending").length;
    const approved = list.find((j) => j.status === "approved" && !seen.has(j.id));
    if (approved) {
      seen.add(approved.id);
      // The row says so too, in place.
      const row =
        requestList.querySelector(`[data-request="${CSS.escape(approved.id)}"]`) ||
        Array.from(requestList.querySelectorAll("li")).find((li) => li.querySelector(".row-title")?.textContent === approved.org_name && li.querySelector(".pill-wait"));
      const pill = row && row.querySelector(".pill");
      if (pill) {
        pill.className = "pill pill-live";
        pill.textContent = "Approved";
      }
      flash(
        document.getElementById("code-waiting"),
        "ok",
        `${approved.org_name} approved your request.`,
        el("p", {}, el("a", { class: "btn btn-primary", href: readPendingCode() ? "/activate" : "/" }, readPendingCode() ? "Approve your machine" : "Continue")),
      );
    }
    if (pending === 0) {
      clearInterval(timer);
      timer = null;
      requestList.dataset.pending = "0";
    }
  }, 20000);
}
// Requests already decided when the page loaded are not announced again.
const seen = new Set(Array.from(requestList.querySelectorAll('[data-request]:not([data-status="pending"])')).map((n) => n.dataset.request));
watch();
