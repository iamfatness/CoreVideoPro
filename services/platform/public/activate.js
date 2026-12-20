// /activate: look a device code up (R34), approve (R35) or deny (R36) it in the current
// organisation, release a seat holder (R29), switch organisation (R8). What to show for a lookup
// comes from activate-model.js. The code is kept in this tab (activate-store.js), never in a URL.
// Feedback appears next to the control that caused it; #status repeats it for screen readers.
import { announce, api, busy, el, fieldError, flash, notice } from "/console.js";
import { ago, approvedText, endsLookup, errorText, expiry, formatCode, KIND_NAME, OS_NAME, PRODUCT_NAME, releaseDone, releaseWarning, view } from "/activate-model.js";
import { clearPendingCode, normaliseCode, pageStore, readPendingCode, savePendingCode } from "/activate-store.js";

const main = document.getElementById("main");
const acting = main.dataset.acting === "1";
const hasOrg = main.dataset.hasOrg === "1";
const support = main.dataset.support || "";
const storage = pageStore();
const $ = (id) => document.getElementById(id);
const form = $("code-form");
const input = $("user-code");
const codeError = $("code-error");
const lookupBtn = $("lookup");
const summary = $("code-summary");
const result = $("result");
const flashSlot = $("flash");
const title = $("machine-title");
const facts = $("facts");
const notices = $("notices");
const holdersBox = $("holders");
const holderList = $("holder-list");
const holdersTitle = $("holders-title");
const showPick = $("show-pick");
const showSelect = $("show");
const showError = $("show-error");
const showHint = $("show-hint");
const decideMsg = $("decide-msg");
const decide = $("decide");
const approveBtn = $("approve");
const denyBtn = $("deny");
const done = $("done");

/** The current lookup: { code, data } */
let current = null;
/** The current view (activate-model.js). */
let v = null;
/** R24 shows of the current org, loaded once when a picker is needed. */
let shows = null;
let ticker = null;

async function loadShows() {
  if (shows) return shows;
  const r = await api("/api/org/shows");
  shows = r.ok && Array.isArray(r.data.shows) ? r.data.shows : [];
  return shows;
}

// ---- code form and summary ----

function showForm(message) {
  stopTicker();
  current = null;
  result.hidden = true;
  summary.hidden = true;
  form.hidden = false;
  $("lede").hidden = false;
  fieldError(input, codeError, message || "");
  input.focus();
  input.select();
}

function showSummary(code) {
  form.hidden = true;
  $("lede").hidden = true;
  $("code-shown").textContent = code;
  summary.hidden = false;
}

$("code-change").addEventListener("click", () => {
  clearPendingCode(storage);
  input.value = "";
  showForm("");
});

// ---- rendering ----

function renderFacts(req) {
  title.textContent = req.machine_name;
  // One line for what the machine is, so the decision stays near the top on a phone.
  const product = PRODUCT_NAME[req.product] ? `CoreVideo ${PRODUCT_NAME[req.product]}` : req.product;
  $("machine-meta").textContent = `${product} · ${OS_NAME[String(req.os).toLowerCase()] || req.os} · ${KIND_NAME[req.kind] || req.kind}`;
  const exp = el("dd", { class: "mono", id: "expires" });
  facts.replaceChildren(el("dt", { text: "Code expires" }), exp);
  tick();
}

/** Updates "In 8 min"; at zero the code is dead: the panel closes (no Approve on a dead code). */
function tick() {
  if (!current) return;
  const x = expiry(current.data.request.expires_at, Date.now());
  const exp = $("expires");
  if (exp) {
    exp.textContent = x.text;
    exp.classList.toggle("urgent", x.urgent);
  }
  if (x.expired) {
    clearPendingCode(storage);
    showForm(errorText("expired"));
  }
}

function startTicker() {
  stopTicker();
  ticker = setInterval(tick, 15000);
}

function stopTicker() {
  if (ticker) clearInterval(ticker);
  ticker = null;
}

function contactLine(a) {
  if (!a) return null;
  const p = el("p", {}, a.before);
  if (a.link) p.append(a.link.href ? el("a", { href: a.link.href, text: a.link.text }) : a.link.text);
  if (a.after) p.append(a.after);
  return p;
}

function renderHolders() {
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
  const now = Date.now();
  for (const h of v.holders) {
    const release = el("button", { class: "btn btn-danger btn-small", type: "button" }, "Release", el("span", { class: "sr-only", text: ` ${h.name}` }));
    const actions = el("div", { class: "row-actions" }, release);
    const row = el(
      "li",
      { class: "row" },
      el("div", { class: "row-main" }, el("span", { class: "row-title", text: h.name }), el("span", { class: "row-meta", text: `${OS_NAME[String(h.os).toLowerCase()] || h.os} · ${ago(h.last_seen_at, now)}` })),
      actions,
    );
    release.addEventListener("click", () => confirmRelease(h, row, actions, release));
    holderList.append(row);
  }
}

/**
 * Release asks once more, in the row (no modal), saying a running show keeps going. Focus starts on
 * Cancel (a repeated Enter never releases), and Escape cancels.
 */
function confirmRelease(h, row, actions, release) {
  // Holders are the machines holding the product's licensed seats, so a seat always comes free.
  const seat = PRODUCT_NAME[current.data.request.product] || "";
  row.classList.add("confirming");
  const yes = el("button", { class: "btn btn-danger btn-small", type: "button" }, `Release ${h.name}`);
  const no = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Cancel");
  const warn = el("p", { class: "confirm-text", text: releaseWarning(h.name, seat) });
  const err = el("div", { class: "flash" });
  actions.replaceChildren(warn, err, el("div", { class: "confirm-buttons" }, yes, no));
  no.focus();
  const cancel = () => {
    row.classList.remove("confirming");
    actions.replaceChildren(release);
    release.focus();
  };
  no.addEventListener("click", cancel);
  actions.addEventListener("keydown", function onKey(ev) {
    if (ev.key !== "Escape" || !actions.contains(no)) return;
    ev.preventDefault();
    actions.removeEventListener("keydown", onKey);
    cancel();
  });
  yes.addEventListener("click", () =>
    busy(yes, async () => {
      const r = await api(`/api/org/machines/${encodeURIComponent(h.id)}/release`, {});
      if (!r.ok) {
        flash(err, "error", errorText(r.data.error, r.status));
        yes.focus();
        return;
      }
      await lookup(current.code, { quiet: true, flashText: releaseDone(h.name, seat) });
      // Focus moves to the decision (the row is gone, so focus would otherwise drop to <body>).
      if (!approveBtn.hidden) approveBtn.focus();
      else title.focus();
    }),
  );
}

/** The disclosure under the decision: when the watermark goes, and (admins) the seat holders. */
function renderSeatHelp() {
  const box = $("seat-help");
  box.hidden = !v.whenFree;
  if (!v.whenFree) return;
  $("when-free").textContent = v.whenFree;
  const product = PRODUCT_NAME[current.data.request.product] || "";
  $("seat-help-summary").textContent = v.holders && v.holders.length ? `Free a seat: ${v.holders.length} machine${v.holders.length === 1 ? "" : "s"} holding ${product} seats` : "When does the watermark go?";
}

function renderShows() {
  showError.textContent = "";
  showSelect.removeAttribute("aria-invalid");
  if (v.showPicker === "hidden") {
    showPick.hidden = true;
    return;
  }
  showPick.hidden = false;
  const keep = showSelect.value;
  const required = v.showPicker === "required";
  const first = required ? el("option", { value: "", text: "Choose a show" }) : el("option", { value: "", text: "No show (every show)" });
  showSelect.replaceChildren(first, ...v.shows.map((s) => el("option", { value: s.id, text: s.name })));
  showSelect.value = v.shows.some((s) => s.id === keep) ? keep : "";
  showSelect.setAttribute("aria-required", required ? "true" : "false");
  showSelect.classList.toggle("empty", required && !showSelect.value);
  showHint.textContent = v.showHint;
}

function render(flashText) {
  const data = current.data;
  v = view(data, { acting, showId: showSelect.value, shows, support });
  renderFacts(data.request);
  flash(flashSlot, "ok", flashText || "");
  notices.replaceChildren();
  // Said once: the top of the page already covers acting and having no organisation.
  if (v.blocker && !(v.blocker.acting && acting) && !(data.org === null && !hasOrg)) {
    const link = v.blocker.href ? el("p", {}, el("a", { href: v.blocker.href, text: v.blocker.link })) : null;
    notices.append(notice(v.blocker.tone, v.blocker.text, ...(link ? [link] : [])));
  }
  if (v.seats) notices.append(notice("info", el("p", { id: "seat-line", text: v.seats })));
  if (v.trial) {
    const lines = v.trial.map((t, i) => el("p", { id: i === 0 ? "seat-line" : null, text: t }));
    const extra = contactLine(v.addSeats);
    notices.append(notice("warn", ...lines, ...(extra ? [extra] : [])));
  }
  renderHolders();
  renderSeatHelp();
  renderShows();
  approveBtn.hidden = v.approve === "hidden";
  approveBtn.disabled = false;
  approveBtn.textContent = v.approveLabel;
  if ($("seat-line")) approveBtn.setAttribute("aria-describedby", "seat-line");
  else approveBtn.removeAttribute("aria-describedby");
  denyBtn.hidden = !v.deny;
  decide.hidden = approveBtn.hidden && denyBtn.hidden;
  flash(decideMsg, "error", "");
}

showSelect.addEventListener("change", () => {
  if (!current) return;
  v = view(current.data, { acting, showId: showSelect.value, shows, support });
  showSelect.classList.toggle("empty", v.showPicker === "required" && !showSelect.value);
  if (showSelect.value) {
    showError.textContent = "";
    showSelect.removeAttribute("aria-invalid");
  }
});

// ---- lookup ----

async function lookup(code, { quiet = false, flashText = "" } = {}) {
  const r = await api("/api/activate/lookup", { user_code: code });
  if (!r.ok) {
    const msg = errorText(r.data.error, r.status);
    if (endsLookup(r.data.error)) {
      clearPendingCode(storage);
      showForm(msg);
    } else if (current) {
      flash(decideMsg, "error", msg);
    } else {
      fieldError(input, codeError, msg);
      input.focus();
    }
    return;
  }
  fieldError(input, codeError, "");
  current = { code, data: r.data };
  // No organisation yet: keep the code in this tab for the way back from /welcome.
  if (!r.data.org) savePendingCode(storage, code);
  const needShows = r.data.org && r.data.can_approve && (r.data.show_required || r.data.request.product !== "volt-server");
  if (needShows) await loadShows();
  render(flashText);
  showSummary(code);
  done.hidden = true;
  result.hidden = false;
  startTicker();
  if (!quiet) title.focus();
  if (!quiet) announce("info", `${r.data.request.machine_name}. ${v.trial ? v.trial[0] : v.seats || ""}`);
}

form.addEventListener("submit", (ev) => {
  ev.preventDefault();
  const code = normaliseCode(input.value);
  input.value = formatCode(input.value);
  if (!code) {
    fieldError(input, codeError, "Enter the 8-letter code from the machine, like BCDF-GHJK.");
    input.focus();
    return;
  }
  savePendingCode(storage, code);
  busy(lookupBtn, () => lookup(code));
});

// ---- decide ----

approveBtn.addEventListener("click", () => {
  if (!current || !v) return;
  if (v.needsShow && !showSelect.value) {
    showError.textContent = errorText("show-required");
    showSelect.setAttribute("aria-invalid", "true");
    showSelect.focus();
    return;
  }
  const body = { user_code: current.code };
  if (showSelect.value && !showPick.hidden) body.show_id = showSelect.value;
  busy(approveBtn, async () => {
    const r = await api("/api/activate/approve", body);
    if (!r.ok) return failed(r);
    finish("Machine approved", approvedText(r.data, current.data.request.kind), r.data.tier === "trial" ? "warn" : "ok");
  });
});

denyBtn.addEventListener("click", () => {
  if (!current) return;
  busy(denyBtn, async () => {
    const r = await api("/api/activate/deny", { user_code: current.code });
    if (!r.ok) return failed(r);
    finish("Request denied", [`${current.data.request.machine_name} won't be signed in.`], "info");
  });
});

function failed(r) {
  const code = r.data.error;
  const msg = errorText(code, r.status);
  if (endsLookup(code)) {
    clearPendingCode(storage);
    showForm(msg);
    return;
  }
  if (code === "show-required") {
    showError.textContent = msg;
    showSelect.setAttribute("aria-invalid", "true");
    showSelect.focus();
    return;
  }
  flash(decideMsg, "error", msg);
}

function finish(heading, lines, tone) {
  stopTicker();
  clearPendingCode(storage);
  result.hidden = true;
  summary.hidden = true;
  form.hidden = true;
  form.closest(".panel").classList.add("finished");
  $("done-title").textContent = heading;
  $("done-body").replaceChildren(notice(tone, ...lines));
  done.hidden = false;
  announce(tone, lines.join(" "));
  done.focus();
  current = null;
  input.value = "";
}

// ---- organisation ----

const change = $("org-change");
const switcher = $("switch-org");
if (change && switcher) {
  change.addEventListener("click", () => {
    const open = switcher.hidden;
    switcher.hidden = !open;
    change.setAttribute("aria-expanded", open ? "true" : "false");
    if (open) $("org-pick").focus();
  });
}
if (switcher) {
  switcher.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const button = switcher.querySelector("button");
    const select = $("org-pick");
    const err = $("org-error");
    if (!select.value) {
      fieldError(select, err, "Choose an organisation first.");
      select.focus();
      return;
    }
    busy(button, async () => {
      const r = await api("/api/session/org", { org_id: select.value });
      if (!r.ok) {
        fieldError(select, err, errorText(r.data.error, r.status));
        return;
      }
      // The code is in this tab's storage; the page reloads without it in the URL.
      if (current) savePendingCode(storage, current.code);
      location.assign("/activate");
    });
  });
}

input.addEventListener("input", () => {
  if (input.getAttribute("aria-invalid")) fieldError(input, codeError, "");
});

// ---- start ----

// From the app's link (the code in the query): store the code, take it out of the address bar, look it up.
// Otherwise resume a code kept in this tab (after /welcome, a sign-in or an organisation switch).
const fromLink = normaliseCode(input.value);
if (fromLink) savePendingCode(storage, fromLink);
if (location.search) history.replaceState(null, "", "/activate");
const start = fromLink || readPendingCode(storage);
if (start) {
  input.value = start;
  busy(lookupBtn, () => lookup(start));
}
