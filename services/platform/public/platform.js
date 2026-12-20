// /platform: the platform console. Organisations (R44; Act as R45; suspend or reactivate R47) for
// platform admins; Grants (list R48 for platform admins; grant R49 and end R50 for licence
// granters). A grant to an email answers an invite link once: showSecret (console.js) shows it with
// Copy, and Done removes it. Nothing here stores it or puts it in a URL. Names are set with
// textContent only.
import { api, busy, el, fieldError, flash, notice, showSecret } from "/console.js";
import { errorText, fmtTime, grantState, PRODUCT_NAME, seatView, STATE_PILL } from "/org-model.js";

const main = document.getElementById("main");
const isAdmin = main.dataset.admin === "1";
const isGranter = main.dataset.granter === "1";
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

function confirmIn(panel, { text, label, danger = true, back, run, done }) {
  const yes = el("button", { class: `btn ${danger ? "btn-danger" : "btn-primary"} btn-small`, type: "button" }, label);
  const no = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Cancel");
  const err = el("div", { class: "flash" });
  panel.replaceChildren(el("div", { class: "confirm" }, ...[].concat(text).map((t) => el("p", { class: "confirm-text", text: t })), err, el("div", { class: "confirm-buttons" }, yes, no)));
  yes.focus();
  no.addEventListener("click", () => {
    panel.replaceChildren();
    if (back) back.focus();
  });
  yes.addEventListener("click", () =>
    busy(yes, async () => {
      const r = await run();
      if (!r.ok) {
        flash(err, "error", errorText(r.data.error, r.status));
        yes.focus();
        return;
      }
      panel.replaceChildren();
      await done(r);
    }),
  );
}

// ---- sections ----

const sections = [...document.querySelectorAll("section.sec")];
const links = [...document.querySelectorAll(".secnav a")];
const opened = new Set();
const loaders = { orgs: loadOrgs, grants: loadGrants };

function go(id, focus) {
  const target = sections.find((s) => s.id === id) ? id : sections[0].id;
  for (const s of sections) s.hidden = s.id !== target;
  for (const a of links) {
    if (a.getAttribute("href") === `#${target}`) a.setAttribute("aria-current", "page");
    else a.removeAttribute("aria-current");
  }
  if (!opened.has(target)) {
    opened.add(target);
    loaders[target]();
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
    el("p", { class: "rec-title" }, el("span", { text: o.name }), o.founding ? el("span", { class: "pill pill-off", text: "Founding" }) : null, suspended ? pill("pending", "Suspended") : null),
    meta(el("span", { text: `${o.members} member${o.members === 1 ? "" : "s"}` }), el("span", { class: "mono", text: o.id })),
    el("p", { class: `rec-note${seats.over ? " warn" : ""}`, text: seats.text }),
  ]);
  if (!suspended) {
    const act = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Act as", el("span", { class: "sr-only", text: ` ${o.name}` }));
    row.actions.append(act);
    act.addEventListener("click", () =>
      busy(act, async () => {
        const r = await api("/api/platform/act-as", { org_id: o.id });
        if (!r.ok) {
          flash(row.panel, "error", errorText(r.data.error, r.status));
          act.focus();
          return;
        }
        location.assign("/org");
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
    const status = el("button", { class: `btn ${suspended ? "btn-quiet" : "btn-danger"} btn-small`, type: "button" }, suspended ? "Reactivate" : "Suspend", el("span", { class: "sr-only", text: ` ${o.name}` }));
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
            text: `Suspend ${o.name}? Its members lose access and every one of its machines is signed out now. Reactivating later doesn't sign the machines back in.`,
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
  ]);
  if (isGranter && state !== "ended") {
    const end = el("button", { class: "btn btn-danger btn-small", type: "button" }, "End", el("span", { class: "sr-only", text: ` ${grantTitle(g)} for ${target}` }));
    row.actions.append(end);
    end.addEventListener("click", () => endGrant(g, row, end));
  }
  return row.li;
}

/** End = R50 now. It never touches machines (spec 8.4); the confirmation says so. */
function endGrant(g, row, back) {
  const lines = g.pending
    ? [
        "End this grant now? Ending a grant never touches machines.",
        "Its invite link stays open and can't be revoked; whoever opens it gets the organisation with this grant already ended.",
      ]
    : [
        "End this grant now? Ending a grant never touches machines: nobody is kicked, and machines holding its seats keep running until their lease ends.",
        "If that leaves fewer seats than machines using them, machines that sign in or check in run as a trial with a watermark until enough are released.",
      ];
  confirmIn(row.panel, {
    text: lines,
    label: "End grant",
    back,
    run: () => api(`/api/platform/grants/${encodeURIComponent(g.id)}/end`, {}),
    done: async () => {
      await loadGrants();
      flash($("grants-msg"), "ok", `Ended ${grantTitle(g)} for ${grantTarget(g)}.`);
      $("grants-title").focus();
    },
  });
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
      $("grant-new").open = false;
      if (r.data.invite_url) {
        showSecret($("grant-secret"), {
          title: "Invite link for the new organisation",
          lines: [
            "Copy it now and send it to them. It's shown only this once.",
            `Whoever opens it owns ${body.new_org_name}, with ${grantTitle(g)} on it. It works once, for 14 days, and can't be revoked.`,
          ],
          value: r.data.invite_url,
          label: "Invite link",
          onDone: () => $("grant-new").querySelector("summary").focus(),
        });
      } else {
        flash($("grants-msg"), "ok", `Granted ${grantTitle(g)} to ${orgName(g.org_id) || g.org_id}.`);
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
