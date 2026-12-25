// /org: the organisation console. One section shows at a time (the URL fragment names it, e.g.
// /org#machines); each loads its data the first time it opens. Routes: R12-R14 (overview, join code,
// rename), R15-R17 (people), R18-R20 (invites), R21-R23 (join requests), R24-R26 (shows), R27-R29
// (machines, release), R30-R32 (enrolment tokens), R33 (audit). What to say comes from
// org-model.js; every name from the API is set with textContent. Feedback appears next to the
// control that caused it; #status repeats it for screen readers.
//
// Secrets (an invite link, an enrolment token) appear once, in showSecret (console.js): Copy, then
// Done removes them. Nothing here stores them, puts them in a URL or asks for them again (the list
// routes never return them).
import { announce, api, busy, confirmIn as sharedConfirm, el, escapeCancels, fieldError, flash, notice, showSecret } from "/console.js";
import { ago, KIND_NAME, OS_NAME, releaseDone, releaseWarning } from "/activate-model.js";
import {
  addSeatsText,
  auditView,
  canRelease,
  CREW_NAME,
  emailView,
  errorText,
  fmtTime,
  inviteState,
  machineTier,
  overLines,
  releaseSeat,
  seatHeadline,
  tierTone,
  PRODUCT_NAME,
  productList,
  ROLE_NAME,
  seatView,
  showActions,
  showsText,
  slugFrom,
  STATE_PILL,
  TOKEN_LIFETIMES,
  tokenState,
  UNVERIFIED,
} from "/org-model.js";

const main = document.getElementById("main");
const role = main.dataset.role || "member";
const acting = main.dataset.acting === "1";
let orgName = main.dataset.org || "";
const support = main.dataset.support || "";
const meId = main.dataset.me || "";
const isAdmin = role !== "member";
const isOwner = role === "owner" && !acting;
const granter = main.dataset.granter === "1";
const $ = (id) => document.getElementById(id);

// ---- small builders ----

function pill(state, textOverride) {
  const [text, tone] = STATE_PILL[state] || [state, "off"];
  return el("span", { class: `pill pill-${tone}`, text: textOverride || text });
}

/** An email, tagged "not verified" when it is only a claim (Microsoft, or Google without proof). */
function emailNode(email, verified) {
  const v = emailView(email, verified);
  const span = el("span", { class: "rec-email" }, el("span", { class: "email", text: v.text }));
  if (v.unverified) span.append(" ", el("span", { class: "tag tag-unverified", text: UNVERIFIED }));
  return span;
}

function meta(...parts) {
  return el("p", { class: "rec-meta" }, ...parts.filter(Boolean).flatMap((p, i) => (i ? [el("span", { class: "dot", "aria-hidden": "true", text: "·" }), p] : [p])));
}

function emptyRow(list, text) {
  list.replaceChildren(el("li", { class: "rec rec-empty" }, el("p", { class: "muted", text })));
}

function failRow(list, r, retry) {
  const again = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Try again");
  again.addEventListener("click", () => busy(again, retry));
  list.replaceChildren(el("li", { class: "rec rec-empty" }, notice("error", errorText(r.data.error, r.status), el("p", {}, again))));
}

/** A row: main block, actions, and a panel below for an edit form or a confirmation. */
function rec(mainNodes, actionNodes = []) {
  const actions = el("div", { class: "rec-actions" }, ...actionNodes);
  const panel = el("div", { class: "rec-panel" });
  const li = el("li", { class: "rec" }, el("div", { class: "rec-main" }, ...mainNodes), actions, panel);
  return { li, actions, panel };
}

/** The shared inline confirmation (console.js) with this page's error wording. */
const confirmIn = (panel, o) => sharedConfirm(panel, { errorText, ...o });

function select(id, options, value) {
  const s = el("select", { class: "input", id });
  for (const [v, t] of options) {
    const o = el("option", { value: v, text: t });
    if (v === value) o.selected = true;
    s.append(o);
  }
  return s;
}

function field(labelText, control, hintText) {
  const wrap = el("div", { class: "field" }, el("label", { for: control.id, text: labelText }), control);
  if (hintText) {
    const hint = el("p", { class: "hint", id: `${control.id}-hint`, text: hintText });
    control.setAttribute("aria-describedby", hint.id);
    wrap.append(hint);
  }
  return wrap;
}

let seq = 0;

/**
 * The membership fields used by invites (R19), join-request approval (R22) and People edits (R16):
 * role, crew role, products and show access. read() gives the API body fields.
 */
function membershipFields(init, shows) {
  const p = `mf${++seq}`;
  const roles = [["member", "Member"], ["admin", "Admin"]];
  if (isOwner || init.org_role === "owner") roles.push(["owner", "Owner"]);
  const roleSel = select(`${p}-role`, roles, init.org_role || "member");
  if (!isOwner && init.org_role === "owner") roleSel.disabled = true;
  const crewSel = select(`${p}-crew`, [["", "None"], ...Object.entries(CREW_NAME)], init.crew_role || "");
  const products = el("fieldset", { class: "checks" }, el("legend", { text: "Products" }));
  for (const [v, t] of [["pro", "Pro"], ["edge", "Edge"], ["volt", "Volt"], ["connect", "Connect"]]) {
    const box = el("input", { type: "checkbox", id: `${p}-prod-${v}`, value: v });
    box.checked = (init.products || []).includes(v);
    products.append(el("label", { class: "check", for: box.id }, box, ` ${t}`));
  }
  products.append(el("p", { class: "hint", text: "What they can use, and approve machines for." }));

  const usable = shows.filter((s) => !s.archived || (init.shows || []).includes(s.id));
  const every = el("input", { type: "radio", name: `${p}-scope`, id: `${p}-every`, value: "every" });
  const some = el("input", { type: "radio", name: `${p}-scope`, id: `${p}-some`, value: "some" });
  const limited = Array.isArray(init.shows);
  every.checked = !limited;
  some.checked = limited;
  const list = el("div", { class: "check-list", id: `${p}-shows` });
  for (const s of usable) {
    const box = el("input", { type: "checkbox", id: `${p}-show-${s.id}`, value: s.id });
    box.checked = limited && init.shows.includes(s.id);
    list.append(el("label", { class: "check", for: box.id }, box, ` ${s.name}${s.archived ? " (archived)" : ""}`));
  }
  if (!usable.length) list.append(el("p", { class: "hint", text: "This organisation has no shows yet, so this means no shows." }));
  const sync = () => (list.hidden = !some.checked);
  every.addEventListener("change", sync);
  some.addEventListener("change", sync);
  sync();
  const scope = el(
    "fieldset",
    { class: "checks" },
    el("legend", { text: "Shows" }),
    el("label", { class: "check", for: every.id }, every, " Every show, including new ones"),
    el("label", { class: "check", for: some.id }, some, " Only these shows"),
    list,
  );
  const node = el(
    "div",
    { class: "mfields" },
    el("div", { class: "two" }, field("Role", roleSel), field("Crew role", crewSel)),
    el("p", { class: "hint", text: "Admins manage people, machines and shows. Only owners can make, change or remove owners." }),
    products,
    scope,
  );
  return {
    node,
    first: roleSel.disabled ? crewSel : roleSel,
    read() {
      return {
        org_role: roleSel.value,
        crew_role: crewSel.value || null,
        products: [...products.querySelectorAll("input:checked")].map((b) => b.value),
        shows: some.checked ? [...list.querySelectorAll("input:checked")].map((b) => b.value) : null,
      };
    },
  };
}

function membershipSummary(m, names) {
  const crew = m.crew_role ? CREW_NAME[m.crew_role] || m.crew_role : null;
  return [ROLE_NAME[m.org_role] || m.org_role, crew, productList(m.products), showsText(m.shows, names)].filter(Boolean).join(" · ");
}

// ---- shared data (each read once, refreshed after a change) ----

const cache = {};
function load(key, path) {
  if (!cache[key]) {
    cache[key] = api(path).then((r) => {
      if (!r.ok) delete cache[key];
      return r;
    });
  }
  return cache[key];
}
const getOrg = () => load("org", "/api/org");
const getShows = () => load("shows", "/api/org/shows");
const getPeople = () => load("people", "/api/org/people");
const getMachines = () => load("machines", "/api/org/machines");
function refresh(...keys) {
  for (const k of keys) delete cache[k];
}
async function showList() {
  const r = await getShows();
  return r.ok && Array.isArray(r.data.shows) ? r.data.shows : [];
}
async function showNames() {
  return new Map((await showList()).map((s) => [s.id, s.name]));
}

// ---- sections and navigation ----

const sections = [...document.querySelectorAll("section.sec")];
const links = [...document.querySelectorAll(".secnav a")];
// Explicit dispatch: the section id comes from location.hash, so no object or Map lookup can
// turn it into a call (CodeQL js/unvalidated-dynamic-method-call).
function loadSection(id) {
  switch (id) {
    case "overview": return loadOverview();
    case "people": return loadPeople();
    case "requests": return loadRequests();
    case "invites": return loadInvites();
    case "shows": return loadShows();
    case "machines": return loadMachines();
    case "tokens": return loadTokens();
    case "audit": return loadAudit();
    default: return undefined;
  }
}
const opened = new Set();

function go(id, focus) {
  const target = sections.find((s) => s.id === id) ? id : sections[0] && sections[0].id;
  if (!target) return;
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


// ---- Overview (R12-R14) ----

async function loadOverview() {
  const r = await getOrg();
  const box = $("seats");
  if (!r.ok) {
    box.replaceChildren(notice("error", errorText(r.data.error, r.status)));
    return;
  }
  renderSeats(box, r.data.seats);
  if (r.data.join_code && $("join-code")) $("join-code").textContent = r.data.join_code;
  renderMe(r.data.me);
}

function renderSeats(box, seats) {
  const v = seatView(seats);
  const cards = el("div", { class: "seats" });
  for (const row of v.rows) {
    const nums = el("dl", { class: "seat-nums" });
    for (const [label, n] of [
      ["Purchased", row.purchased],
      ["Granted", row.granted],
      ["In use", row.in_use],
      ["Available", row.available],
    ]) {
      nums.append(el("div", {}, el("dt", { text: label }), el("dd", { class: row.over && label === "In use" ? "over" : "", text: String(n) })));
    }
    const head = seatHeadline(row);
    const headline = el(
      "p",
      { class: `seat-headline seat-${head.state}` },
      el("span", { text: head.text }),
      head.pill ? el("span", { class: `pill ${head.state === "over" ? "pill-warn" : head.state === "full" ? "pill-off" : "pill-live"}`, text: head.pill }) : null,
    );
    cards.append(el("div", { class: `seat${row.over ? " is-over" : ""}` }, el("h4", { text: row.name }), headline, nums));
  }
  const volt = el("p", { class: "seat-volt" }, el("span", { class: "seat-volt-name", text: "Volt" }), el("span", { class: `pill ${v.volt ? "pill-live" : "pill-off"}`, text: v.volt ? "On" : "Off" }), el("span", { class: "muted", text: v.volt ? "Volt servers can sign in." : "Volt servers can't sign in until Volt is granted." }));
  const notes = el("div", { class: "seat-notes" });
  for (const row of v.rows.filter((x) => x.over)) {
    const lines = overLines(row, orgName, acting ? "acting" : isAdmin ? "admin" : "member").map((t) => el("p", { text: t }));
    if (isAdmin) {
      lines.push(el("p", {}, "To bring it down, release machines you no longer use under ", el("a", { href: "#machines", text: "Machines" }), "."));
    }
    notes.append(notice("warn", ...lines));
  }
  const full = v.rows.filter((x) => !x.over && x.available === 0);
  if (full.length) {
    const names = full.map((x) => x.name).join(" and ");
    const add = addSeatsText(support, isAdmin, acting, granter);
    const addLine = el("p", {}, add.before, add.link ? (add.link.href ? el("a", { href: add.link.href, text: add.link.text }) : add.link.text) : null, add.after);
    notes.append(notice("info", `No free ${names} seats. A machine that signs in now runs as a trial with a watermark on its outputs.`, addLine));
  }
  box.replaceChildren(cards, volt, notes);
}

async function renderMe(me) {
  const dl = $("me");
  const names = await showNames();
  const rows = acting
    ? [
        ["Access", "Admin, as CoreVideo support"],
        ["Products", "None. Support takes no seats."],
      ]
    : [
        ["Role", ROLE_NAME[me.org_role] || me.org_role],
        ["Crew role", me.crew_role ? CREW_NAME[me.crew_role] || me.crew_role : "None"],
        ["Products", productList(me.products)],
        ["Shows", showsText(me.shows, names)],
      ];
  dl.replaceChildren(...rows.flatMap(([k, v]) => [el("dt", { text: k }), el("dd", { text: v })]));
}

const rotate = $("rotate-code");
if (rotate) {
  rotate.addEventListener("click", () => {
    confirmIn($("rotate-confirm"), {
      text: "Change the join code? The old code stops working at once. Requests already made stay.",
      label: "Change code now",
      danger: false,
      back: rotate,
      run: () => api("/api/org/join-code/rotate", {}),
      done: async (r) => {
        if (r.data.join_code) $("join-code").textContent = r.data.join_code;
        refresh("org");
        flash($("overview-msg"), "ok", "Join code changed. The old one no longer works.");
        rotate.focus();
      },
    });
  });
}

const renameForm = $("rename-form");
if (renameForm) {
  renameForm.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const input = $("org-name");
    const name = input.value.trim();
    if (!name) {
      fieldError(input, $("org-name-error"), "Enter a name.");
      input.focus();
      return;
    }
    busy(renameForm.querySelector("button"), async () => {
      const r = await api("/api/org", { name });
      if (!r.ok) {
        fieldError(input, $("org-name-error"), errorText(r.data.error, r.status));
        input.focus();
        return;
      }
      fieldError(input, $("org-name-error"), "");
      orgName = r.data.org.name;
      document.querySelector(".console-head h1").textContent = orgName;
      document.title = `${orgName} · CoreVideo`;
      const opt = document.querySelector("#org-switch-pick option[value='']");
      if (opt && !acting) opt.textContent = orgName;
      $("rename").open = false;
      flash($("overview-msg"), "ok", `Renamed to ${orgName}.`);
      $("rename").querySelector("summary").focus();
    });
  });
}

// ---- People (R15-R17) ----

async function loadPeople() {
  const list = $("people-list");
  const [r, names, shows] = await Promise.all([getPeople(), showNames(), showList()]);
  if (!r.ok) return failRow(list, r, () => (refresh("people"), loadPeople()));
  const people = r.data.people || [];
  if (!people.length) return emptyRow(list, "Nobody here yet.");
  list.replaceChildren(...people.map((p) => personRow(p, names, shows)));
}

function personRow(p, names, shows) {
  const self = p.person_id === meId && !acting;
  const lockedOwner = p.org_role === "owner" && !isOwner;
  const status = p.status === "suspended" ? el("span", { class: "pill pill-warn", text: "Suspended" }) : null;
  const title = el("p", { class: "rec-title" }, el("span", { text: p.name || p.email || "Unnamed" }), self ? el("span", { class: "pill pill-off", text: "You" }) : null, status);
  const lines = [
    title,
    emailNode(p.email, p.email_verified),
    meta(el("span", { text: membershipSummary(p, names) })),
    meta(el("span", { text: p.last_sign_in_at ? `Last signed in ${fmtTime(p.last_sign_in_at)}` : "Never signed in" })),
  ];
  if (self) lines.push(meta(el("span", { text: "Another admin or owner can change your membership." })));
  else if (lockedOwner) lines.push(meta(el("span", { text: "Only an owner can change an owner." })));
  const actions = [];
  const row = rec(lines, actions);
  if (!self && !lockedOwner) {
    const label = p.name || p.email || "this person";
    const edit = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, "Edit", el("span", { class: "sr-only", text: ` ${label}` }));
    const suspend = el("button", { class: "btn btn-quiet btn-small", type: "button" }, p.status === "suspended" ? "Reactivate" : "Suspend", el("span", { class: "sr-only", text: ` ${label}` }));
    const remove = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, "Remove", el("span", { class: "sr-only", text: ` ${label}` }));
    row.actions.append(edit, suspend, remove);
    const path = `/api/org/people/${encodeURIComponent(p.person_id)}`;
    const after = async (msg) => {
      refresh("people");
      await loadPeople();
      flash($("people-msg"), "ok", msg);
      $("people-title").focus();
    };
    edit.addEventListener("click", () => {
      if (edit.getAttribute("aria-expanded") === "true") {
        row.panel.replaceChildren();
        edit.setAttribute("aria-expanded", "false");
        return;
      }
      edit.setAttribute("aria-expanded", "true");
      const mf = membershipFields(p, shows);
      const err = el("div", { class: "flash" });
      const save = el("button", { class: "btn btn-primary btn-small", type: "submit" }, "Save");
      const cancel = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Cancel");
      const form = el("form", { class: "stack edit", novalidate: true }, mf.node, err, el("div", { class: "actions" }, save, cancel));
      row.panel.replaceChildren(form);
    escapeCancels(form, () => cancel.click());
      mf.first.focus();
      cancel.addEventListener("click", () => {
        row.panel.replaceChildren();
        edit.setAttribute("aria-expanded", "false");
        edit.focus();
      });
      form.addEventListener("submit", (ev) => {
        ev.preventDefault();
        const next = mf.read();
        const patch = {};
        if (next.org_role !== p.org_role) patch.org_role = next.org_role;
        if ((next.crew_role || null) !== (p.crew_role || null)) patch.crew_role = next.crew_role;
        if (JSON.stringify([...next.products].sort()) !== JSON.stringify([...(p.products || [])].sort())) patch.products = next.products;
        if (JSON.stringify(next.shows) !== JSON.stringify(p.shows)) patch.shows = next.shows;
        if (!Object.keys(patch).length) {
          flash(err, "info", "Nothing changed.");
          return;
        }
        busy(save, async () => {
          const r = await api(path, patch);
          if (!r.ok) {
            flash(err, "error", errorText(r.data.error, r.status));
            save.focus();
            return;
          }
          await after(`Saved ${label}'s membership.`);
        });
      });
    });
    suspend.addEventListener("click", () => {
      if (p.status === "suspended") {
        busy(suspend, async () => {
          const r = await api(path, { status: "active" });
          if (!r.ok) return flash(row.panel, "error", errorText(r.data.error, r.status));
          await after(`${label} can use ${orgName} again.`);
        });
        return;
      }
      confirmIn(row.panel, {
        text: `Suspend ${label}? They lose access to ${orgName} now, and their open invites are revoked. Machines keep running.`,
        label: `Suspend ${label}`,
        back: suspend,
        run: () => api(path, { status: "suspended" }),
        done: () => after(`Suspended ${label}.`),
      });
    });
    remove.addEventListener("click", () =>
      confirmIn(row.panel, {
        text: `Remove ${label} from ${orgName}? They lose access now, and their open invites are revoked. Machines keep running.`,
        label: `Remove ${label}`,
        back: remove,
        run: () => api(`${path}/remove`, {}),
        done: () => after(`Removed ${label}.`),
      }),
    );
  }
  return row.li;
}

// ---- Join requests (R21-R23) ----

async function countRequests() {
  const r = await api("/api/org/join-requests");
  if (r.ok) setCount((r.data.requests || []).filter((x) => x.status === "pending").length);
}

function setCount(n) {
  const c = $("requests-count");
  if (!c) return;
  c.hidden = n === 0;
  c.replaceChildren(String(n), el("span", { class: "sr-only", text: " waiting" }));
}

async function loadRequests() {
  const list = $("requests-list");
  const [r, shows] = await Promise.all([api("/api/org/join-requests"), showList()]);
  if (!r.ok) return failRow(list, r, loadRequests);
  const requests = r.data.requests || [];
  setCount(requests.filter((x) => x.status === "pending").length);
  if (!requests.length) return emptyRow(list, "No join requests. Share your join code from Overview to get some.");
  list.replaceChildren(...requests.map((q) => requestRow(q, shows)));
}

function requestRow(r, shows) {
  const label = r.person.name || r.person.email || "This person";
  const state = r.status === "pending" ? pill("pending", "Waiting") : pill(r.status === "approved" ? "active" : "ended", r.status === "approved" ? "Approved" : "Declined");
  const lines = [el("p", { class: "rec-title" }, el("span", { text: label }), state), emailNode(r.person.email, r.person.email_verified), meta(el("span", { text: `Asked ${fmtTime(r.created_at)}` }))];
  const v = emailView(r.person.email, r.person.email_verified);
  if (r.status === "pending" && v.unverified) lines.push(el("p", { class: "hint", text: "This address isn't verified, so it may not be theirs. Approve only someone you know." }));
  const row = rec(lines);
  if (r.status !== "pending") return row.li;
  const approve = el("button", { class: "btn btn-primary btn-small", type: "button", "aria-expanded": "false" }, "Approve", el("span", { class: "sr-only", text: ` ${label}` }));
  const decline = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Decline", el("span", { class: "sr-only", text: ` ${label}` }));
  row.actions.append(approve, decline);
  const after = async (msg) => {
    await loadRequests();
    refresh("people");
    flash($("requests-msg"), "ok", msg);
    $("requests-title").focus();
  };
  approve.addEventListener("click", () => {
    approve.setAttribute("aria-expanded", "true");
    const mf = membershipFields({ org_role: "member", crew_role: null, products: ["pro"], shows: null }, shows);
    const err = el("div", { class: "flash" });
    const save = el("button", { class: "btn btn-primary btn-small", type: "submit" }, `Approve ${label}`);
    const cancel = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Cancel");
    const form = el("form", { class: "stack edit", novalidate: true }, el("p", { class: "confirm-text", text: `Choose ${label}'s membership in ${orgName}.` }), mf.node, err, el("div", { class: "actions" }, save, cancel));
    row.panel.replaceChildren(form);
    escapeCancels(form, () => cancel.click());
    mf.first.focus();
    cancel.addEventListener("click", () => {
      row.panel.replaceChildren();
      approve.setAttribute("aria-expanded", "false");
      approve.focus();
    });
    form.addEventListener("submit", (ev) => {
      ev.preventDefault();
      busy(save, async () => {
        const res = await api(`/api/org/join-requests/${encodeURIComponent(r.id)}/approve`, mf.read());
        if (!res.ok) {
          flash(err, "error", errorText(res.data.error, res.status));
          save.focus();
          return;
        }
        await after(`${label} is in ${orgName}.`);
      });
    });
  });
  decline.addEventListener("click", () =>
    busy(decline, async () => {
      const res = await api(`/api/org/join-requests/${encodeURIComponent(r.id)}/decline`, {});
      if (!res.ok) {
        flash(row.panel, "error", errorText(res.data.error, res.status));
        decline.focus();
        return;
      }
      await after(`Declined ${label}'s request. They can ask again.`);
    }),
  );
  return row.li;
}

// ---- Invites (R18-R20) ----

let inviteFields = null;

async function loadInvites() {
  const shows = await showList();
  if (!inviteFields) {
    inviteFields = membershipFields({ org_role: "member", crew_role: null, products: ["pro"], shows: null }, shows);
    $("invite-fields").replaceChildren(inviteFields.node);
  }
  await listInvites(shows);
}

async function listInvites(shows) {
  const list = $("invites-list");
  const r = await api("/api/org/invites");
  if (!r.ok) return failRow(list, r, () => listInvites(shows));
  const names = new Map(shows.map((s) => [s.id, s.name]));
  const now = Date.now();
  const invites = r.data.invites || [];
  if (!invites.length) return emptyRow(list, "No invites yet.");
  list.replaceChildren(
    ...invites.map((inv) => {
      const state = inviteState(inv, now);
      const who = inv.email || "Anyone with the link";
      const when =
        state === "used" ? `Used ${fmtTime(inv.used_at)}` : state === "revoked" ? `Revoked ${fmtTime(inv.revoked_at)}` : state === "expired" ? `Expired ${fmtTime(inv.expires_at)}` : `Open until ${fmtTime(inv.expires_at)}`;
      const row = rec([el("p", { class: "rec-title" }, el("span", { text: who }), pill(state)), meta(el("span", { text: membershipSummary(inv, names) })), meta(el("span", { text: when }))]);
      if (state === "open") {
        // New link (R69): the same invite with a new token; the old link stops working now.
        const fresh = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "New link", el("span", { class: "sr-only", text: ` for ${who}` }));
        row.actions.append(fresh);
        fresh.addEventListener("click", () =>
          confirmIn(row.panel, {
            text: `New link for ${who}? The old link stops working now.`,
            label: "New link",
            danger: false,
            back: fresh,
            run: () => api(`/api/org/invites/${encodeURIComponent(inv.id)}/rotate`, {}),
            done: async (r) => {
              showSecret($("invite-secret"), {
                noun: "link",
                what: `Invite link for ${who}`,
                value: r.data.url,
                label: "Invite link",
                onDone: () => $("invites-title").focus(),
              });
              await listInvites(shows);
            },
          }),
        );
        const revoke = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, "Revoke", el("span", { class: "sr-only", text: ` invite for ${who}` }));
        row.actions.append(revoke);
        revoke.addEventListener("click", () =>
          confirmIn(row.panel, {
            text: "Revoke this invite? Its link stops working now.",
            label: "Revoke invite",
            back: revoke,
            run: () => api(`/api/org/invites/${encodeURIComponent(inv.id)}/revoke`, {}),
            done: async () => {
              await listInvites(shows);
              flash($("invites-msg"), "ok", `Revoked the invite for ${who}.`);
              $("invites-title").focus();
            },
          }),
        );
      }
      return row.li;
    }),
  );
}

const inviteForm = $("invite-form");
if (inviteForm) {
  inviteForm.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const emailInput = $("invite-email");
    const email = emailInput.value.trim();
    fieldError(emailInput, $("invite-email-error"), "");
    if (email && !emailInput.checkValidity()) {
      fieldError(emailInput, $("invite-email-error"), errorText("bad-email"));
      emailInput.focus();
      return;
    }
    const body = { ...inviteFields.read() };
    if (email) body.email = email;
    const button = inviteForm.querySelector("button[type=submit]");
    busy(button, async () => {
      const r = await api("/api/org/invites", body);
      if (!r.ok) {
        if (r.data.error === "bad-email" || r.data.error === "invite-open") {
          fieldError(emailInput, $("invite-email-error"), errorText(r.data.error));
          emailInput.focus();
        } else flash($("invite-form-msg"), "error", errorText(r.data.error, r.status));
        return;
      }
      flash($("invite-form-msg"), "", "");
      const roleName = ROLE_NAME[body.org_role] || body.org_role;
      $("invite-new").open = false;
      inviteForm.reset();
      inviteFields = null;
      const shows = await showList();
      inviteFields = membershipFields({ org_role: "member", crew_role: null, products: ["pro"], shows: null }, shows);
      $("invite-fields").replaceChildren(inviteFields.node);
      showSecret($("invite-secret"), {
        noun: "link",
        what: `Invite link for ${body.email || "anyone with the link"}: joins ${orgName} as ${roleName}.`,
        lines: [`Send it to them yourself; we don't email it. It works once, until ${fmtTime(r.data.invite.expires_at)}. You can revoke it below.`],
        value: r.data.url,
        label: "Invite link",
        onDone: () => $("invite-new").querySelector("summary").focus(),
      });
      await listInvites(shows);
    });
  });
}

// ---- Shows (R24-R26) ----

async function loadShows() {
  const list = $("shows-list");
  const r = await getShows();
  if (!r.ok) return failRow(list, r, () => (refresh("shows"), loadShows()));
  const shows = r.data.shows || [];
  if (!shows.length) return emptyRow(list, isAdmin ? "No shows yet. Create one above." : "You don't have any shows yet. Ask an admin.");
  const live = shows.filter((s) => !s.archived);
  const archived = shows.filter((s) => s.archived);
  list.replaceChildren(...[...live, ...archived].map(showRow));
}

function showRow(s) {
  const machines = s.machines && s.machines.length ? `Machines: ${s.machines.map((m) => m.name).join(", ")}` : "No machines attached";
  const lines = [
    el("p", { class: "rec-title" }, el("span", { text: s.name }), s.archived ? pill("ended", "Archived") : null),
    meta(el("span", { class: "mono", text: s.slug }), s.mukana_event ? el("span", { text: `Mukana ${s.mukana_event}` }) : null),
    meta(el("span", { text: machines })),
  ];
  const row = rec(lines);
  const actions = showActions(s, { admin: isAdmin });
  if (!actions.length) return row.li;
  const path = `/api/org/shows/${encodeURIComponent(s.id)}`;
  const after = async (msg) => {
    refresh("shows");
    await loadShows();
    flash($("shows-msg"), "ok", msg);
    $("shows-title").focus();
  };
  const action = (id) => actions.find((a) => a.id === id);
  const ic = action("intercom");
  const intercom = ic ? el("a", { class: "btn btn-quiet btn-small", href: ic.href }, ic.label, el("span", { class: "sr-only", text: ` ${s.name}` })) : null;
  const edit = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, action("edit").label, el("span", { class: "sr-only", text: ` ${s.name}` }));
  const archive = el("button", { class: "btn btn-quiet btn-small", type: "button" }, action("archive").label, el("span", { class: "sr-only", text: ` ${s.name}` }));
  row.actions.append(...[intercom, edit, archive].filter(Boolean));
  edit.addEventListener("click", () => {
    edit.setAttribute("aria-expanded", "true");
    const p = `se${++seq}`;
    const name = el("input", { class: "input", id: `${p}-name`, maxlength: "80" });
    name.value = s.name;
    const slug = el("input", { class: "input mono", id: `${p}-slug`, maxlength: "48", spellcheck: "false", autocapitalize: "off" });
    slug.value = s.slug;
    const muk = el("input", { class: "input mono", id: `${p}-muk`, maxlength: "64", spellcheck: "false", autocapitalize: "off" });
    muk.value = s.mukana_event || "";
    const err = el("div", { class: "flash" });
    const save = el("button", { class: "btn btn-primary btn-small", type: "submit" }, "Save");
    const cancel = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Cancel");
    const form = el(
      "form",
      { class: "stack edit", novalidate: true },
      field("Name", name),
      field("Address", slug, "Changing it frees the old address for other organisations after 90 days."),
      field("Mukana event (optional)", muk),
      err,
      el("div", { class: "actions" }, save, cancel),
    );
    row.panel.replaceChildren(form);
    escapeCancels(form, () => cancel.click());
    name.focus();
    cancel.addEventListener("click", () => {
      row.panel.replaceChildren();
      edit.setAttribute("aria-expanded", "false");
      edit.focus();
    });
    form.addEventListener("submit", (ev) => {
      ev.preventDefault();
      const patch = {};
      if (name.value.trim() !== s.name) patch.name = name.value.trim();
      if (slug.value.trim() !== s.slug) patch.slug = slug.value.trim();
      const m = muk.value.trim() || null;
      if (m !== (s.mukana_event || null)) patch.mukana_event = m;
      if (!Object.keys(patch).length) return flash(err, "info", "Nothing changed.");
      busy(save, async () => {
        const r = await api(path, patch);
        if (!r.ok) {
          flash(err, "error", errorText(r.data.error, r.status));
          save.focus();
          return;
        }
        await after(`Saved ${r.data.show.name}.`);
      });
    });
  });
  archive.addEventListener("click", () => {
    if (s.archived) {
      busy(archive, async () => {
        const r = await api(path, { archived: false });
        if (!r.ok) return flash(row.panel, "error", errorText(r.data.error, r.status));
        await after(`${s.name} is back.`);
      });
      return;
    }
    confirmIn(row.panel, {
      text: `Archive ${s.name}? No machine or token can be attached to it any more. Its address stays reserved for it.`,
      label: `Archive ${s.name}`,
      back: archive,
      run: () => api(path, { archived: true }),
      done: () => after(`Archived ${s.name}.`),
    });
  });
  return row.li;
}

const showForm = $("show-form");
if (showForm) {
  const name = $("show-name");
  const slug = $("show-slug");
  let slugTouched = false;
  slug.addEventListener("input", () => (slugTouched = slug.value !== ""));
  name.addEventListener("input", () => {
    if (!slugTouched) slug.value = slugFrom(name.value);
  });
  showForm.addEventListener("submit", (ev) => {
    ev.preventDefault();
    fieldError(name, $("show-name-error"), "");
    fieldError(slug, $("show-slug-error"), "");
    if (!name.value.trim()) {
      fieldError(name, $("show-name-error"), "Enter a name.");
      name.focus();
      return;
    }
    if (!slug.value.trim()) {
      fieldError(slug, $("show-slug-error"), "Enter an address.");
      slug.focus();
      return;
    }
    const body = { name: name.value.trim(), slug: slug.value.trim(), mukana_event: $("show-mukana").value.trim() || null };
    busy(showForm.querySelector("button[type=submit]"), async () => {
      const r = await api("/api/org/shows", body);
      if (!r.ok) {
        const e = r.data.error;
        if (e === "bad-name") {
          fieldError(name, $("show-name-error"), errorText(e));
          name.focus();
        } else if (e === "bad-slug" || e === "slug-taken") {
          fieldError(slug, $("show-slug-error"), errorText(e));
          slug.focus();
        } else flash($("show-form-msg"), "error", errorText(e, r.status));
        return;
      }
      showForm.reset();
      slugTouched = false;
      $("show-new").open = false;
      refresh("shows");
      await loadShows();
      flash($("shows-msg"), "ok", `Created ${r.data.show.name}.`);
      $("show-new").querySelector("summary").focus();
    });
  });
}

// ---- Machines (R27-R29) ----

const showAll = $("machines-all");
if (showAll) showAll.addEventListener("change", () => loadMachines());
const productFilter = $("machines-product");
if (productFilter) productFilter.addEventListener("change", () => loadMachines());

async function loadMachines() {
  const list = $("machines-list");
  const [r, o, shows, people] = await Promise.all([getMachines(), getOrg(), showList(), getPeople()]);
  if (!r.ok) return failRow(list, r, () => (refresh("machines"), loadMachines()));
  const names = new Map(shows.map((s) => [s.id, s.name]));
  const who = new Map(people.ok ? (people.data.people || []).map((p) => [p.person_id, p.name || p.email]) : []);
  const over = o.ok ? seatView(o.data.seats).rows.filter((x) => x.over) : [];
  const overBox = $("machines-over");
  overBox.replaceChildren(
    ...over.map((row) =>
      notice(
        "warn",
        overLines(row, orgName)[0],
        `Machines holding ${row.name} seats are listed first, the longest unseen first. Release the ones you no longer use.`,
        el("p", {}, el("a", { href: "#overview", text: "What happens while you're over" })),
      ),
    ),
  );
  let machines = r.data.machines || [];
  const all = machines.length;
  if (!showAll.checked) machines = machines.filter((m) => m.status === "active" || m.status === "pending");
  if (productFilter.value) machines = machines.filter((m) => m.product === productFilter.value);
  if (over.length) {
    const overProducts = new Set(over.map((x) => x.product));
    const key = (m) => (m.last_seen_at ? Date.parse(m.last_seen_at) : -Infinity);
    const holds = (m) => m.lease && overProducts.has(m.product);
    machines = [...machines.filter(holds).sort((a, b) => key(a) - key(b)), ...machines.filter((m) => !holds(m))];
  }
  if (!machines.length) {
    if (productFilter.value) return emptyRow(list, `No ${PRODUCT_NAME[productFilter.value] || ""} machines to show.`);
    return emptyRow(list, all ? "No machines are signed in. Turn on the option above to see the others." : "No machines yet. Sign one in from the CoreVideo app, or make an enrolment token.");
  }
  const now = Date.now();
  const head = el(
    "li",
    { class: "rec rec-head", "aria-hidden": "true" },
    el("div", { class: "rec-main" }, ...["Machine", "Product", "Show", "Last seen"].map((t) => el("span", { text: t }))),
  );
  list.replaceChildren(head, ...machines.map((m) => machineRow(m, names, who, shows, now)));
}

function machineRow(m, names, who, shows, now) {
  const t = machineTier(m);
  const product = PRODUCT_NAME[m.product] || m.product;
  const by = m.signed_in_by ? (m.signed_in_by.startsWith("et_") ? "an enrolment token" : who.get(m.signed_in_by) || "someone no longer here") : null;
  // Four cells: they stack on a phone and line up as columns on a wide screen.
  const lines = [
    el(
      "div",
      { class: "cell cell-name" },
      el("p", { class: "rec-title" }, el("span", { text: m.name }), el("span", { class: `pill pill-${tierTone(t)}`, text: t.label })),
      t.detail ? el("p", { class: `rec-note${t.tier === "trial" ? " warn" : ""}`, text: t.detail }) : null,
    ),
    el("div", { class: "cell" }, meta(el("span", { text: product }), el("span", { text: OS_NAME[String(m.os).toLowerCase()] || m.os }), el("span", { text: KIND_NAME[m.kind] || m.kind }))),
    el("div", { class: "cell" }, meta(el("span", { text: m.show_id ? `Show: ${names.get(m.show_id) || "an archived show"}` : "Every show" }))),
    el("div", { class: "cell" }, meta(el("span", { text: ago(m.last_seen_at, now) })), by ? meta(el("span", { text: `Signed in by ${by}` })) : null),
  ];
  const row = rec(lines);
  row.li.classList.add("rec-machine");
  if (m.status !== "active" && m.status !== "pending") return row.li;
  const edit = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, "Edit", el("span", { class: "sr-only", text: ` ${m.name}` }));
  row.actions.append(edit);
  const after = async (msg) => {
    refresh("machines", "org", "shows");
    await loadMachines();
    flash($("machines-msg"), "ok", msg);
    $("machines-title").focus();
  };
  if (canRelease(m)) {
    const release = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, "Release", el("span", { class: "sr-only", text: ` ${m.name}` }));
    row.actions.append(release);
    release.addEventListener("click", () =>
      confirmIn(row.panel, {
        // Tier-correct: only a licensed Pro or Edge machine frees a seat (trial and Volt hold none).
        text: releaseWarning(m.name, releaseSeat(m)),
        label: `Release ${m.name}`,
        back: release,
        run: () => api(`/api/org/machines/${encodeURIComponent(m.id)}/release`, {}),
        done: () => after(releaseDone(m.name, releaseSeat(m))),
      }),
    );
  }
  edit.addEventListener("click", () => {
    edit.setAttribute("aria-expanded", "true");
    const p = `me${++seq}`;
    const name = el("input", { class: "input", id: `${p}-name`, maxlength: "80" });
    name.value = m.name;
    const kind = select(`${p}-kind`, [["venue", "Venue machine"], ["cloud", "Cloud machine"]], m.kind);
    const showSel = select(`${p}-show`, [["", "Every show"], ...shows.filter((s) => !s.archived).map((s) => [s.id, s.name])], m.show_id || "");
    const err = el("div", { class: "flash" });
    const save = el("button", { class: "btn btn-primary btn-small", type: "submit" }, "Save");
    const cancel = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Cancel");
    const form = el(
      "form",
      { class: "stack edit", novalidate: true },
      field("Name", name),
      el("div", { class: "two" }, field("Kind", kind, "Applies when it next checks in."), field("Show", showSel, "Applies within the hour.")),
      err,
      el("div", { class: "actions" }, save, cancel),
    );
    row.panel.replaceChildren(form);
    escapeCancels(form, () => cancel.click());
    name.focus();
    cancel.addEventListener("click", () => {
      row.panel.replaceChildren();
      edit.setAttribute("aria-expanded", "false");
      edit.focus();
    });
    form.addEventListener("submit", (ev) => {
      ev.preventDefault();
      const patch = {};
      if (name.value.trim() !== m.name) patch.name = name.value.trim();
      if (kind.value !== m.kind) patch.kind = kind.value;
      if ((showSel.value || null) !== (m.show_id || null)) patch.show_id = showSel.value || null;
      if (!Object.keys(patch).length) return flash(err, "info", "Nothing changed.");
      busy(save, async () => {
        const r = await api(`/api/org/machines/${encodeURIComponent(m.id)}`, patch);
        if (!r.ok) {
          flash(err, "error", errorText(r.data.error, r.status));
          save.focus();
          return;
        }
        await after(`Saved ${r.data.machine.name}.`);
      });
    });
  });
  return row.li;
}

// ---- Enrolment tokens (R30-R32) ----

async function loadTokens() {
  const shows = await showList();
  const life = $("token-life");
  if (life && !life.options.length) {
    for (const [h, t] of TOKEN_LIFETIMES) {
      const o = el("option", { value: String(h), text: t });
      if (h === 24) o.selected = true;
      life.append(o);
    }
    const sel = $("token-show");
    for (const s of shows.filter((x) => !x.archived)) sel.append(el("option", { value: s.id, text: s.name }));
    const hint = () => ($("token-show-hint").textContent = sel.value ? "Machines signed in with this token reach only this show." : "Machines signed in with this token can reach every show.");
    sel.addEventListener("change", hint);
    hint();
  }
  await listTokens(shows);
}

async function listTokens(shows) {
  const list = $("tokens-list");
  const r = await api("/api/org/enrolment-tokens");
  if (!r.ok) return failRow(list, r, () => listTokens(shows));
  const names = new Map(shows.map((s) => [s.id, s.name]));
  const now = Date.now();
  const tokens = r.data.tokens || [];
  if (!tokens.length) return emptyRow(list, "No enrolment tokens.");
  list.replaceChildren(
    ...tokens.map((t) => {
      const state = tokenState(t, now);
      const product = PRODUCT_NAME[t.product] || t.product;
      const title = t.note || `${product} token`;
      const ident = `${title} (${product}, ${state === "active" ? "until" : "ended"} ${fmtTime(t.expires_at)})`;
      const row = rec([
        el("p", { class: "rec-title" }, el("span", { text: title }), pill(state)),
        meta(el("span", { text: product }), el("span", { text: t.show_id ? `Show: ${names.get(t.show_id) || "an archived show"}` : "Every show" })),
        meta(el("span", { text: `${t.uses} of ${t.max_uses} machine${t.max_uses === 1 ? "" : "s"} signed in` }), el("span", { text: state === "revoked" ? `Revoked ${fmtTime(t.revoked_at)}` : `${state === "expired" ? "Expired" : "Until"} ${fmtTime(t.expires_at)}` })),
      ]);
      if (state === "active") {
        const revoke = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, "Revoke", el("span", { class: "sr-only", text: ` ${title}` }));
        row.actions.append(revoke);
        revoke.addEventListener("click", () =>
          confirmIn(row.panel, {
            text: `Revoke ${ident}? No new machine can use it. Machines it already signed in keep running.`,
            label: "Revoke token",
            back: revoke,
            run: () => api(`/api/org/enrolment-tokens/${encodeURIComponent(t.id)}/revoke`, {}),
            done: async () => {
              await listTokens(shows);
              flash($("tokens-msg"), "ok", `Revoked ${title}.`);
              $("tokens-title").focus();
            },
          }),
        );
      }
      return row.li;
    }),
  );
}

const tokenForm = $("token-form");
if (tokenForm) {
  tokenForm.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const uses = $("token-uses");
    const n = Number(uses.value);
    fieldError(uses, $("token-uses-error"), "");
    if (!Number.isInteger(n) || n < 1 || n > 1000) {
      fieldError(uses, $("token-uses-error"), "Enter a whole number from 1 to 1000.");
      uses.focus();
      return;
    }
    const note = $("token-note");
    fieldError(note, $("token-note-error"), "");
    if (!note.value.trim()) {
      fieldError(note, $("token-note-error"), "Name it, so you can tell tokens apart. For example \"Render farm\".");
      note.focus();
      return;
    }
    const hours = Number($("token-life").value);
    const body = {
      product: $("token-product").value,
      show_id: $("token-show").value || null,
      expires_in_hours: hours,
      max_uses: n,
      note: $("token-note").value.trim() || null,
    };
    busy(tokenForm.querySelector("button[type=submit]"), async () => {
      const r = await api("/api/org/enrolment-tokens", body);
      if (!r.ok) {
        if (r.data.error === "acting-not-allowed") {
          // Support started acting in another tab: say so plainly, and take the form away.
          $("token-new").replaceWith(notice("info", errorText("acting-not-allowed")));
          flash($("tokens-msg"), "error", errorText("acting-not-allowed"));
          $("tokens-title").focus();
          return;
        }
        flash($("token-form-msg"), "error", errorText(r.data.error, r.status));
        return;
      }
      flash($("token-form-msg"), "", "");
      tokenForm.reset();
      $("token-new").open = false;
      const until = fmtTime(new Date(Date.now() + hours * 3600_000).toISOString());
      showSecret($("token-secret"), {
        noun: "token",
        what: `Enrolment token "${body.note}": signs in up to ${n} ${PRODUCT_NAME[body.product] || body.product} machine${n === 1 ? "" : "s"} until ${until}.`,
        lines: ["Put it in the machine's install. You can revoke it below."],
        value: r.data.token,
        label: "Enrolment token",
        onDone: () => $("token-new").querySelector("summary").focus(),
      });
      await listTokens(await showList());
    });
  });
}

// ---- Audit (R33) ----

let auditBefore = null;
let targets = null;

async function auditTargets() {
  if (targets) return targets;
  const [people, machines, shows] = await Promise.all([getPeople(), getMachines(), showList()]);
  targets = new Map();
  if (people.ok) for (const p of people.data.people || []) targets.set(p.person_id, p.name || p.email);
  if (machines.ok) for (const m of machines.data.machines || []) targets.set(m.id, m.name);
  for (const s of shows) targets.set(s.id, s.name);
  const [invites, tokens] = await Promise.all([api("/api/org/invites"), api("/api/org/enrolment-tokens")]);
  if (invites.ok) for (const i of invites.data.invites || []) targets.set(i.id, i.email ? `Invite for ${i.email}` : "Invite link");
  if (tokens.ok) for (const t of tokens.data.tokens || []) targets.set(t.id, t.note ? `Token: ${t.note}` : `${PRODUCT_NAME[t.product] || t.product} token`);
  const o = await getOrg();
  if (o.ok) targets.set(o.data.org.id, o.data.org.name);
  return targets;
}

async function loadAudit(more = false) {
  const list = $("audit-list");
  const moreBtn = $("audit-more");
  const q = new URLSearchParams({ limit: "50" });
  if (more && auditBefore) q.set("before", String(auditBefore));
  const [r, names] = await Promise.all([api(`/api/org/audit?${q}`), auditTargets()]);
  if (!r.ok) {
    if (more) flash($("audit-msg"), "error", errorText(r.data.error, r.status));
    else failRow(list, r, () => loadAudit(false));
    return;
  }
  const entries = r.data.entries || [];
  auditBefore = r.data.next_before;
  moreBtn.hidden = !auditBefore;
  const items = entries.map((x) => {
    const v = auditView(x);
    const target = x.target ? names.get(x.target) || x.target : "";
    return el(
      "li",
      { class: "log-entry", tabindex: "-1" },
      el("time", { class: "log-time mono", datetime: x.at, text: fmtTime(x.at) }),
      el("p", { class: "log-what" }, el("span", { class: "log-action", text: v.action }), target ? el("span", { class: names.has(x.target) ? "log-target" : "log-target mono", text: target }) : null, v.outcome ? el("span", { class: "pill pill-warn", text: v.outcome }) : null),
      // Support: a "Support" mark and the staff member's address, so the row stays one line.
      el(
        "p",
        { class: "log-who" },
        x.actor_kind === "platform" ? el("span", { class: "pill pill-support", text: "Support" }) : null,
        el("span", { text: x.actor_kind === "platform" && v.label ? v.label : v.actor }),
        // The same "not verified" tag as People and Join requests.
        v.unverified ? el("span", { class: "tag tag-unverified", text: UNVERIFIED }) : null,
      ),
    );
  });
  if (!more) {
    if (!items.length) return emptyRow(list, "Nothing yet.");
    list.replaceChildren(...items);
  } else {
    list.append(...items);
    if (items[0]) items[0].focus();
    announce("ok", `${items.length} older entries loaded.`);
  }
}

const auditMore = $("audit-more");
if (auditMore) auditMore.addEventListener("click", () => busy(auditMore, () => loadAudit(true)));

// ---- start ----

window.addEventListener("hashchange", () => go(location.hash.slice(1), true));
go(location.hash.slice(1), false);
if (isAdmin && !opened.has("requests")) countRequests();
