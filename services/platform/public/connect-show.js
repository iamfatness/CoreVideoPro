// /org/shows/:id/connect: a show's CoreVideo Connect intercom (org admins; support acting for the
// org). One section shows at a time (the URL fragment names it). Data: R52 (the AdminShow); writes:
// R53 settings / enable, R54 channels, R55 roles, R56 members, R57-R58 guests, R59 feeds, R60 IFB,
// R61-R62 guest links, R63 start, R68 Add crew (with R15 people for its member list, R12 for the
// caller's role, R20 to revoke an invited row's invite). Every write answers the whole show, which
// is rendered again. Invited rows (an open org invite) sit in the Crew part of the grid; nobody
// hears them, so their edits never ask first. A new invite's URL is shown once, like a guest link.
// Writes that change what connected people hear (channels, roles, feeds, IFB, removing a guest)
// ask first, in one line, while anyone is connected (liveConfirm). A new guest link's URL is shown
// once in showSecret (console.js) and never stored; support acting for the org never gets the
// action (R61 answers 403). Every name is set with textContent.
import { api, busy, commonError, confirmIn as sharedConfirm, el, escapeCancels, flash, notice, showSecret } from "/console.js";
import {
  addCrewBody,
  addCrewDone,
  addCrewError,
  assignFor,
  connectError,
  crewCandidates,
  crosspointSettings,
  effectiveOf,
  fmtSeconds,
  fromLocalInput,
  gridView,
  ifbCrosspointSettings,
  LIMITS,
  LINK_LIFETIMES,
  LINK_PILL,
  linkOnce,
  linkState,
  liveConfirm,
  liveView,
  memberOrder,
  MODE_TEXT,
  MODES,
  modeOf,
  nextId,
  PALETTE,
  REGIONS,
  ROLE_IDS,
  ROLE_NAMES,
  roleOf,
  roleSummary,
  earSteps,
  toLocalInput,
} from "/connect-show-model.js";

const main = document.getElementById("main");
const showId = main.dataset.show || "";
const slug = main.dataset.slug || "";
const acting = main.dataset.acting === "1";
const base = `/api/org/shows/${encodeURIComponent(showId)}/connect`;
const $ = (id) => document.getElementById(id);

/** The show as R52 last answered it. */
let show = null;
let seq = 0;
const uid = (p) => `${p}${++seq}`;

const errorText = (code, status) => connectError(code, status, commonError);
const confirmIn = (panel, o) => sharedConfirm(panel, { errorText, ...o });

function pill(text, tone) {
  return el("span", { class: `pill pill-${tone}`, text });
}

function swatch(color) {
  const s = el("span", { class: "swatch", "aria-hidden": "true" });
  s.style.setProperty("--c", color);
  return s;
}

function select(id, options, value, attrs = {}) {
  const s = el("select", { class: "input", id, ...attrs });
  for (const [v, t] of options) {
    const o = el("option", { value: v, text: t });
    if (v === value) o.selected = true;
    s.append(o);
  }
  return s;
}

function field(labelText, control, extra) {
  return el("div", { class: "field" }, el("label", { for: control.id, text: labelText }), control, extra || null);
}

function numberInput(id, value, min, max, attrs = {}) {
  const i = el("input", { class: "input", id, type: "number", inputmode: "numeric", min: String(min), max: String(max), ...attrs });
  i.value = value === null || value === undefined ? "" : String(value);
  return i;
}

function memberName(id) {
  const m = show.members.find((x) => x.member === id);
  return m ? m.name : "";
}

/** Feed publishers: crew and guests (an invited row is nobody yet, so never one). */
function memberOptions(empty) {
  const out = empty ? [["", empty]] : [];
  for (const m of memberOrder(show.members)) {
    if (m.kind === "invited") continue;
    out.push([m.member, m.kind === "guest_link" ? `${m.name} (guest)` : m.name]);
  }
  return out;
}

// ---- sections and navigation ----

const sections = [...document.querySelectorAll("section.sec")];
const links = [...document.querySelectorAll(".secnav a")];

function go(id, focus) {
  const enabled = !!(show && show.enabled);
  const allowed = sections.filter((s) => enabled || s.id === "settings");
  const target = allowed.find((s) => s.id === id) ? id : "settings";
  for (const s of sections) s.hidden = s.id !== target;
  for (const a of links) {
    if (a.getAttribute("href") === `#${target}`) a.setAttribute("aria-current", "page");
    else a.removeAttribute("aria-current");
  }
  if (focus) setTimeout(() => $(`${target}-title`)?.focus(), 0);
}
window.addEventListener("hashchange", () => go(location.hash.slice(1), true));

function syncNav() {
  for (const li of document.querySelectorAll(".secnav li.needs-enabled")) li.hidden = !show.enabled;
}

// ---- load and write ----

async function load() {
  const r = await api(base);
  if (!r.ok) {
    const again = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Try again");
    again.addEventListener("click", () => busy(again, load));
    $("settings-body").replaceChildren(notice("error", errorText(r.data.error, r.status), el("p", {}, again)));
    return;
  }
  show = r.data.connect;
  renderAll();
  go(location.hash.slice(1), false);
}

function renderAll() {
  syncNav();
  renderHead();
  renderSettings();
  if (!show.enabled) return;
  renderCrew();
  renderChannels();
  renderRoles();
  renderGuests();
  renderFeeds();
}

/** One write: on success the answered show replaces ours and the page renders again. */
async function write(path, body, slot, okText) {
  const r = await api(base + path, body);
  if (!r.ok) {
    flash(slot, "error", errorText(r.data.error, r.status));
    return r;
  }
  if (r.data.connect) {
    show = r.data.connect;
    renderAll();
  }
  if (okText) flash(slot, "ok", okText);
  return r;
}

/** Runs writes in order, stopping at the first refusal; answers the last result. */
async function runSteps(steps) {
  let r = null;
  for (const st of steps) {
    r = await api(base + st.path, st.body);
    if (!r.ok) return r;
  }
  return r;
}

/**
 * A write that changes what connected people hear: asks first in `panel` while anyone is
 * connected (one line, the consequence; the button says Save now), else runs at once. `steps`
 * (writes in order) or `path` + `body()`.
 */
function guarded({ what, name, member, panel, back, path, body, steps, slot, okText }) {
  const list = () => steps || [{ path, body: body() }];
  const after = (r) => {
    if (r.data.connect) {
      show = r.data.connect;
      renderAll();
    }
    // A member editor's own slot is gone after the render: the Crew section's takes the message.
    flash(slot && slot.isConnected ? slot : $("crew-msg"), "ok", okText);
  };
  const text = liveConfirm(show, what, name, member);
  if (!text) {
    return busy(back, async () => {
      const r = await runSteps(list());
      if (!r.ok) {
        flash(slot, "error", errorText(r.data.error, r.status));
        return;
      }
      after(r);
    });
  }
  confirmIn(panel, { text, label: "Save now", back, run: () => runSteps(list()), done: after });
  return undefined;
}

// ---- head ----

function renderHead() {
  const line = $("live-line");
  const v = liveView(show.live);
  const parts = [el("span", { text: "Intercom" })];
  if (!show.enabled) parts.push(pill("Off", "off"));
  else parts.push(pill(v.text, v.tone), el("span", { class: "mono", text: `${v.sessions} connected` }));
  line.replaceChildren(...parts.flatMap((p, i) => (i ? [" ", p] : [p])));
}

// ---- Settings (R53, R63) ----

function settingsForm(s, submitLabel, onSubmit) {
  const p = uid("st");
  const region = select(`${p}-region`, REGIONS.some(([v]) => v === s.region) ? REGIONS : [...REGIONS, [s.region, s.region]], s.region);
  const slots = numberInput(`${p}-slots`, s.guest_slots, 0, LIMITS.guestSlots);
  const duck = numberInput(`${p}-duck`, s.ifb_duck_db, -40, 0, { step: "1" });
  const starts = el("input", { class: "input", id: `${p}-starts`, type: "datetime-local" });
  starts.value = toLocalInput(s.starts_at);
  const ends = el("input", { class: "input", id: `${p}-ends`, type: "datetime-local" });
  ends.value = toLocalInput(s.ends_at);
  const msg = el("div", { class: "flash" });
  const save = el("button", { class: `btn ${show.enabled ? "btn-quiet" : "btn-primary"}`, type: "submit" }, submitLabel);
  const form = el(
    "form",
    { class: "stack settings-form", novalidate: true },
    el("div", { class: "two" }, field("Region", region), field("Guest slots", slots)),
    el("div", { class: "two" }, field("Starts", starts), field("Ends", ends)),
    el("div", { class: "two" }, field("IFB duck (dB)", duck), el("div")),
    msg,
    el("div", { class: "actions" }, save),
  );
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const settings = {
      region: region.value,
      guest_slots: Number(slots.value),
      starts_at: fromLocalInput(starts.value),
      ends_at: fromLocalInput(ends.value),
      ifb_duck_db: Number(duck.value),
    };
    busy(save, () => onSubmit(settings, msg));
  });
  return form;
}

function renderSettings() {
  const body = $("settings-body");
  if (!show.enabled) {
    body.replaceChildren(
      settingsForm(show.settings, "Turn on Intercom", async (settings, msg) => {
        const r = await write("/settings", { enable: true, settings }, msg, null);
        if (r.ok) flash($("settings-msg"), "ok", "Intercom on.");
      }),
    );
    return;
  }
  const v = liveView(show.live);
  const facts = el("dl", { class: "facts" });
  const copy = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Copy", el("span", { class: "sr-only", text: " tally show name" }));
  copy.addEventListener("click", async () => {
    try {
      await navigator.clipboard.writeText(slug);
      flash($("settings-msg"), "ok", "Copied.");
    } catch {
      flash($("settings-msg"), "error", "Couldn't copy.");
    }
  });
  const refresh = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Refresh");
  refresh.addEventListener("click", () =>
    busy(refresh, async () => {
      const r = await api(base);
      if (!r.ok) return flash($("settings-msg"), "error", errorText(r.data.error, r.status));
      show = r.data.connect;
      renderAll();
      $("settings-title").focus();
    }),
  );
  for (const [dt, dd] of [
    ["State", el("span", { class: "fact-line" }, pill(v.text, v.tone), refresh)],
    ["Connected", el("span", { class: "mono", text: String(v.sessions) })],
    ["Members", el("span", { class: "mono", text: `${show.members.length} / ${LIMITS.members}` })],
    ["Tally show name", el("span", { class: "fact-line" }, el("code", { class: "mono tally-name", text: slug }), copy)],
  ]) {
    facts.append(el("dt", { text: dt }), el("dd", {}, dd));
  }
  const start = el("button", { class: "btn btn-primary", type: "button", disabled: show.live.state !== "idle" }, "Start show");
  const startMsg = el("div", { class: "flash" });
  start.addEventListener("click", () => busy(start, () => write("/start", {}, startMsg, "Starting.")));
  body.replaceChildren(
    facts,
    startMsg,
    el("div", { class: "actions" }, start),
    el("h3", { class: "sub", text: "Show" }),
    settingsForm(show.settings, "Save settings", (settings, msg) => write("/settings", { settings }, msg, "Saved.")),
  );
}

// ---- Crew (R56) ----

let openMember = null;
/** The crosspoint to focus after the grid renders again ("member:channel"). */
let focusCell = null;

// ---- Add crew (R68) ----

/** The org's people (R15) and the caller's org role (R12), read once when the Crew tab first renders. */
let people = null;
let myRole = null;
/** The Add crew form and the slot of its one-time invite link: kept across renders of the grid. */
let addCrewNode = null;
const crewSecret = el("div", { id: "crew-secret" });
const inviteUrl = linkOnce();

async function loadPeople() {
  const [pr, or] = await Promise.all([api("/api/org/people"), myRole ? null : api("/api/org")]);
  people = pr.ok ? pr.data.people : [];
  if (or) myRole = or.ok ? or.data.me.org_role : "admin";
  if (addCrewNode) addCrewNode.refresh();
}

const CREW_ROLE_OPTIONS = [["", "None"], ["td", "TD"], ["a1", "A1"], ["a2", "A2"], ["gfx", "GFX"], ["producer", "Producer"]];

/**
 * Add crew: one combobox, Email or member. Typing filters the org's people by name or email (an
 * ARIA 1.2 combobox with a listbox popup); picking one sends `person_id`, anything else typed is
 * sent as `email`. Crew role, and Org role for a new person (hidden while a member is picked).
 */
function addCrewForm() {
  const p = uid("ac");
  const listId = `${p}-list`;
  const input = el("input", {
    class: "input",
    id: `${p}-who`,
    type: "text",
    inputmode: "email",
    autocomplete: "off",
    spellcheck: "false",
    maxlength: "320",
    role: "combobox",
    "aria-autocomplete": "list",
    "aria-expanded": "false",
    "aria-controls": listId,
  });
  const list = el("ul", { class: "combo-list", id: listId, role: "listbox", "aria-label": "Members", hidden: true });
  const crewRole = select(`${p}-crew`, CREW_ROLE_OPTIONS, "");
  const orgRole = select(`${p}-org`, [["member", "Member"], ["admin", "Admin"]], "member");
  const orgField = field("Org role", orgRole);
  const add = el("button", { class: "btn btn-primary", type: "submit" }, "Add");
  const msg = el("div", { class: "flash", id: `${p}-msg` });
  let picked = null;
  let options = [];
  let active = -1;
  let only = null;

  const syncOrgRole = () => {
    const owner = myRole === "owner";
    if (owner && orgRole.options.length === 2) orgRole.append(el("option", { value: "owner", text: "Owner" }));
    if (!owner && orgRole.options.length === 3) orgRole.options[2].remove();
    orgField.hidden = !!picked;
  };
  const close = () => {
    list.hidden = true;
    input.setAttribute("aria-expanded", "false");
    input.removeAttribute("aria-activedescendant");
    active = -1;
  };
  const setActive = (i) => {
    active = i;
    [...list.children].forEach((li, n) => li.setAttribute("aria-selected", n === i ? "true" : "false"));
    if (i >= 0 && list.children[i]) {
      input.setAttribute("aria-activedescendant", list.children[i].id);
      list.children[i].scrollIntoView({ block: "nearest" });
    } else input.removeAttribute("aria-activedescendant");
  };
  const pick = (c) => {
    picked = c;
    only = null;
    input.value = c.name;
    close();
    syncOrgRole();
    flash(msg, "", "");
  };
  const open = () => {
    options = people ? crewCandidates(people, show, picked ? "" : input.value, only) : [];
    list.replaceChildren(
      ...options.map((c, i) => {
        const li = el(
          "li",
          { class: "combo-opt", id: `${listId}-${i}`, role: "option", "aria-selected": "false" },
          el("span", { class: "combo-name", text: c.name }),
          c.email && c.email !== c.name ? el("span", { class: "combo-email", text: c.email }) : null,
          c.crew ? el("span", { class: "tag", text: "Crew" }) : null,
        );
        // mousedown: pick before the input's blur closes the list.
        li.addEventListener("mousedown", (ev) => {
          ev.preventDefault();
          pick(c);
        });
        return li;
      }),
    );
    const show_ = options.length > 0;
    list.hidden = !show_;
    input.setAttribute("aria-expanded", show_ ? "true" : "false");
    setActive(only && show_ ? 0 : -1);
  };
  input.addEventListener("input", () => {
    picked = null;
    only = null;
    syncOrgRole();
    input.removeAttribute("aria-invalid");
    open();
  });
  input.addEventListener("focus", () => {
    if (!people) loadPeople();
  });
  input.addEventListener("blur", () => setTimeout(close, 0));
  input.addEventListener("keydown", (ev) => {
    if (ev.key === "ArrowDown") {
      ev.preventDefault();
      if (list.hidden) open();
      else if (options.length) setActive((active + 1) % options.length);
    } else if (ev.key === "ArrowUp") {
      ev.preventDefault();
      if (!list.hidden && options.length) setActive(active <= 0 ? options.length - 1 : active - 1);
    } else if (ev.key === "Enter" && !list.hidden && active >= 0) {
      ev.preventDefault();
      pick(options[active]);
    } else if (ev.key === "Escape" && !list.hidden) {
      ev.preventDefault();
      ev.stopPropagation();
      close();
    }
  });

  const form = el(
    "form",
    { class: "crew-add", novalidate: true, "aria-labelledby": `${p}-h` },
    el("h3", { id: `${p}-h`, class: "crew-add-h", text: "Add crew" }),
    // Above the row: the member list opens below the field and must never cover the status.
    msg,
    el("div", { class: "crew-add-row" }, el("div", { class: "field combo" }, el("label", { for: input.id, text: "Email or member" }), input, list), field("Crew role", crewRole), orgField, el("div", { class: "crew-add-go" }, add)),
  );
  const reset = () => {
    picked = null;
    only = null;
    input.value = "";
    crewRole.value = "";
    orgRole.value = "member";
    syncOrgRole();
    close();
  };
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    if (!list.hidden && active >= 0) return pick(options[active]);
    const typed = input.value.trim();
    if (!picked && !typed) {
      input.setAttribute("aria-invalid", "true");
      flash(msg, "error", addCrewError("bad-target", 400, commonError));
      input.focus();
      return undefined;
    }
    const body = addCrewBody(picked, typed, crewRole.value, orgRole.value);
    const who = picked ? picked.name : typed;
    return busy(add, async () => {
      const r = await api(`${base}/crew`, body);
      if (!r.ok) {
        if (r.data.error === "pick-member" && typeof r.data.person_id === "string") {
          // The address belongs to a member whose email is only a claim: offer exactly them.
          if (!people) await loadPeople();
          only = r.data.person_id;
          flash(msg, "error", addCrewError("pick-member", r.status, commonError));
          input.focus();
          open();
          return;
        }
        input.setAttribute("aria-invalid", r.data.error === "bad-email" || r.data.error === "bad-target" ? "true" : "false");
        flash(msg, "error", addCrewError(r.data.error, r.status, commonError));
        input.focus();
        return;
      }
      reset();
      if (r.data.added === "invite" && r.data.url) inviteUrl.put(r.data.url);
      if (r.data.connect) show = r.data.connect;
      else {
        const again = await api(base);
        if (again.ok) show = again.data.connect;
      }
      renderAll();
      if (r.data.added === "member") loadPeople();
      const done = addCrewDone(r.data);
      const url = inviteUrl.take();
      // Ready for the next person: focus goes back to Email or member (the status is announced).
      if (url) {
        showSecret(crewSecret, { noun: "link", what: r.data.invite.email || who, value: url, label: "Invite link", lines: done ? [done] : [], onDone: () => input.focus() });
        flash(msg, "ok", done || "Invite link");
      } else flash(msg, "ok", done || `Added: ${who}`);
      input.focus();
    });
  });
  form.focusField = () => input.focus();
  form.refresh = () => {
    syncOrgRole();
    if (document.activeElement === input) open();
  };
  syncOrgRole();
  return form;
}

function renderCrew() {
  const body = $("crew-body");
  const g = gridView(show);
  if (!addCrewNode) {
    addCrewNode = addCrewForm();
    loadPeople();
  }
  const counts = el(
    "p",
    { class: "counts" },
    el("span", { text: `Crew ${g.counts.crew}` }),
    g.counts.invited ? el("span", { text: `Invited ${g.counts.invited}` }) : null,
    el("span", { text: `Guests ${g.counts.guests}` }),
    g.noRole ? pill(`No role ${g.noRole}`, "warn") : null,
  );
  if (!g.rows.length) {
    body.replaceChildren(addCrewNode, crewSecret, counts, el("p", { class: "muted", text: "No crew." }));
    return;
  }
  // Split matrix: who (member, role) in a table outside the scroller, the crosspoints in their own
  // scroller. Both tables have the same row sequence and fixed row heights, so rows stay aligned
  // and names stay in view however far the channels scroll; nothing sits over a crosspoint.
  const leftHead = el("tr", {}, el("th", { scope: "col", class: "xg-name", text: "Member" }), el("th", { scope: "col", class: "xg-role", text: "Role" }));
  const head = el("tr", {}, el("th", { scope: "col", class: "xg-pin", text: "Tally" }));
  for (const c of g.channels) {
    head.append(el("th", { scope: "col", class: "xg-ch", title: c.name }, swatch(c.color), el("span", { class: "xg-num", text: String(c.id) }), el("span", { class: "xg-chname", text: c.name })));
  }
  g.feeds.forEach((f, i) => {
    head.append(el("th", { scope: "col", class: `xg-ch xg-feed${i === 0 ? " xg-first" : ""}`, title: f.name }, swatch(f.color), el("span", { class: "xg-num", text: `F${f.id}` }), el("span", { class: "xg-chname", text: f.name })));
  });
  g.ifbs.forEach((i, n) => {
    head.append(el("th", { scope: "col", class: `xg-ch xg-ifb${n === 0 ? " xg-first" : ""}`, title: `IFB ${i.label}`, "aria-label": `IFB ${i.label}` }, el("span", { class: "xg-num", text: "IFB" }), el("span", { class: "xg-chname", text: i.label })));
  });
  head.append(el("th", { scope: "col", class: "xg-keys xg-first", text: "Keys" }));
  const span = g.channels.length + g.feeds.length + g.ifbs.length + 2;
  const panel = el("div", { class: "crew-confirm" });
  const left = [];
  const right = [];
  for (const r of g.rows) {
    const m = show.members.find((x) => x.member === r.member);
    const open = openMember === r.member ? "is-open" : "";
    // An invited row: the Invited mark under the name, inside the name's own button, so the name
    // keeps the whole name column and the role column stays as for everyone else.
    const btn = el(
      "button",
      { class: `xg-member${r.invited ? " is-invited" : ""}`, type: "button", "aria-expanded": openMember === r.member ? "true" : "false", "aria-controls": "crew-editor" },
      el("span", { class: "xg-member-name", text: r.name }),
      r.invited ? el("span", { class: "xg-invited", text: "Invited" }) : null,
    );
    btn.addEventListener("click", () => {
      openMember = openMember === r.member ? null : r.member;
      renderCrew();
      if (openMember) $("crew-editor").querySelector("h3")?.focus();
    });
    left.push(el("tr", { class: open }, el("th", { scope: "row", class: "xg-name" }, btn), el("td", { class: "xg-role" }, r.noRole ? pill("No role", "warn") : el("span", { text: r.roleName }))));
    const tr = el("tr", { class: open }, el("td", { class: "xg-pin mono" }, r.tally_pin === null ? "" : String(r.tally_pin), el("span", { class: "sr-only", text: ` ${r.name}` })));
    for (const c of r.cells) {
      const ch = show.channels.find((x) => x.id === c.channel);
      const xp = el(
        "button",
        { class: "xp", type: "button", "data-xp": `${r.member}:${c.channel}` },
        c.mode,
        el("span", { class: "sr-only", text: ` ${r.name}, ${ch.name}: ${MODE_TEXT[c.mode]}${c.override ? ", override" : ""}` }),
      );
      xp.addEventListener("click", () => {
        const x = crosspointSettings(show, m, c.channel);
        focusCell = `${r.member}:${c.channel}`;
        guarded({
          what: "member",
          name: r.name,
          member: m,
          panel,
          back: xp,
          path: `/members/${encodeURIComponent(r.member)}`,
          body: () => x.body,
          slot: $("crew-msg"),
          okText: `${r.name}, ${ch.name}: ${MODE_TEXT[x.next]}.`,
        });
      });
      tr.append(el("td", { class: `xg-cell m-${c.mode || "off"}${c.override ? " ov" : ""}` }, xp));
    }
    r.feedCells.forEach((f, i) => {
      const text = f.publisher ? "P" : f.listen ? "L" : "";
      const feed = show.feeds.find((x) => x.id === f.feed);
      tr.append(
        el(
          "td",
          { class: `xg-cell xg-feed${i === 0 ? " xg-first" : ""} m-${f.publisher ? "P" : f.listen ? "L" : "off"}` },
          el("span", { "aria-hidden": "true", text }),
          el("span", { class: "sr-only", text: `${r.name}, ${feed.name}: ${f.publisher ? "Publisher" : f.listen ? "Listen" : "Off"}` }),
        ),
      );
    });
    let firstIfb = true;
    for (const c of r.ifbCells) {
      const col = g.ifbs.find((x) => x.id === c.ifb);
      const cls = `xg-cell xg-ifb${firstIfb ? " xg-first" : ""}`;
      firstIfb = false;
      if (c.ear) {
        // The talent's own ear: a value, not a crosspoint.
        tr.append(el("td", { class: `${cls} m-ear` }, "Ear", el("span", { class: "sr-only", text: ` ${r.name}, IFB ${col.label}` })));
        continue;
      }
      const xp = el(
        "button",
        { class: "xp", type: "button", "data-xp": `${r.member}:ifb${c.ifb}` },
        c.talk ? "T" : "",
        el("span", { class: "sr-only", text: ` ${r.name}, IFB ${col.label}: ${c.talk ? "Talk" : "Off"}${c.override ? ", override" : ""}` }),
      );
      xp.addEventListener("click", () => {
        const x = ifbCrosspointSettings(show, m, c.ifb);
        focusCell = `${r.member}:ifb${c.ifb}`;
        guarded({
          what: "member",
          name: r.name,
          member: m,
          panel,
          back: xp,
          path: `/members/${encodeURIComponent(r.member)}`,
          body: () => x.body,
          slot: $("crew-msg"),
          okText: `${r.name}, IFB ${col.label}: ${x.next ? "Talk" : "Off"}.`,
        });
      });
      tr.append(el("td", { class: `${cls} m-${c.talk ? "T" : "off"}${c.override ? " ov" : ""}` }, xp));
    }
    const keys = [r.controller ? "Ctrl" : "", r.all_talk ? "All" : ""].filter(Boolean);
    tr.append(el("td", { class: "xg-keys xg-first mono", text: keys.join(" ") }));
    right.push(tr);
  }
  const split = (rowsL, rowsR, label) => {
    if (!rowsL.length) return [null, null];
    return [
      el("tbody", {}, el("tr", { class: "xg-group" }, el("th", { scope: "colgroup", colspan: "2" }, el("span", { text: label }))), ...rowsL),
      el("tbody", {}, el("tr", { class: "xg-group" }, el("td", { colspan: String(span) })), ...rowsR),
    ];
  };
  const isGuest = (i) => g.rows[i].guest;
  const [cl, cr] = split(left.filter((_, i) => !isGuest(i)), right.filter((_, i) => !isGuest(i)), "Crew");
  const [gl, gr] = split(left.filter((_, i) => isGuest(i)), right.filter((_, i) => isGuest(i)), "Guests");
  const names = el("table", { class: "xgrid xgrid-names" }, el("caption", { class: "sr-only", text: "Members and roles" }), el("thead", {}, leftHead), ...[cl, gl].filter(Boolean));
  const table = el("table", { class: "xgrid xgrid-cells" }, el("caption", { class: "sr-only", text: "Who talks and listens where" }), el("thead", {}, head), ...[cr, gr].filter(Boolean));
  const wrap = el("div", { class: "xgrid-wrap", tabindex: "0", role: "region", "aria-label": "Crew grid" }, table);
  const scroller = el("div", { class: "xgrid-scroll" }, wrap);
  const matrix = el("div", { class: "xsplit" }, names, scroller);
  const cue = () => {
    const more = wrap.scrollWidth - wrap.clientWidth - wrap.scrollLeft > 2;
    if (more) scroller.setAttribute("data-more", "");
    else scroller.removeAttribute("data-more");
  };
  wrap.addEventListener("scroll", cue, { passive: true });
  const key = el(
    "p",
    { class: "xg-key" },
    el("span", {}, el("b", { text: "TL" }), " Talk + listen"),
    el("span", {}, el("b", { text: "T" }), " Talk"),
    el("span", {}, el("b", { text: "L" }), " Listen"),
    el("span", {}, el("b", { text: "P" }), " Publisher"),
    el("span", {}, el("b", { text: "Ear" }), " Talent ear"),
    el("span", {}, el("span", { class: "ov-mark", "aria-hidden": "true" }), " Override"),
    el("span", {}, el("b", { text: "Ctrl" }), " Controller"),
    el("span", {}, el("b", { text: "All" }), " All-talk"),
  );
  const editor = el("div", { id: "crew-editor" });
  body.replaceChildren(addCrewNode, crewSecret, counts, matrix, panel, key, editor);
  requestAnimationFrame(cue);
  if (focusCell) {
    const target = body.querySelector(`[data-xp="${focusCell}"]`);
    focusCell = null;
    if (target) target.focus();
  }
  const m = openMember && show.members.find((x) => x.member === openMember);
  if (m) memberEditor(editor, m);
  else openMember = null;
}
window.addEventListener("resize", () => $("crew-body")?.querySelector(".xgrid-wrap")?.dispatchEvent(new Event("scroll")));

function triState(id, value, roleValue) {
  return select(id, [["", `Role (${roleValue ? "on" : "off"})`], ["on", "On"], ["off", "Off"]], value === null ? "" : value ? "on" : "off");
}

/**
 * One member: role, tally PIN, talent ear (an IFB into this member's ear, on or off), keys,
 * per-channel overrides and feeds. Who may talk into an ear is set in the matrix's IFB columns.
 * Save writes the IFB list first when the talent ear changes (R60), then the member (R56); while
 * anyone is connected it asks first in one line.
 */
function memberEditor(box, m) {
  const p = uid("me");
  // An invited row (an open org invite): no talent ear (nobody to hear it yet) and no links; its
  // invite can be revoked here, which removes the row.
  const invited = m.kind === "invited";
  const roleSel = select(`${p}-role`, [["", "No role"], ...ROLE_IDS.map((r) => [r, ROLE_NAMES[r]])], m.role || "");
  const pin = numberInput(`${p}-pin`, m.tally_pin, 0, LIMITS.tallyPin);
  const hasEar = show.ifbs.some((i) => i.talent === m.member);
  const ear = select(`${p}-ear`, [["on", "On"], ["off", "Off"]], hasEar ? "on" : "off", { disabled: !hasEar && show.ifbs.length >= LIMITS.ifbs });
  const role0 = () => roleOf(show, roleSel.value || null);
  const ctrl = triState(`${p}-ctrl`, m.overrides.controller, role0()?.controller);
  const all = triState(`${p}-all`, m.overrides.all_talk, role0()?.all_talk);
  const chBox = el("div", { class: "ed-grid" });
  const ovSel = new Map(m.overrides.assigns.map((a) => [a.channel, a]));
  const chSelects = new Map();
  const noOverrides = { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null };
  const roleOnly = () => effectiveOf(show, { ...m, role: roleSel.value || null, overrides: noOverrides });
  // IFB talk overrides are edited in the matrix; the editor keeps them unless cleared.
  let keepIfbs = m.overrides.ifbs;
  const renderChannels = () => {
    const r = role0();
    const roleMode = (ch) => modeOf(r ? r.assigns.find((a) => a.channel === ch) : null);
    chBox.replaceChildren(
      ...show.channels.map((c) => {
        const id = `${p}-ch${c.id}`;
        const cur = chSelects.get(c.id)?.value ?? (ovSel.has(c.id) ? modeOf(ovSel.get(c.id)) || "off" : "role");
        const s = select(id, [["role", `Role: ${MODE_TEXT[roleMode(c.id)]}`], ...MODES.map((x) => [x || "off", MODE_TEXT[x]])], cur);
        if (cur !== "role") s.classList.add("is-override");
        s.addEventListener("change", () => s.classList.toggle("is-override", s.value !== "role"));
        chSelects.set(c.id, s);
        return el("div", { class: "ed-row" }, el("label", { for: id }, swatch(c.color), el("span", { class: "mono ed-num", text: String(c.id) }), el("span", { text: c.name })), s);
      }),
    );
    ctrl.options[0].textContent = `Role (${r && r.controller ? "on" : "off"})`;
    all.options[0].textContent = `Role (${r && r.all_talk ? "on" : "off"})`;
    renderFeeds();
  };
  const feedBox = el("fieldset", { class: "checks ed-checks" }, el("legend", { text: "Feeds" }));
  const feedChecks = new Map();
  const renderFeeds = () => {
    const roleEff = roleOnly();
    const fromRoleFeeds = new Set(roleEff.feeds.map((f) => f.feed));
    const curFeeds = new Set(m.overrides.feeds.map((f) => f.feed));
    feedBox.replaceChildren(el("legend", { text: "Feeds" }));
    if (!show.feeds.length) feedBox.append(el("p", { class: "muted", text: "No feeds." }));
    for (const f of show.feeds) {
      const id = `${p}-f${f.id}`;
      const prev = feedChecks.get(f.id);
      const b = el("input", { type: "checkbox", id });
      b.checked = fromRoleFeeds.has(f.id) || (prev ? prev.checked : curFeeds.has(f.id));
      b.disabled = fromRoleFeeds.has(f.id);
      feedChecks.set(f.id, b);
      feedBox.append(el("label", { class: "check", for: id }, b, swatch(f.color), el("span", { text: f.name }), fromRoleFeeds.has(f.id) ? el("span", { class: "muted", text: "Role" }) : null));
    }
  };
  roleSel.addEventListener("change", renderChannels);
  renderChannels();

  const msg = el("div", { class: "flash" });
  const panel = el("div");
  const save = el("button", { class: "btn btn-primary btn-small", type: "submit" }, "Save");
  const close = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Close");
  const clear = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Clear overrides");
  const heading = el(
    "h3",
    { tabindex: "-1" },
    el("span", { text: m.name }),
    m.kind === "guest_link" ? el("span", { class: "tag", text: "Guest" }) : null,
    invited ? el("span", { class: "tag", text: "Invited" }) : null,
  );
  const revoke = invited && m.invite ? el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Revoke invite") : null;
  // A lost link: the same invite with a new token (R69). The row and its settings stay; the old
  // link stops working; the new one is shown once in the Crew tab's link box.
  const newLink = invited && m.invite ? el("button", { class: "btn btn-quiet btn-small", type: "button" }, "New link") : null;
  const form = el(
    "form",
    { class: "edit member-edit", novalidate: true, "aria-labelledby": `${p}-h` },
    heading,
    el("div", { class: "ed-top" }, field("Role", roleSel), field("Tally PIN", pin), invited ? null : field("Talent ear", ear), field("Controller", ctrl), field("All-talk", all)),
    el("h4", { class: "ed-h", text: "Channels" }),
    chBox,
    el("div", { class: "ed-lists" }, feedBox),
    msg,
    panel,
    el("div", { class: "actions" }, save, clear, close, newLink, revoke),
  );
  heading.id = `${p}-h`;
  box.replaceChildren(form);
  escapeCancels(form, () => close.click());
  close.addEventListener("click", () => {
    openMember = null;
    renderCrew();
  });
  if (newLink) {
    newLink.addEventListener("click", () =>
      confirmIn(panel, {
        text: `New link for ${m.name}? The old link stops working now.`,
        label: "New link",
        danger: false,
        back: newLink,
        run: () => api(`/api/org/invites/${encodeURIComponent(m.invite)}/rotate`, {}),
        done: (r) => {
          inviteUrl.put(r.data.url);
          showSecret(crewSecret, { noun: "link", what: m.name, value: inviteUrl.take(), label: "Invite link", onDone: () => addCrewNode && addCrewNode.focusField() });
        },
      }),
    );
  }
  if (revoke) {
    revoke.addEventListener("click", () =>
      confirmIn(panel, {
        text: `Revoke the invite for ${m.name}?`,
        label: "Revoke invite",
        back: revoke,
        run: () => api(`/api/org/invites/${encodeURIComponent(m.invite)}/revoke`, {}),
        done: async () => {
          openMember = null;
          const again = await api(base);
          if (again.ok) {
            show = again.data.connect;
            renderAll();
          }
          flash($("crew-msg"), "ok", "Invite revoked");
        },
      }),
    );
  }
  clear.addEventListener("click", () => {
    for (const s of chSelects.values()) {
      s.value = "role";
      s.classList.remove("is-override");
    }
    ctrl.value = "";
    all.value = "";
    keepIfbs = [];
    for (const b of feedChecks.values()) if (!b.disabled) b.checked = false;
  });
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const role = roleSel.value || null;
    const roleEff = roleOnly();
    const assigns = [];
    for (const [ch, s] of chSelects) {
      if (s.value === "role") continue;
      const mode = s.value === "off" ? "" : s.value;
      assigns.push(assignFor(mode, ch, ovSel.get(ch) || roleEff.assigns.find((a) => a.channel === ch)));
    }
    const feeds = [];
    for (const [id, b] of feedChecks) {
      if (b.disabled || !b.checked) continue;
      const prev = m.overrides.feeds.find((f) => f.feed === id);
      feeds.push(prev || { feed: id, level_db: 0, pan: 0 });
    }
    const tri = (v) => (v === "" ? null : v === "on");
    const tally = pin.value.trim() === "" ? null : Number(pin.value);
    const memberBody = { role, overrides: { assigns, feeds, ifbs: keepIfbs, controller: tri(ctrl.value), all_talk: tri(all.value) }, tally_pin: tally };
    const steps = earSteps(show, m, invited ? false : ear.value === "on", memberBody);
    const nextIfbs = steps.length > 1;
    guarded({ what: nextIfbs ? "ifbs" : "member", name: m.name, member: m, panel, back: save, steps, slot: msg, okText: `Saved ${m.name}.` });
  });
}

// ---- editable lists: Channels, Feeds (R54, R59) ----

/**
 * A list editor: rows from `items` (copied), Add, Remove, and for channels Up/Down. `cells(row, p)`
 * builds a row's inputs and `read(row, p)` reads them back.
 */
function listEditor({ key, items, max, addLabel, saveLabel, cells, fresh, reorder, what, empty }) {
  const body = $(`${key}-body`);
  let rows = items.map((x) => ({ ...x }));
  const list = el("ol", { class: "elist" });
  const msg = $(`${key}-msg`);
  const panel = el("div", { class: "elist-confirm" });
  const add = el("button", { class: "btn btn-quiet btn-small", type: "button" }, addLabel);
  const save = el("button", { class: "btn btn-primary btn-small", type: "button" }, saveLabel);
  const revert = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Revert");
  const count = el("span", { class: "mono muted elist-count" });
  const readers = [];
  const draw = () => {
    readers.length = 0;
    list.replaceChildren(
      ...rows.map((row, i) => {
        const p = uid(key);
        const { nodes, read } = cells(row, p);
        readers.push(read);
        const actions = el("div", { class: "erow-actions" });
        if (reorder) {
          const up = el("button", { class: "btn btn-quiet btn-small", type: "button", disabled: i === 0 }, "Up", el("span", { class: "sr-only", text: ` ${row.name}` }));
          const down = el("button", { class: "btn btn-quiet btn-small", type: "button", disabled: i === rows.length - 1 }, "Down", el("span", { class: "sr-only", text: ` ${row.name}` }));
          up.addEventListener("click", () => move(i, -1, up));
          down.addEventListener("click", () => move(i, 1, down));
          actions.append(up, down);
        }
        const remove = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Remove", el("span", { class: "sr-only", text: ` ${row.name}` }));
        remove.addEventListener("click", () => {
          collect();
          rows.splice(i, 1);
          draw();
          (list.children[Math.min(i, rows.length - 1)]?.querySelector("input") || add).focus();
        });
        actions.append(remove);
        return el("li", { class: "erow" }, el("span", { class: "mono erow-id", text: String(row.id) }), ...nodes, actions);
      }),
    );
    if (!rows.length) list.append(el("li", { class: "erow erow-empty muted", text: empty }));
    count.textContent = `${rows.length} / ${max}`;
    add.disabled = rows.length >= max || nextId(rows, max) === null || (fresh && !fresh(1));
  };
  const collect = () => {
    rows = rows.map((row, i) => ({ ...row, ...readers[i]() }));
  };
  const move = (i, d, btn) => {
    collect();
    const [r] = rows.splice(i, 1);
    rows.splice(i + d, 0, r);
    draw();
    const li = list.children[i + d];
    const same = [...li.querySelectorAll("button")].find((b) => b.textContent.startsWith(btn.textContent.split(" ")[0]));
    (same && !same.disabled ? same : li.querySelector("input"))?.focus();
  };
  add.addEventListener("click", () => {
    collect();
    rows.push(fresh(nextId(rows, max)));
    draw();
    list.lastElementChild?.querySelector("input")?.focus();
  });
  revert.addEventListener("click", () => {
    rows = items.map((x) => ({ ...x }));
    panel.replaceChildren();
    draw();
  });
  save.addEventListener("click", () => {
    collect();
    guarded({ what, panel, back: save, path: `/${key}`, body: () => ({ [key]: rows }), slot: msg, okText: "Saved." });
  });
  draw();
  body.replaceChildren(list, el("div", { class: "actions elist-actions" }, add, count), panel, el("div", { class: "actions" }, save, revert));
}

function colorInput(id, value) {
  const i = el("input", { class: "input input-color", id, type: "color" });
  i.value = value;
  return i;
}

function nameInput(id, value) {
  const i = el("input", { class: "input", id, maxlength: "40", autocomplete: "off" });
  i.value = value;
  return i;
}


function renderChannels() {
  listEditor({
    key: "channels",
    items: show.channels,
    max: LIMITS.channels,
    addLabel: "Add channel",
    saveLabel: "Save channels",
    what: "channels",
    reorder: true,
    empty: "No channels.",
    fresh: (id) => ({ id, name: `Channel ${id}`, color: PALETTE[(id - 1) % PALETTE.length] }),
    cells: (row, p) => {
      const color = colorInput(`${p}-c`, row.color);
      const name = nameInput(`${p}-n`, row.name);
      return {
        nodes: [
          el("label", { class: "sr-only", for: color.id, text: `Channel ${row.id} colour` }),
          color,
          el("label", { class: "sr-only", for: name.id, text: `Channel ${row.id} name` }),
          name,
        ],
        read: () => ({ name: name.value.trim(), color: color.value }),
      };
    },
  });
}

function renderFeeds() {
  const firstMember = show.members.length ? memberOrder(show.members)[0].member : null;
  listEditor({
    key: "feeds",
    items: show.feeds,
    max: LIMITS.feeds,
    addLabel: "Add feed",
    saveLabel: "Save feeds",
    what: "feeds",
    empty: "No feeds.",
    fresh: (id) => (firstMember ? { id, name: id === 1 ? "Program" : `Feed ${id}`, color: PALETTE[(id + 3) % PALETTE.length], publisher: firstMember } : null),
    cells: (row, p) => {
      const color = colorInput(`${p}-c`, row.color);
      const name = nameInput(`${p}-n`, row.name);
      const pub = select(`${p}-p`, memberOptions(), row.publisher);
      return {
        nodes: [
          el("label", { class: "sr-only", for: color.id, text: `Feed ${row.id} colour` }),
          color,
          el("label", { class: "sr-only", for: name.id, text: `Feed ${row.id} name` }),
          name,
          el("div", { class: "erow-field" }, el("label", { for: pub.id, text: "Publisher" }), pub),
        ],
        read: () => ({ name: name.value.trim(), color: color.value, publisher: pub.value }),
      };
    },
  });
}

// ---- Roles (R55) ----

function renderRoles() {
  const body = $("roles-body");
  const list = el("div", { class: "roles" });
  for (const id of ROLE_IDS) {
    const role = roleOf(show, id);
    if (!role) continue;
    list.append(roleEditor(role));
  }
  body.replaceChildren(list);
}

function choiceList(legend, items, value, labelOf, p) {
  const all = el("input", { type: "radio", name: `${p}-mode`, id: `${p}-all`, value: "all" });
  const some = el("input", { type: "radio", name: `${p}-mode`, id: `${p}-some`, value: "some" });
  all.checked = value === "all";
  some.checked = value !== "all";
  const chosen = new Set(value === "all" ? [] : value);
  const boxes = new Map();
  const listBox = el("div", { class: "check-list" });
  for (const it of items) {
    const box = el("input", { type: "checkbox", id: `${p}-x${it.id}` });
    box.checked = chosen.has(it.id);
    boxes.set(it.id, box);
    listBox.append(el("label", { class: "check", for: box.id }, box, ...labelOf(it)));
  }
  const sync = () => {
    listBox.hidden = all.checked;
  };
  all.addEventListener("change", sync);
  some.addEventListener("change", sync);
  sync();
  const fs = el(
    "fieldset",
    { class: "checks ed-checks" },
    el("legend", { text: legend }),
    el("label", { class: "check", for: all.id }, all, " All"),
    el("label", { class: "check", for: some.id }, some, " Only these"),
    items.length ? listBox : null,
  );
  return { node: fs, read: () => (all.checked ? "all" : [...boxes].filter(([, b]) => b.checked).map(([id]) => id)) };
}

function roleEditor(role) {
  const p = uid("ro");
  const d = el("details", { class: "disclose role" });
  const summary = el("summary", {}, el("span", { class: "role-name", text: ROLE_NAMES[role.id] }), el("span", { class: "role-sum", text: roleSummary(role, show) }));
  d.append(summary);
  const byCh = new Map(role.assigns.map((a) => [a.channel, a]));
  const selects = new Map();
  const grid = el(
    "div",
    { class: "ed-grid" },
    ...show.channels.map((c) => {
      const id = `${p}-ch${c.id}`;
      const s = select(id, MODES.map((x) => [x || "off", MODE_TEXT[x]]), modeOf(byCh.get(c.id)) || "off");
      selects.set(c.id, s);
      return el("div", { class: "ed-row" }, el("label", { for: id }, swatch(c.color), el("span", { class: "mono ed-num", text: String(c.id) }), el("span", { text: c.name })), s);
    }),
  );
  const feeds = choiceList(
    "Feeds",
    show.feeds,
    role.feeds === "all" ? "all" : role.feeds.map((f) => f.feed),
    (f) => [swatch(f.color), el("span", { text: f.name })],
    `${p}-f`,
  );
  const ifbs = choiceList("IFB", show.ifbs, role.ifbs, (i) => [el("span", { text: memberName(i.talent) || i.name })], `${p}-i`);
  const ctrl = el("input", { type: "checkbox", id: `${p}-ctrl` });
  ctrl.checked = role.controller;
  const all = el("input", { type: "checkbox", id: `${p}-all` });
  all.checked = role.all_talk;
  const panel = el("div");
  const msg = $("roles-msg");
  const save = el("button", { class: "btn btn-primary btn-small", type: "submit" }, `Save ${ROLE_NAMES[role.id]}`);
  const form = el(
    "form",
    { class: "role-form", novalidate: true },
    el("h3", { class: "ed-h", text: "Channels" }),
    grid,
    el("div", { class: "ed-lists" }, feeds.node, ifbs.node),
    el("fieldset", { class: "checks ed-checks" }, el("legend", { text: "Keys" }), el("label", { class: "check", for: ctrl.id }, ctrl, " Controller"), el("label", { class: "check", for: all.id }, all, " All-talk")),
    panel,
    el("div", { class: "actions" }, save),
  );
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const body = () => {
      const assigns = [];
      for (const [ch, s] of selects) {
        if (s.value === "off") continue;
        assigns.push(assignFor(s.value, ch, byCh.get(ch)));
      }
      const fv = feeds.read();
      const prevFeeds = role.feeds === "all" ? [] : role.feeds;
      return {
        assigns,
        feeds: fv === "all" ? "all" : fv.map((id) => prevFeeds.find((f) => f.feed === id) || { feed: id, level_db: 0, pan: 0 }),
        ifbs: ifbs.read(),
        controller: ctrl.checked,
        all_talk: all.checked,
      };
    };
    guarded({ what: "role", panel, back: save, path: `/roles/${role.id}`, body, slot: msg, okText: `Saved ${ROLE_NAMES[role.id]}.` });
  });
  d.append(form);
  return d;
}

// ---- Guests and links (R57, R58, R61, R62) ----

const secretUrl = linkOnce();

function renderGuests() {
  const body = $("guests-body");
  const msg = $("guests-msg");
  const p = uid("gu");
  const name = el("input", { class: "input", id: `${p}-name`, maxlength: "40", autocomplete: "off", required: true });
  const role = select(`${p}-role`, [["", "No role"], ...ROLE_IDS.map((r) => [r, ROLE_NAMES[r]])], "talent");
  const add = el("button", { class: "btn btn-primary", type: "submit", disabled: show.members.length >= LIMITS.members }, "Add guest");
  const form = el("form", { class: "guest-add", novalidate: true }, field("Name", name), field("Role", role), el("div", { class: "guest-add-go" }, add));
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    if (!name.value.trim()) {
      name.setAttribute("aria-invalid", "true");
      flash(msg, "error", "Check: Name (1 to 40 characters).");
      name.focus();
      return;
    }
    busy(add, () => write("/guests", { name: name.value.trim(), role: role.value || null }, msg, "Guest added."));
  });
  const guests = memberOrder(show.members.filter((m) => m.kind === "guest_link"));
  const list = el("ul", { class: "recs", "aria-label": "Guests" });
  if (!guests.length) list.append(el("li", { class: "rec rec-empty" }, el("p", { class: "muted", text: "No guests." })));
  const now = Math.floor(Date.now() / 1000);
  for (const g of guests) list.append(guestRow(g, now, msg));
  body.replaceChildren(form, el("div", { id: "guest-secret" }), list);
}

function guestRow(g, now, msg) {
  const linksOf = show.links.filter((l) => l.member === g.member);
  const lines = [el("p", { class: "rec-title" }, el("span", { text: g.name }), g.role ? el("span", { class: "tag", text: ROLE_NAMES[g.role] }) : pill("No role", "warn"))];
  const linkList = el("ul", { class: "links" });
  for (const l of linksOf) {
    const st = linkState(l, now);
    const [text, tone] = LINK_PILL[st];
    const li = el(
      "li",
      { class: "link" },
      pill(text, tone),
      el("span", { class: "mono", text: `${l.uses} / ${l.max_uses}` }),
      el("span", { class: "muted", text: `${st === "expired" ? "Expired" : "Expires"} ${fmtSeconds(l.expires_at)}` }),
    );
    if (st === "active") {
      const revoke = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Revoke", el("span", { class: "sr-only", text: ` link for ${g.name}` }));
      const panel = el("div", { class: "link-panel" });
      revoke.addEventListener("click", () =>
        confirmIn(panel, {
          text: `Revoke this link for ${g.name}?`,
          label: "Revoke",
          back: revoke,
          run: () => api(`${base}/links/${encodeURIComponent(l.id)}/revoke`, {}),
          done: (r) => {
            show = r.data.connect;
            renderAll();
            flash($("guests-msg"), "ok", "Revoked.");
          },
        }),
      );
      li.append(revoke, panel);
    }
    linkList.append(li);
  }
  if (linksOf.length) lines.push(linkList);
  const actions = el("div", { class: "rec-actions" });
  const panel = el("div", { class: "rec-panel" });
  if (!acting) {
    const make = el("button", { class: "btn btn-quiet btn-small", type: "button", "aria-expanded": "false" }, "Guest link", el("span", { class: "sr-only", text: ` for ${g.name}` }));
    make.addEventListener("click", () => linkForm(g, panel, make));
    actions.append(make);
  }
  const remove = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Remove", el("span", { class: "sr-only", text: ` ${g.name}` }));
  remove.addEventListener("click", () =>
    confirmIn(panel, {
      text: liveConfirm(show, "remove", g.name) || `Remove ${g.name}? Their links stop working.`,
      label: `Remove ${g.name}`,
      back: remove,
      run: () => api(`${base}/guests/${encodeURIComponent(g.member)}/remove`, {}),
      done: (r) => {
        show = r.data.connect;
        renderAll();
        flash(msg, "ok", `Removed ${g.name}.`);
      },
    }),
  );
  actions.append(remove);
  return el("li", { class: "rec" }, el("div", { class: "rec-main" }, ...lines), actions, panel);
}

function linkForm(g, panel, back) {
  const p = uid("lk");
  back.setAttribute("aria-expanded", "true");
  const life = select(`${p}-life`, LINK_LIFETIMES, "7");
  const uses = numberInput(`${p}-uses`, 1, 1, LIMITS.linkUses);
  const err = el("div", { class: "flash" });
  const create = el("button", { class: "btn btn-primary btn-small", type: "submit" }, "Create link");
  const cancel = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Cancel");
  const form = el("form", { class: "edit", novalidate: true }, el("div", { class: "two" }, field("Valid for", life), field("Uses", uses)), err, el("div", { class: "actions" }, create, cancel));
  panel.replaceChildren(form);
  life.focus();
  const done = (focusBack) => {
    panel.replaceChildren();
    back.setAttribute("aria-expanded", "false");
    if (focusBack) back.focus();
  };
  escapeCancels(form, () => done(true));
  cancel.addEventListener("click", () => done(true));
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const body = { member: g.member, expires_at: Math.floor(Date.now() / 1000) + Number(life.value) * 86400, max_uses: Number(uses.value) };
    busy(create, async () => {
      const r = await api(`${base}/links`, body);
      if (!r.ok) {
        flash(err, "error", errorText(r.data.error, r.status));
        create.focus();
        return;
      }
      secretUrl.put(r.data.link.url);
      done(false);
      const again = await api(base);
      if (again.ok) {
        show = again.data.connect;
        renderAll();
      }
      showSecret($("guest-secret"), {
        noun: "link",
        what: g.name,
        value: secretUrl.take(),
        label: "Guest link",
      });
    });
  });
}

load();
