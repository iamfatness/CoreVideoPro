// /activate: look a device code up (R34), approve (R35) or deny (R36) it in the current
// organisation, release a seat holder (R29), switch organisation (R8). What to show for a lookup
// comes from activate-model.js.
import { announce, api, busy, el, fieldError, notice } from "/console.js";
import { approvedText, errorText, formatCode, KIND_NAME, OS_NAME, PRODUCT_NAME, view } from "/activate-model.js";

const main = document.getElementById("main");
const acting = main.dataset.acting === "1";
const form = document.getElementById("code-form");
const input = document.getElementById("user-code");
const codeError = document.getElementById("code-error");
const lookupBtn = document.getElementById("lookup");
const result = document.getElementById("result");
const facts = document.getElementById("facts");
const notices = document.getElementById("notices");
const holdersBox = document.getElementById("holders");
const holderList = document.getElementById("holder-list");
const holdersTitle = document.getElementById("holders-title");
const showPick = document.getElementById("show-pick");
const showSelect = document.getElementById("show");
const showHint = document.getElementById("show-hint");
const decide = document.getElementById("decide");
const approveBtn = document.getElementById("approve");
const denyBtn = document.getElementById("deny");
const done = document.getElementById("done");
const doneTitle = document.getElementById("done-title");
const doneBody = document.getElementById("done-body");

/** The current lookup: { code, data } */
let current = null;
/** R24 shows of the current org, loaded once when a picker is needed. */
let shows = null;

function timeText(iso) {
  if (!iso) return "never";
  const d = new Date(iso);
  return Number.isNaN(d.getTime()) ? "" : d.toLocaleString(undefined, { dateStyle: "medium", timeStyle: "short" });
}

function showError(code, status) {
  announce("error", errorText(code, status));
}

async function loadShows() {
  if (shows) return shows;
  const r = await api("/api/org/shows");
  shows = r.ok && Array.isArray(r.data.shows) ? r.data.shows : [];
  return shows;
}

function renderFacts(req) {
  document.getElementById("machine-title").textContent = req.machine_name;
  const rows = [
    ["Product", PRODUCT_NAME[req.product] ? `CoreVideo ${PRODUCT_NAME[req.product]}` : req.product, false],
    ["System", OS_NAME[String(req.os).toLowerCase()] || req.os, false],
    ["Kind", KIND_NAME[req.kind] || req.kind, false],
    ["Code expires", new Date(req.expires_at).toLocaleTimeString(undefined, { timeStyle: "short" }), true],
  ];
  facts.replaceChildren(...rows.flatMap(([k, v, mono]) => [el("dt", { text: k }), el("dd", { class: mono ? "mono" : null, text: v })]));
}

function renderHolders(v) {
  holderList.replaceChildren();
  if (!v.holders) {
    holdersBox.hidden = true;
    return;
  }
  holdersBox.hidden = false;
  holdersTitle.textContent = `Machines holding ${PRODUCT_NAME[current.data.request.product] || ""} seats`;
  if (!v.holders.length) {
    holderList.append(el("li", { class: "row" }, el("span", { class: "row-meta", text: "No machine holds a seat right now." })));
    return;
  }
  for (const h of v.holders) {
    const release = el("button", { class: "btn btn-danger btn-small", type: "button" }, "Release", el("span", { class: "sr-only", text: ` ${h.name}` }));
    const actions = el("div", { class: "row-actions" }, release);
    release.addEventListener("click", () => confirmRelease(h, actions, release));
    holderList.append(
      el(
        "li",
        { class: "row" },
        el("div", { class: "row-main" }, el("span", { class: "row-title", text: h.name }), el("span", { class: "row-meta", text: `${OS_NAME[String(h.os).toLowerCase()] || h.os} · last seen ${timeText(h.last_seen_at)}` })),
        actions,
      ),
    );
  }
}

/** Release signs that machine out: a second, explicit click confirms it (no modal). */
function confirmRelease(h, actions, release) {
  const yes = el("button", { class: "btn btn-danger btn-small", type: "button" }, `Release ${h.name}`);
  const no = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Cancel");
  const warn = el("span", { class: "row-meta", text: "Signs this machine out now." });
  actions.replaceChildren(warn, yes, no);
  yes.focus();
  no.addEventListener("click", () => {
    actions.replaceChildren(release);
    release.focus();
  });
  yes.addEventListener("click", () =>
    busy(yes, async () => {
      const r = await api(`/api/org/machines/${encodeURIComponent(h.id)}/release`, {});
      if (!r.ok) {
        showError(r.data.error, r.status);
        return;
      }
      announce("ok", `Released ${h.name}. Its seat is free.`);
      await lookup(current.code, { quiet: true });
    }),
  );
}

function renderShows(v) {
  if (v.showPicker === "hidden") {
    showPick.hidden = true;
    return;
  }
  showPick.hidden = false;
  const keep = showSelect.value;
  const first =
    v.showPicker === "required"
      ? el("option", { value: "", disabled: true, text: "Choose a show" })
      : el("option", { value: "", text: "No show (every show)" });
  showSelect.replaceChildren(first, ...v.shows.map((s) => el("option", { value: s.id, text: s.name })));
  showSelect.value = v.shows.some((s) => s.id === keep) ? keep : "";
  showSelect.required = v.showPicker === "required";
  showSelect.setAttribute("aria-required", v.showPicker === "required" ? "true" : "false");
  showHint.textContent = v.showHint;
}

function render() {
  const data = current.data;
  const v = view(data, { acting, showId: showSelect.value, shows });
  renderFacts(data.request);
  notices.replaceChildren();
  if (v.blocker) {
    const link = v.blocker.href ? el("p", {}, el("a", { href: v.blocker.href, text: v.blocker.link })) : null;
    notices.append(notice(v.blocker.tone, v.blocker.text, ...(link ? [link] : [])));
  }
  if (v.seats) notices.append(notice("info", v.seats));
  if (v.trial) notices.append(notice("warn", v.trial, ...(v.addSeats ? [v.addSeats] : [])));
  renderHolders(v);
  renderShows(v);
  approveBtn.hidden = v.approve === "hidden";
  approveBtn.disabled = v.approve !== "enabled";
  approveBtn.textContent = v.trial ? "Approve as trial" : "Approve";
  denyBtn.hidden = !v.deny;
  decide.hidden = approveBtn.hidden && denyBtn.hidden;
}

/** Updates Approve when the show changes (the picker can make it enabled). */
showSelect.addEventListener("change", () => {
  if (!current) return;
  const v = view(current.data, { acting, showId: showSelect.value, shows });
  approveBtn.disabled = v.approve !== "enabled";
});

async function lookup(code, { quiet = false } = {}) {
  const r = await api("/api/activate/lookup", { user_code: code });
  if (!r.ok) {
    result.hidden = true;
    current = null;
    const msg = errorText(r.data.error, r.status);
    if (r.data.error === "unknown-code" || r.data.error === "expired") fieldError(input, codeError, msg);
    else showError(r.data.error, r.status);
    input.focus();
    return;
  }
  fieldError(input, codeError, "");
  if (!quiet) announce(null, "");
  current = { code, data: r.data };
  const needShows = r.data.org && r.data.can_approve && (r.data.show_required || r.data.request.product !== "volt-server");
  if (needShows) await loadShows();
  render();
  done.hidden = true;
  result.hidden = false;
  if (!quiet) document.getElementById("machine-title").focus({ preventScroll: false });
}

// The heading is focused after a lookup so screen readers start at the result.
document.getElementById("machine-title").setAttribute("tabindex", "-1");

form.addEventListener("submit", (ev) => {
  ev.preventDefault();
  const code = formatCode(input.value);
  input.value = code;
  if (code.replace("-", "").length !== 8) {
    fieldError(input, codeError, "Enter the 8-letter code from the machine, like BCDF-GHJK.");
    input.focus();
    return;
  }
  busy(lookupBtn, () => lookup(code));
});

approveBtn.addEventListener("click", () => {
  if (!current) return;
  const body = { user_code: current.code };
  if (showSelect.value && !showPick.hidden) body.show_id = showSelect.value;
  busy(approveBtn, async () => {
    const r = await api("/api/activate/approve", body);
    if (!r.ok) {
      showError(r.data.error, r.status);
      if (r.data.error === "show-required") showSelect.focus();
      return;
    }
    finish("Machine approved", approvedText(r.data), r.data.tier === "trial" ? "warn" : "ok");
  }).then(() => current && render());
});

denyBtn.addEventListener("click", () => {
  if (!current) return;
  busy(denyBtn, async () => {
    const r = await api("/api/activate/deny", { user_code: current.code });
    if (!r.ok) {
      showError(r.data.error, r.status);
      return;
    }
    finish("Request denied", `${current.data.request.machine_name} won't be signed in.`, "info");
  }).then(() => current && render());
});

function finish(title, text, tone) {
  result.hidden = true;
  doneTitle.textContent = title;
  doneBody.replaceChildren(notice(tone, text));
  done.hidden = false;
  announce(null, "");
  done.focus();
  current = null;
  input.value = "";
  history.replaceState(null, "", "/activate");
}

// Org switcher (R8): approve into another of your organisations, keeping the code.
const switcher = document.getElementById("switch-org");
if (switcher) {
  switcher.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const button = switcher.querySelector("button");
    const org_id = switcher.querySelector("select").value;
    busy(button, async () => {
      const r = await api("/api/session/org", { org_id });
      if (!r.ok) {
        showError(r.data.error, r.status);
        return;
      }
      const code = formatCode(input.value);
      location.assign(code ? `/activate?code=${encodeURIComponent(code)}` : "/activate");
    });
  });
}

input.addEventListener("input", () => {
  if (input.getAttribute("aria-invalid")) fieldError(input, codeError, "");
});

// Opened from the app's link (?code=): look it up straight away.
if (input.value && formatCode(input.value).length === 9) {
  busy(lookupBtn, () => lookup(formatCode(input.value), { quiet: false }));
}
