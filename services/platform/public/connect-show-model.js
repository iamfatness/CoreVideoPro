// The pure parts of the Intercom page (connect-show.js): the crew grid (drawn from Connect's own
// `effective` config per member), crosspoint cycling, link states, the live-write confirmations
// and the error wording. No DOM here; test/pages.test.ts imports it directly.
//
// resolveMember below is COPIED from CoreVideo-Connect services/connect/src/roles.ts at commit
// ef4994995cebfa1a8e5859f64841c8aee0d87a3a ("Phase 1 PR C", #17). It is used only to preview an
// open editor's unsaved settings; everything saved is drawn from Connect's answer. Re-copy it when
// Connect's roles.ts changes (test/pages.test.ts pins Connect's fixtures and checks the copy against
// Connect's effective configs).

export const ROLE_IDS = ["producer", "director", "td", "camera", "talent", "a1", "stage"];
export const ROLE_NAMES = { producer: "Producer", director: "Director", td: "TD", camera: "Camera", talent: "Talent", a1: "A1", stage: "Stage" };

/** A channel assign's mode: "TL" talk + listen, "T" talk, "L" listen, "" off. */
export const MODES = ["TL", "L", "T", ""];
export const MODE_TEXT = { TL: "Talk + listen", T: "Talk", L: "Listen", "": "Off" };

export function modeOf(a) {
  if (!a) return "";
  return (a.talk ? "T" : "") + (a.listen ? "L" : "");
}

export function assignFor(mode, channel, base) {
  return { channel, talk: mode.includes("T"), listen: mode.includes("L"), level_db: base ? base.level_db : 0, pan: base ? base.pan : 0 };
}

const byChannel = (a, b) => a.channel - b.channel;

/** Connect's resolveMember (services/connect/src/roles.ts), unchanged. */
export function resolveMember(m, role, o, show) {
  const assigns = new Map();
  for (const a of (role && role.assigns) || []) assigns.set(a.channel, { ...a });
  for (const a of o.assigns) {
    if (a.talk || a.listen) assigns.set(a.channel, { ...a });
    else assigns.delete(a.channel);
  }
  const feedIds = new Set(show.feeds.map((f) => f.id));
  const feeds = new Map();
  const roleFeeds = (role && role.feeds) || [];
  if (roleFeeds === "all") for (const f of show.feeds) feeds.set(f.id, { feed: f.id, level_db: 0, pan: 0 });
  else for (const f of roleFeeds) if (feedIds.has(f.feed)) feeds.set(f.feed, { ...f });
  for (const f of o.feeds) feeds.set(f.feed, { ...f });
  const ifbIds = new Set(show.ifbs.map((i) => i.id));
  const ifbs = new Set();
  const roleIfbs = (role && role.ifbs) || [];
  if (roleIfbs === "all") for (const i of show.ifbs) ifbs.add(i.id);
  else for (const i of roleIfbs) if (ifbIds.has(i)) ifbs.add(i);
  for (const i of o.ifbs) {
    if (i.allow) ifbs.add(i.ifb);
    else ifbs.delete(i.ifb);
  }
  const pick = (v, r) => (v !== null && v !== undefined ? v : r !== undefined ? r : false);
  return {
    id: m.id,
    kind: m.kind,
    person: m.person,
    name: m.name,
    assigns: [...assigns.values()].sort(byChannel),
    role: m.role === null ? null : ROLE_NAMES[m.role],
    feeds: [...feeds.values()].sort((a, b) => a.feed - b.feed),
    ifb_talk: [...ifbs].sort((a, b) => a - b),
    controller: pick(o.controller, role ? role.controller : undefined),
    all_talk: pick(o.all_talk, role ? role.all_talk : undefined),
    tally_pin: m.tally_pin,
  };
}

export function roleOf(show, id) {
  return id ? show.roles.find((r) => r.id === id) || null : null;
}

/** A member's effective config from the show's roles and the member's (possibly unsaved) settings. */
export function effectiveOf(show, m) {
  return resolveMember({ id: m.member, kind: m.kind, person: m.person, name: m.name, role: m.role, tally_pin: m.tally_pin }, roleOf(show, m.role), m.overrides, show);
}

const KIND_RANK = { person: 0, invited: 1, guest_link: 2 };

/** Crew first (by name), then invited people (by name), then guests (by name). */
export function memberOrder(members) {
  const rank = (m) => KIND_RANK[m.kind] ?? 3;
  return [...members].sort((a, b) => rank(a) - rank(b) || a.name.localeCompare(b.name));
}

/**
 * Who hears what: one row per member, one cell per channel. A cell is the effective mode and
 * whether a member override decides it.
 */
export function gridView(show) {
  const overridden = (m, ch) => m.overrides.assigns.some((a) => a.channel === ch);
  const rows = memberOrder(show.members).map((m) => {
    const eff = m.effective;
    const listens = new Set(eff.feeds.map((f) => f.feed));
    const talks = new Set(eff.ifb_talk);
    const by = new Map(eff.assigns.map((a) => [a.channel, a]));
    return {
      member: m.member,
      name: m.name,
      guest: m.kind === "guest_link",
      invited: m.kind === "invited",
      invite: m.invite ?? null,
      role: m.role,
      roleName: m.role ? ROLE_NAMES[m.role] : null,
      noRole: m.role === null,
      cells: show.channels.map((c) => ({ channel: c.id, mode: modeOf(by.get(c.id)), override: overridden(m, c.id) })),
      feedCells: show.feeds.map((f) => ({ feed: f.id, listen: listens.has(f.id), publisher: f.publisher === m.member })),
      ifbCells: show.ifbs.map((i) => ({ ifb: i.id, talk: talks.has(i.id), ear: i.talent === m.member, override: m.overrides.ifbs.some((o) => o.ifb === i.id) })),
      ifbTalk: eff.ifb_talk.map((id) => (show.ifbs.find((i) => i.id === id) || { name: `IFB ${id}` }).name),
      ifbIn: show.ifbs.filter((i) => i.talent === m.member).map((i) => i.name),
      feeds: eff.feeds.length,
      controller: eff.controller,
      all_talk: eff.all_talk,
      tally_pin: m.tally_pin,
      changed: m.overrides.assigns.length + m.overrides.feeds.length + m.overrides.ifbs.length + (m.overrides.controller === null ? 0 : 1) + (m.overrides.all_talk === null ? 0 : 1),
    };
  });
  const nameOf = (id) => (show.members.find((x) => x.member === id) || { name: "" }).name;
  const ifbs = show.ifbs.map((i) => ({ id: i.id, talent: i.talent, label: nameOf(i.talent) || i.name }));
  const count = (k) => show.members.filter((m) => m.kind === k).length;
  return {
    channels: show.channels,
    feeds: show.feeds,
    ifbs,
    rows,
    noRole: rows.filter((r) => r.noRole).length,
    counts: { crew: count("person"), invited: count("invited"), guests: count("guest_link") },
  };
}

/** A crosspoint click: off -> Listen -> Talk -> Talk + listen -> off. */
export function cycleMode(mode) {
  return { "": "L", L: "T", T: "TL", TL: "" }[mode] ?? "L";
}

/**
 * The member's settings (R56 body) after a crosspoint click on `channel`: the next mode as an
 * override, or no override when the next mode is what the role gives anyway.
 */
export function crosspointSettings(show, m, channel) {
  const current = modeOf(m.effective.assigns.find((a) => a.channel === channel));
  const next = cycleMode(current);
  const role = roleOf(show, m.role);
  const roleAssign = role ? role.assigns.find((a) => a.channel === channel) : null;
  const others = m.overrides.assigns.filter((a) => a.channel !== channel);
  const base = m.overrides.assigns.find((a) => a.channel === channel) || roleAssign;
  const assigns = next === modeOf(roleAssign) ? others : [...others, assignFor(next, channel, base)].sort(byChannel);
  return { next, body: { role: m.role, overrides: { ...m.overrides, assigns }, tally_pin: m.tally_pin } };
}

/**
 * An IFB crosspoint click: toggles whether `m` may talk into IFB `ifb`, as the member's ifb_talk
 * override (none when the new state is what the role gives).
 */
export function ifbCrosspointSettings(show, m, ifb) {
  const next = !m.effective.ifb_talk.includes(ifb);
  const roleOnly = resolveMember({ id: m.member, kind: m.kind, person: m.person, name: m.name, role: m.role, tally_pin: m.tally_pin }, roleOf(show, m.role), { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null }, show);
  const fromRole = roleOnly.ifb_talk.includes(ifb);
  const others = m.overrides.ifbs.filter((o) => o.ifb !== ifb);
  const ifbs = next === fromRole ? others : [...others, { ifb, allow: next }].sort((a, b) => a.ifb - b.ifb);
  return { next, body: { role: m.role, overrides: { ...m.overrides, ifbs }, tally_pin: m.tally_pin } };
}

/**
 * Talent ear on or off for `m`: the show's IFB list after the change (a new IFB named after the
 * member, or every IFB into their ear removed), or null when nothing changes.
 */
export function talentEar(show, m, on) {
  const has = show.ifbs.some((i) => i.talent === m.member);
  if (on === has) return null;
  if (!on) return show.ifbs.filter((i) => i.talent !== m.member).map((i) => ({ ...i }));
  const id = nextId(show.ifbs, LIMITS.ifbs);
  if (id === null) return null;
  return [...show.ifbs.map((i) => ({ ...i })), { id, name: m.name.slice(0, 40), talent: m.member }];
}

/**
 * The writes that save a member with a talent-ear change, in order: the IFB list (R60), then every
 * role (R55) and other member (R56) that still names a removed IFB, pruned, then the member itself
 * with any reference to a removed IFB dropped. No change to the ear: just the member. Connect also
 * strips dangling references itself; Manage never sends one.
 */
export function earSteps(show, m, on, memberBody) {
  const next = talentEar(show, m, on);
  const memberPath = `/members/${encodeURIComponent(m.member)}`;
  if (!next) return [{ path: memberPath, body: memberBody }];
  const gone = new Set(show.ifbs.filter((i) => !next.some((n) => n.id === i.id)).map((i) => i.id));
  const steps = [{ path: "/ifbs", body: { ifbs: next } }];
  if (gone.size) {
    for (const r of show.roles) {
      if (r.ifbs === "all" || !r.ifbs.some((i) => gone.has(i))) continue;
      steps.push({ path: `/roles/${r.id}`, body: { assigns: r.assigns, feeds: r.feeds, ifbs: r.ifbs.filter((i) => !gone.has(i)), controller: r.controller, all_talk: r.all_talk } });
    }
    for (const x of show.members) {
      if (x.member === m.member || !x.overrides.ifbs.some((o) => gone.has(o.ifb))) continue;
      steps.push({ path: `/members/${encodeURIComponent(x.member)}`, body: { role: x.role, overrides: { ...x.overrides, ifbs: x.overrides.ifbs.filter((o) => !gone.has(o.ifb)) }, tally_pin: x.tally_pin } });
    }
  }
  const ifbs = memberBody.overrides.ifbs.filter((o) => !gone.has(o.ifb));
  steps.push({ path: memberPath, body: { ...memberBody, overrides: { ...memberBody.overrides, ifbs } } });
  return steps;
}

/** Who may talk into each IFB (from Connect's effective configs), by IFB id. */
export function ifbTalkers(show) {
  const out = new Map(show.ifbs.map((i) => [i.id, []]));
  for (const m of memberOrder(show.members)) for (const id of m.effective.ifb_talk) if (out.has(id)) out.get(id).push(m.name);
  return out;
}

/** A role's one-line summary: channels, feeds, IFBs, keys. */
export function roleSummary(role, show) {
  const talk = role.assigns.filter((a) => a.talk).length;
  const listen = role.assigns.filter((a) => a.listen).length;
  const feeds = role.feeds === "all" ? "All feeds" : `${role.feeds.length} feed${role.feeds.length === 1 ? "" : "s"}`;
  const ifbs = role.ifbs === "all" ? "All IFB" : `${role.ifbs.length} IFB`;
  const parts = [`Talk ${talk}`, `Listen ${listen}`, feeds, ifbs];
  if (role.controller) parts.push("Controller");
  if (role.all_talk) parts.push("All-talk");
  const users = show.members.filter((m) => m.role === role.id).length;
  parts.push(`${users} member${users === 1 ? "" : "s"}`);
  return parts.join(" · ");
}

/** The next free id in 1..max, or null when every id is used. */
export function nextId(items, max) {
  const used = new Set(items.map((x) => x.id));
  for (let i = 1; i <= max; i++) if (!used.has(i)) return i;
  return null;
}

export const LIMITS = { channels: 128, feeds: 64, ifbs: 32, members: 100, guestSlots: 100, linkUses: 1000, linkDays: 400, tallyPin: 99_999_999 };

/** A guest link's state, from its row and now (seconds). */
export function linkState(l, nowS) {
  if (l.revoked) return "revoked";
  if (l.expires_at <= nowS) return "expired";
  if (l.uses >= l.max_uses) return "used-up";
  return "active";
}
export const LINK_PILL = { active: ["Active", "live"], expired: ["Expired", "off"], "used-up": ["Used up", "off"], revoked: ["Revoked", "off"] };

/** A one-shot holder for a new guest link's URL: read once, then gone. Nothing else keeps it. */
export function linkOnce() {
  let url = null;
  return {
    put(v) {
      url = v;
    },
    take() {
      const v = url;
      url = null;
      return v;
    },
  };
}

/** The show's live state as a value and a pill tone. */
export function liveView(live) {
  switch (live.state) {
    case "ready":
      return { text: "Live", tone: "live", sessions: live.sessions };
    case "starting":
      return { text: "Starting", tone: "wait", sessions: live.sessions };
    case "at_capacity":
      return { text: "At capacity", tone: "warn", sessions: live.sessions };
    default:
      return { text: "Idle", tone: "off", sessions: live.sessions };
  }
}

/**
 * The one-line confirmation before a write that changes audio on a live show (anyone connected),
 * or null when nobody is connected. `what`: channels | feeds | ifbs | remove (with the guest's name).
 * A write to an invited member (`member.kind` "invited") never asks: nobody hears an invited row.
 */
export function liveConfirm(show, what, name, member) {
  const n = show.live.sessions;
  if (!n) return null;
  if (member && member.kind === "invited") return null;
  if (what === "remove") return `${name} is cut off now.`;
  if (what === "member") return `${name} hears this change now.`;
  return `${n} connected hear this change now.`;
}

const FIELD = {
  region: "Region",
  guest_slots: "Guest slots",
  starts_at: "Start time",
  ends_at: "End time",
  duck: "IFB duck",
  channel_name: "Channel names (1 to 40 characters)",
  channel_color: "Channel colours",
  channel_id: "Channel numbers",
  duplicate_channel_id: "Channel numbers",
  too_many_channels: "Channels (128 at most)",
  feed_name: "Feed names (1 to 40 characters)",
  feed_color: "Feed colours",
  feed_id: "Feed numbers",
  too_many_feeds: "Feeds (64 at most)",
  ifb_name: "IFB names (1 to 40 characters)",
  ifb_id: "IFB numbers",
  too_many_ifbs: "IFB (32 at most)",
  member_name: "Name (1 to 40 characters)",
  missing_member: "Publisher or talent",
  member_id: "Member",
  tally_pin: "Tally PIN (0 to 99999999)",
  expires_at: "Link expiry (up to 400 days)",
  max_uses: "Link uses (1 to 1000)",
  role: "Role",
  level: "Level",
  pan: "Pan",
};

/** The Intercom page's error wording, by Connect's or Manage's code, else the shared messages. */
export function connectError(code, status, common) {
  switch (code) {
    case "crew_too_large":
      return "Crew is over 100 people. Take Connect off someone under People, or limit their shows.";
    case "connect-unavailable":
      return "Intercom service unreachable. Try again in a moment.";
    case "acting-not-allowed":
      return "Support can't make guest links. An admin or owner of this organisation can.";
    case "not_enabled":
      return "Intercom isn't on for this show. Reload the page.";
    case "conflict":
      return "Changed somewhere else at the same time. Reload the page and try again.";
    case "live":
      return "The region can't change while the show is live.";
    case "archived":
      return "This show is archived.";
    case "forbidden":
    case "admin-only":
      return "Only an admin or owner of this organisation can do that.";
    case "not_found":
    case "not-found":
      return "That's gone. Reload the page.";
  }
  if (status === 400 && FIELD[code]) return `Check: ${FIELD[code]}.`;
  const c = common ? common(code, status) : null;
  return c || "That didn't work. Try again.";
}

// ---- Add crew (R68) ----

/** Most options the Add crew list shows at once. */
export const CANDIDATES_MAX = 8;

/**
 * The org's people (R15) matching `query` by name or email (case-insensitive), for the Add crew
 * list: `{person_id, name, email, crew}` where `crew` says they are already a crew member of this
 * show. An empty query lists everyone (up to CANDIDATES_MAX). `only` (a person id) lists just that
 * person (the answer to 409 pick-member).
 */
export function crewCandidates(people, show, query, only) {
  const q = (query || "").trim().toLowerCase();
  const crew = new Set(show.members.filter((m) => m.kind === "person").map((m) => m.person));
  const out = [];
  for (const p of people) {
    if (only ? p.person_id !== only : p.status !== "active") continue;
    const name = p.name || "";
    const email = p.email || "";
    if (!only && q && !name.toLowerCase().includes(q) && !email.toLowerCase().includes(q)) continue;
    out.push({ person_id: p.person_id, name: name || email, email, crew: crew.has(p.person_id) });
    if (out.length >= CANDIDATES_MAX) break;
  }
  return out;
}

/**
 * The R68 body: a picked member sends `person_id` (the org role does not apply); anything typed
 * is sent as `email`, with the org role.
 */
export function addCrewBody(picked, typed, crewRole, orgRole) {
  const crew_role = crewRole || null;
  if (picked) return { person_id: picked.person_id, crew_role };
  return { email: (typed || "").trim(), crew_role, org_role: orgRole || "member" };
}

/** The status line after a successful R68 answer (a new invite's link is shown on its own). */
export function addCrewDone(answer) {
  if (answer.added === "member") return `Added: ${answer.person.name}`;
  const row = answer.connect && answer.connect.members.find((m) => m.invite === answer.invite.id);
  const restored = !!(row && row.kind === "invited" && row.restored_at !== null && row.restored_at !== undefined);
  if (answer.url === null) return restored ? "Invite updated · Settings restored" : "Invite updated";
  return restored ? "Settings restored" : "";
}

/** R68's refusals as short status labels, else the page's usual wording. */
export function addCrewError(code, status, common) {
  switch (code) {
    case "already-crew":
      return "Already crew";
    case "suspended":
      return "Suspended";
    case "owner-only":
      return "Owner only";
    case "crew_too_large":
      return "Show full";
    case "ambiguous":
      return "Two people have this email";
    case "pick-member":
      return "Pick member";
    case "invite-open":
      return "Invite open";
    case "org-role-differs":
      return "Invite has another org role";
    case "archived":
      return "Archived";
    case "invite-closed":
      return "Invite closed";
    case "already-used":
      return "Invite used";
    case "self":
      return "Not for yourself";
    case "bad-target":
    case "bad-email":
      return "Email or member";
    case "connect-unavailable":
      return "Intercom unavailable";
  }
  return connectError(code, status, common);
}

/** Seconds since the epoch <-> the value of a datetime-local input (local time). */
export function toLocalInput(sec) {
  if (sec === null || sec === undefined) return "";
  const d = new Date(sec * 1000);
  const p = (n) => String(n).padStart(2, "0");
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())}T${p(d.getHours())}:${p(d.getMinutes())}`;
}
export function fromLocalInput(v) {
  if (!v) return null;
  const t = new Date(v).getTime();
  return Number.isNaN(t) ? NaN : Math.floor(t / 1000);
}

export function fmtSeconds(sec) {
  if (sec === null || sec === undefined) return "";
  try {
    return new Intl.DateTimeFormat(undefined, { dateStyle: "medium", timeStyle: "short" }).format(new Date(sec * 1000));
  } catch {
    return new Date(sec * 1000).toISOString().slice(0, 16).replace("T", " ");
  }
}

export const LINK_LIFETIMES = [
  ["1", "1 day"],
  ["7", "7 days"],
  ["30", "30 days"],
  ["90", "90 days"],
];

export const REGIONS = [["us-east-1", "US East (N. Virginia)"]];

/** Twelve distinct hues for new channels and feeds (cycled past twelve). */
export const PALETTE = ["#e8606f", "#e8853a", "#d9a326", "#a8bf3a", "#5bbd6a", "#1fbf9f", "#2fb3d6", "#4f8fe0", "#7a74e6", "#9a7be0", "#c56fd6", "#e07fb8"];
