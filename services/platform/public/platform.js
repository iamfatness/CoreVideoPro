// /platform: the platform console. Organisations (R44; Act as R45; suspend or reactivate R47) for
// platform admins; Grants (list R48 for platform admins; grant R49 and end R50 for licence
// granters). A grant to an email answers an invite link once: showSecret (console.js) shows it with
// Copy, and Done removes it. Nothing here stores it or puts it in a URL. Names are set with
// textContent only.
import { api, busy, confirmIn as sharedConfirm, el, fieldError, flash, notice, showSecret } from "/console.js";
import { errorText, fmtTime, grantState, PRODUCT_NAME, seatView, STATE_PILL } from "/org-model.js";

const main = document.getElementById("main");
const isAdmin = main.dataset.admin === "1";
const isGranter = main.dataset.granter === "1";
/** The organisation this person is acting for right now, or "". */
const actingFor = main.dataset.actingOrg || "";
const $ = (id) => document.getElementById(id);

/** Org names by id, from R44 (platform admins only). */
let orgs = [];
const orgName = (id) => {
  const o = orgs.find((x) => x.id === id);
  return o ? o.name : null;
};

function pill(state, text) {
  const [t, tone] = STATE_PILL[state] || [state, "off"];
  return el("span", { class: `pill pill-${tone}`, text: text || t });
}

function meta(...parts) {
  return el("p", { class: "rec-meta" }, ...parts.filter(Boolean).flatMap((p, i) => (i ? [el("span", { class: "dot", "aria-hidden": "true", text: "·" }), p] : [p])));
}

function rec(mainNodes) {
  const actions = el("div", { class: "rec-actions" });
  const panel = el("div", { class: "rec-panel" });
  const li = el("li", { class: "rec" }, el("div", { class: "rec-main" }, ...mainNodes.filter(Boolean)), actions, panel);
  return { li, actions, panel };
}

function emptyRow(list, text) {
  list.replaceChildren(el("li", { class: "rec rec-empty" }, el("p", { class: "muted", text })));
}

function failRow(list, r, retry) {
  const again = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Try again");
  again.addEventListener("click", () => busy(again, retry));
  list.replaceChildren(el("li", { class: "rec rec-empty" }, notice("error", errorText(r.data.error, r.status), el("p", {}, again))));
}

/** The shared inline confirmation (console.js): Cancel focused for destructive ones, Escape cancels. */
const confirmIn = (panel, o) => sharedConfirm(panel, { errorText, ...o });

// ---- sections ----

const sections = [...document.querySelectorAll("section.sec")];
const links = [...document.querySelectorAll(".secnav a")];
const opened = new Set();
// Explicit dispatch: the section id comes from location.hash, so no object or Map lookup can
// turn it into a call (CodeQL js/unvalidated-dynamic-method-call).
function loadSection(id) {
  switch (id) {
    case "orgs": return loadOrgs();
    case "grants": return loadGrants();
    default: return undefined;
  }
}

function go(id, focus) {
  const target = sections.find((s) => s.id === id) ? id : sections[0].id;
  for (const s of sections) s.hidden = s.id !== target;
  for (const a of links) {
    if (a.getAttribute("href") === `#${target}`) a.setAttribute("aria-current", "page");
    else a.removeAttribute("aria-current");
  }
  if (!opened.has(target)) {
    opened.add(target);
    loadSection(target);
  }
  // After the browser's own fragment jump, which would otherwise leave focus on <body>.
  if (focus) setTimeout(() => $(`${target}-title`)?.focus(), 0);
}

window.addEventListener("hashchange", () => go(location.hash.slice(1), true));

// ---- Organisations (R44, R45, R47) ----

async function fetchOrgs() {
  const r = await api("/api/platform/orgs");
  if (r.ok) {
    orgs = r.data.orgs || [];
    fillOrgPicker();
  }
  return r;
}

async function loadOrgs() {
  const list = $("orgs-list");
  const r = await fetchOrgs();
  if (!r.ok) return failRow(list, r, loadOrgs);
  if (!orgs.length) return emptyRow(list, "No organisations yet.");
  list.replaceChildren(...orgs.map(orgRow));
}

function seatLine(seats) {
  const v = seatView(seats);
  const parts = v.rows.map((row) => `${row.name} ${row.in_use} of ${row.seats} in use${row.over ? " (over)" : ""}`);
  parts.push(`Volt ${v.volt ? "on" : "off"}`);
  return { text: parts.join(" · "), over: v.rows.some((x) => x.over) };
}

function orgRow(o) {
  const seats = seatLine(o.seats);
  const suspended = o.status !== "active";
  const row = rec([
    el("p", { class: "rec-title" }, el("span", { text: o.name }), o.founding ? el("span", { class: "pill pill-off", text: "Founding" }) : null, suspended ? el("span", { class: "pill pill-warn", text: "Suspended" }) : null),
    meta(el("span", { text: `${o.members} member${o.members === 1 ? "" : "s"}` }), el("span", { text: `${o.machines} machine${o.machines === 1 ? "" : "s"} signed in` }), el("span", { class: "mono", text: o.id })),
    el("p", { class: `rec-note${seats.over ? " warn" : ""}`, text: seats.text }),
  ]);
  if (!suspended) {
    const act = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, "Act as", el("span", { class: "sr-only", text: ` ${o.name}` }));
    row.actions.append(act);
    // Acting is transparent by design: the org's admins see it in their audit log. Say so first.
    act.addEventListener("click", () =>
      confirmIn(row.panel, {
        text: [
          `Act as ${o.name}? You'll have an admin's access, without the join code or enrolment tokens.`,
          `${o.name}'s admins see this in their audit log.`,
          ...(actingFor && actingFor !== o.name ? [`This ends acting for ${actingFor}.`] : []),
        ],
        label: `Act as ${o.name}`,
        danger: false,
        back: act,
        run: () => api("/api/platform/act-as", { org_id: o.id }),
        done: () => location.assign("/org"),
      }),
    );
  }
  if (isGranter && !suspended) {
    const grant = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Grant seats", el("span", { class: "sr-only", text: ` to ${o.name}` }));
    row.actions.append(grant);
    grant.addEventListener("click", () => {
      location.hash = "grants";
      $("grant-to-org").checked = true;
      syncTarget();
      $("grant-new").open = true;
      $("grant-org").value = o.id;
      $("grant-product").focus();
    });
  }
  if (!o.founding) {
    const status = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, suspended ? "Reactivate" : "Suspend", el("span", { class: "sr-only", text: ` ${o.name}` }));
    row.actions.append(status);
    const after = async (msg) => {
      await loadOrgs();
      flash($("orgs-msg"), "ok", msg);
      $("orgs-title").focus();
    };
    const path = `/api/platform/orgs/${encodeURIComponent(o.id)}/status`;
    status.addEventListener("click", () =>
      suspended
        ? confirmIn(row.panel, {
            text: `Reactivate ${o.name}? Its members can open it again. Its machines stay signed out until each signs in again.`,
            label: `Reactivate ${o.name}`,
            danger: false,
            back: status,
            run: () => api(path, { status: "active" }),
            done: () => after(`Reactivated ${o.name}.`),
          })
        : confirmIn(row.panel, {
            text: suspendText(o),
            label: `Suspend ${o.name}`,
            back: status,
            run: () => api(path, { status: "suspended" }),
            done: () => after(`Suspended ${o.name}.`),
          }),
    );
  }
  return row.li;
}

// ---- Grants (R48-R50) ----

async function loadGrants() {
  if (isAdmin && !orgs.length) await fetchOrgs();
  const list = $("grants-list");
  if (!list) return;
  const r = await api("/api/platform/grants");
  if (!r.ok) return failRow(list, r, loadGrants);
  const grants = r.data.grants || [];
  if (!grants.length) return emptyRow(list, "No grants yet.");
  const now = Date.now();
  list.replaceChildren(...grants.map((g) => grantRow(g, now)));
}

function grantTitle(g) {
  return g.product === "volt" ? "Volt on" : `${PRODUCT_NAME[g.product] || g.product} × ${g.quantity}`;
}

function grantTarget(g) {
  if (g.pending) return `New organisation ${g.pending.new_org_name || ""} for ${g.pending.email || "an invite link"}`.replace(/\s+/g, " ");
  return orgName(g.org_id) || g.org_id || "Unknown organisation";
}

function grantRow(g, now) {
  const state = grantState(g, now);
  const target = grantTarget(g);
  const row = rec([
    el("p", { class: "rec-title" }, el("span", { text: grantTitle(g) }), pill(state)),
    meta(el("span", { text: target })),
    meta(el("span", { text: `From ${fmtTime(g.starts_at)}` }), el("span", { text: g.ends_at ? `${state === "ended" ? "Ended" : "Until"} ${fmtTime(g.ends_at)}` : "No end" })),
    g.note ? el("p", { class: "rec-note", text: g.note }) : null,
    meta(el("span", { text: `Granted ${fmtTime(g.created_at)}` })),
  ]);
  if (isGranter && state !== "ended") {
    const end = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, "End", el("span", { class: "sr-only", text: ` ${grantTitle(g)} for ${target}` }));
    row.actions.append(end);
    end.addEventListener("click", () => endGrant(g, row, end, state));
  }
  return row.li;
}

/** End = R50 now. It never touches machines (spec 8.4); the confirmation says so and names the grant. */
function endGrant(g, row, back, state) {
  const what = `${grantTitle(g)} for ${grantTarget(g)}`;
  let lines;
  if (g.pending) {
    lines = [
      `End ${what}? Ending a grant never touches machines.`,
      "Its owner link can't be revoked and stays open: whoever opens it gets the organisation with no seats from this grant.",
    ];
  } else if (state === "scheduled") {
    lines = [`End ${what}? It never starts. Ending a grant never touches machines.`];
  } else {
    lines = [
      `End ${what} now? Ending a grant never touches machines: nobody is kicked, and machines holding its seats keep running until their lease ends.`,
      "If that leaves fewer seats than machines using them, machines that sign in or check in run as a trial with a watermark until enough are released.",
    ];
  }
  confirmIn(row.panel, {
    text: lines,
    label: `End ${grantTitle(g)}`,
    back,
    run: () => api(`/api/platform/grants/${encodeURIComponent(g.id)}/end`, {}),
    done: async () => {
      await loadGrants();
      flash($("grants-msg"), "ok", `Ended ${what}.`);
      $("grants-title").focus();
    },
  });
}

/**
 * Suspending, with what it does to people and machines (R47 signs every live machine out). A show
 * already running keeps going: licences are checked only at launch (spec 8.2).
 */
function suspendText(o) {
  const people = `${o.members} member${o.members === 1 ? "" : "s"} lose${o.members === 1 ? "s" : ""} access now.`;
  const machines = o.machines
    ? `${o.machines} machine${o.machines === 1 ? " is" : "s are"} signed out now. A show already running on one keeps going; each must sign in again before its next launch, after you reactivate ${o.name}.`
    : "No machines are signed in.";
  return [`Suspend ${o.name}?`, people, machines, "Its join code and invites stop working."];
}

// ---- Grant form (R49, licence granters) ----

const form = $("grant-form");

function fillOrgPicker() {
  const sel = $("grant-org");
  if (!sel || sel.tagName !== "SELECT") return;
  const keep = sel.value;
  sel.replaceChildren(el("option", { value: "", text: "Choose an organisation" }), ...orgs.filter((o) => o.status === "active").map((o) => el("option", { value: o.id, text: o.name })));
  sel.value = keep;
}

function syncTarget() {
  const byEmail = $("grant-to-email").checked;
  $("grant-org-fields").hidden = byEmail;
  $("grant-email-fields").hidden = !byEmail;
}

function syncProduct() {
  const product = $("grant-product");
  const quantity = $("grant-quantity");
  if (product.value === "volt") {
    // Volt is on or off: quantity is always 1 (R49).
    quantity.value = "1";
    quantity.readOnly = true;
    $("grant-quantity-hint").textContent = "Volt is on or off, so this is always 1.";
  } else {
    quantity.readOnly = false;
    $("grant-quantity-hint").textContent = "";
  }
  form.querySelector("button[type=submit]").textContent = product.value === "volt" ? "Turn Volt on" : "Grant seats";
  summarise();
}

/** The live summary above the button: what this grant will do, and to whom, before it commits. */
function summarise() {
  const out = $("grant-summary");
  if (!out) return;
  const product = $("grant-product").value;
  const n = Number($("grant-quantity").value);
  const what = product === "volt" ? "Volt" : `${Number.isInteger(n) && n > 0 ? n : "?"} ${PRODUCT_NAME[product]} seat${n === 1 ? "" : "s"}`;
  const starts = $("grant-starts").value ? `from ${fmtTime(new Date($("grant-starts").value).toISOString())}` : "from now";
  const ends = $("grant-ends").value ? `until ${fmtTime(new Date($("grant-ends").value).toISOString())}` : "with no end";
  if ($("grant-to-email").checked) {
    const org = $("grant-new-org").value.trim() || "a new organisation";
    out.textContent = `Create ${org} with ${what}, ${starts}, ${ends}. You'll get a one-time owner link for ${$("grant-email").value.trim() || "them"}. It can't be revoked.`;
    return;
  }
  const picked = $("grant-org");
  const id = picked.value.trim();
  if (!id) {
    out.textContent = `${product === "volt" ? "Turn Volt on for" : `Grant ${what} to`} the organisation you choose, ${starts}, ${ends}.`;
    return;
  }
  // A platform admin picks from R44 and sees the name. A granter without that role types an id
  // nobody can read back to them here: it is checked when they grant.
  const name = orgName(id);
  const target = name || `organisation ${id} (the id is checked when you grant)`;
  out.textContent = product === "volt" ? `Turn Volt on for ${target}, ${starts}, ${ends}.` : `Grant ${what} to ${target}, ${starts}, ${ends}.`;
}

/** A datetime-local value as RFC 3339, or null when empty. */
function isoOf(input) {
  if (!input.value) return null;
  const t = new Date(input.value);
  return Number.isNaN(t.getTime()) ? "" : t.toISOString();
}

if (form) {
  for (const r of form.querySelectorAll('input[name="target"]')) r.addEventListener("change", syncTarget);
  $("grant-product").addEventListener("change", syncProduct);
  form.addEventListener("input", summarise);
  form.addEventListener("change", summarise);
  syncTarget();
  syncProduct();

  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const errs = ["grant-org", "grant-email", "grant-new-org", "grant-quantity", "grant-note"];
    for (const id of errs) fieldError($(id), $(`${id}-error`), "");
    fieldError($("grant-ends"), $("grant-dates-error"), "");
    flash($("grant-form-msg"), "", "");
    const byEmail = $("grant-to-email").checked;
    const product = $("grant-product").value;
    const quantity = product === "volt" ? 1 : Number($("grant-quantity").value);
    const body = { product, quantity, note: $("grant-note").value.trim() };
    const fail = (id, text, errId = `${id}-error`) => {
      fieldError($(id), $(errId), text);
      $(id).focus();
    };
    if (byEmail) {
      body.email = $("grant-email").value.trim();
      body.new_org_name = $("grant-new-org").value.trim();
      if (!body.email || !$("grant-email").checkValidity()) return fail("grant-email", "Enter their email address.");
      if (!body.new_org_name) return fail("grant-new-org", "Name the new organisation.");
    } else {
      body.org_id = $("grant-org").value.trim();
      if (!body.org_id) return fail("grant-org", "Choose an organisation.");
    }
    if (!Number.isInteger(quantity) || quantity < 1 || quantity > 1000) return fail("grant-quantity", "Enter a whole number from 1 to 1000.");
    const starts = isoOf($("grant-starts"));
    const ends = isoOf($("grant-ends"));
    if (starts === "" || ends === "") return fail("grant-ends", "Check the dates.", "grant-dates-error");
    if (starts) body.starts_at = starts;
    if (ends) body.ends_at = ends;
    if (!body.note) return fail("grant-note", "Add a note: why these seats.");
    const button = form.querySelector("button[type=submit]");
    busy(button, async () => {
      const r = await api("/api/platform/grants", body);
      if (!r.ok) {
        const e = r.data.error;
        const map = { "bad-email": "grant-email", "bad-name": "grant-new-org", "bad-quantity": "grant-quantity", "bad-note": "grant-note" };
        if (map[e]) return fail(map[e], errorText(e));
        if (e === "bad-starts-at" || e === "bad-ends-at") return fail("grant-ends", errorText(e), "grant-dates-error");
        if (r.status === 404 && !byEmail) return fail("grant-org", "There's no organisation with that id.");
        flash($("grant-form-msg"), "error", errorText(e, r.status));
        return;
      }
      const g = r.data.grant;
      form.reset();
      syncTarget();
      syncProduct();
      summarise();
      $("grant-new").open = false;
      if (r.data.invite_url) {
        showSecret($("grant-secret"), {
          noun: "link",
          what: `Owner link for ${body.new_org_name}, for ${body.email}: whoever opens it owns ${body.new_org_name}, with ${grantTitle(g)} on it.`,
          lines: [
            "Send it to them yourself; we don't email it. It works once, for 14 days.",
            "It can't be revoked. Ending the grant leaves the link working: it would create the organisation with no seats.",
          ],
          value: r.data.invite_url,
          label: "Owner link",
          onDone: () => $("grant-new").querySelector("summary").focus(),
        });
      } else {
        flash($("grants-msg"), "ok", `Granted ${grantTitle(g)} to ${orgName(g.org_id) || `organisation ${g.org_id}`}.`);
        $("grant-new").querySelector("summary").focus();
      }
      if (isAdmin) {
        await fetchOrgs();
        if (opened.has("orgs")) await loadOrgs();
        await loadGrants();
      }
    });
  });
}

go(location.hash.slice(1), false);
