// /welcome: join with a code (R10), open an invite link (stored like /invite does, then /invite),
// create an organisation (R9), and watch pending join requests (R7) until an admin decides.
// (A stored invite token has already sent the person to /invite: /invite-gate.js, in <head>.)
import { announce, api, busy, commonError, el, fieldError } from "/console.js";
import { pageStore, savePendingInvite, tokenFromLink } from "/invite-store.js";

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
    announce("ok", `Request sent to ${r.data.request.org_name}. You'll get access once an admin approves it.`);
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
    location.assign("/");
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
      announce("ok", `${approved.org_name} approved your request. Continue to open it.`);
      const status = document.getElementById("status");
      status.append(el("p", {}, el("a", { class: "btn btn-primary", href: "/" }, "Continue")));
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
