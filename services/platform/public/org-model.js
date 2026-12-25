// What /org and /platform show, as plain data, no DOM: org.js and platform.js render it,
// test/pages.test.ts checks it (docs/reference/platform-api.md C7; spec 6-8).
//
// Rulings this encodes:
// - A machine's tier is shown plainly (spec 8.6): a live licensed lease is "Licensed"; an active Pro
//   or Edge machine without one runs as a trial, watermarked (R27 `lease` is null for a trial).
// - Seats per product show purchased, granted, in use and available (R12). Over the count, nobody
//   is kicked: licensed machines keep running until their lease ends (spec 8.4).
// - Every email shows `email_verified: false` as "not verified" (a Microsoft address is a claim).
// - "Add seats" links SUPPORT_CONTACT only when it is set (Task 11's wording).

// No imports: the tests load this module directly. org.js takes the shared names and the release
// wording (releaseWarning) from /activate-model.js.

/** Membership and grant products (R16, R19, R49). */
export const PRODUCT_NAME = { pro: "Pro", edge: "Edge", volt: "Volt", connect: "Connect", "volt-server": "Volt server" };
export const ROLE_NAME = { owner: "Owner", admin: "Admin", member: "Member" };
export const CREW_NAME = { td: "TD", a1: "A1", a2: "A2", gfx: "Graphics", producer: "Producer" };
export const MACHINE_STATUS = {
  pending: "Signing in",
  active: "Active",
  signed_out: "Signed out",
  released: "Released",
  revoked: "Revoked",
  abandoned: "Never finished signing in",
};

export const UNVERIFIED = "not verified";

/** An email as the consoles show it: the address, and whether it is only a claim. */
export function emailView(email, verified) {
  if (!email) return { text: "No email", unverified: false };
  return { text: String(email), unverified: verified !== true };
}

export function productName(p) {
  return PRODUCT_NAME[p] || String(p);
}

/** "Pro, Edge" or "None". */
export function productList(products) {
  return Array.isArray(products) && products.length ? products.map(productName).join(", ") : "No products";
}

/** A membership's show access: null = every show. */
export function showsText(shows, names) {
  if (shows === null || shows === undefined) return "Every show";
  if (!shows.length) return "No shows";
  const named = shows.map((id) => (names && names.get(id)) || "Archived or unknown show");
  return named.length > 3 ? `${named.slice(0, 3).join(", ")} and ${named.length - 3} more` : named.join(", ");
}

/**
 * R12 seats as rows. `seats` = purchased + granted; `over` when more machines hold seats than the
 * organisation has (an ended grant, spec 8.4).
 */
export function seatView(seats) {
  const rows = ["pro", "edge"].map((product) => {
    const s = (seats && seats[product]) || { purchased: 0, granted: 0, in_use: 0, available: 0 };
    const total = (s.purchased || 0) + (s.granted || 0);
    return {
      product,
      name: productName(product),
      purchased: s.purchased || 0,
      granted: s.granted || 0,
      in_use: s.in_use || 0,
      available: s.available || 0,
      seats: total,
      over: (s.in_use || 0) > total,
    };
  });
  return { rows, volt: !!(seats && seats.volt && seats.volt.on) };
}

/**
 * A seat card's headline: the total and how it stands. "Full" (every seat taken) and "over" (more
 * machines hold seats than there are, after a grant ended) read differently.
 * @returns {{ text: string, state: "none"|"free"|"full"|"over", pill: string }}
 */
export function seatHeadline(row) {
  const text = `${row.in_use} of ${row.seats} seat${row.seats === 1 ? "" : "s"} in use`;
  if (row.over) return { text, state: "over", pill: `Over by ${row.in_use - row.seats}` };
  if (row.seats === 0) return { text: "No seats", state: "none", pill: "" };
  if (row.available === 0) return { text, state: "full", pill: "Full" };
  return { text, state: "free", pill: `${row.available} free` };
}

/**
 * What happens while a product is over its seat count (spec 8.4), as short lines. `audience`
 * "admin" | "member" | "acting" picks the last line: what this reader can do about it.
 */
export function overLines(row, orgName, audience = "admin") {
  const lines = [
    `${row.in_use} ${row.name} machine${row.in_use === 1 ? "" : "s"} hold seats, but ${orgName} has ${row.seats}: over by ${row.in_use - row.seats}.`,
    "Nobody is kicked. Machines holding a seat keep running until their lease ends.",
    `Until fewer machines hold seats than ${orgName} has, a ${row.name} machine that signs in or checks in runs as a trial with a watermark.`,
  ];
  if (audience === "member") lines.push("An admin can release machines that aren't in use.");
  return lines;
}

/**
 * "Add seats" wording. SUPPORT_CONTACT is linked only when set; members are pointed at an admin;
 * acting support (who is CoreVideo) is pointed at the Platform console, never at a representative.
 */
export function addSeatsText(support, isAdmin, acting = false, granter = false) {
  if (acting) {
    return granter
      ? { before: "Seats are granted in the ", link: { text: "Platform console", href: "/platform#grants" }, after: "." }
      : { before: "A licence granter can add seats in the Platform console.", link: null, after: "" };
  }
  if (!isAdmin) return { before: "An admin of your organisation can free or add a seat.", link: null, after: "" };
  return {
    before: "To add seats, ",
    link: support ? { text: "contact CoreVideo", href: support } : { text: "contact your CoreVideo representative", href: null },
    after: ".",
  };
}

/**
 * A machine's tier, plainly (spec 8.6). R27 `lease` is the live licensed lease, null for a trial
 * machine or one whose lease ended.
 */
export function machineTier(m) {
  if (m.status === "pending") return { tier: "none", label: "Signing in", detail: "Approved. It hasn't finished signing in yet." };
  if (m.status !== "active") return { tier: "none", label: MACHINE_STATUS[m.status] || String(m.status), detail: "" };
  if (m.lease && m.product === "volt-server") return { tier: "licensed", label: "Licensed", detail: `Lease until ${fmtTime(m.lease.expires)}. Volt servers take no seat.` };
  if (m.lease) return { tier: "licensed", label: "Licensed", detail: `Holds a seat until ${fmtTime(m.lease.expires)}.` };
  if (m.product === "volt-server") return { tier: "none", label: "No lease", detail: "It gets one when it next checks in." };
  return { tier: "trial", label: "Trial", detail: "No seat, so its outputs carry a watermark." };
}

/** The product whose seat a release frees ("Pro"), or "" when the machine holds none (trial, Volt). */
export function releaseSeat(m) {
  return m.lease && (m.product === "pro" || m.product === "edge") ? productName(m.product) : "";
}

/** Release is offered for a machine that is signing in or running. */
export function canRelease(m) {
  return m.status === "active" || m.status === "pending";
}

/** "20 Dec 2026, 14:05" in the viewer's locale; "" for nothing. */
export function fmtTime(iso) {
  if (!iso) return "";
  const t = Date.parse(iso);
  if (Number.isNaN(t)) return "";
  try {
    return new Intl.DateTimeFormat(undefined, { dateStyle: "medium", timeStyle: "short" }).format(new Date(t));
  } catch {
    return new Date(t).toISOString().slice(0, 16).replace("T", " ");
  }
}

export function fmtDate(iso) {
  if (!iso) return "";
  const t = Date.parse(iso);
  if (Number.isNaN(t)) return "";
  try {
    return new Intl.DateTimeFormat(undefined, { dateStyle: "medium" }).format(new Date(t));
  } catch {
    return new Date(t).toISOString().slice(0, 10);
  }
}

export function inviteState(inv, nowMs) {
  if (inv.used_at) return "used";
  if (inv.revoked_at) return "revoked";
  if (Date.parse(inv.expires_at) <= nowMs) return "expired";
  return "open";
}

export function tokenState(t, nowMs) {
  if (t.revoked_at) return "revoked";
  if (Date.parse(t.expires_at) <= nowMs) return "expired";
  if (t.uses >= t.max_uses) return "used-up";
  return "active";
}

export function grantState(g, nowMs) {
  if (g.pending) return "pending";
  if (g.active) return "active";
  if (g.ends_at && Date.parse(g.ends_at) <= nowMs) return "ended";
  if (Date.parse(g.starts_at) > nowMs) return "scheduled";
  return "ended";
}

/**
 * Pill text and tone for the states above. "wait" pulses: only for something in progress (waiting
 * for an invite). "warn" is the static amber for states that need attention but aren't moving.
 */
export const STATE_PILL = {
  open: ["Open", "live"],
  used: ["Used", "off"],
  revoked: ["Revoked", "off"],
  expired: ["Expired", "off"],
  active: ["Active", "live"],
  "used-up": ["Used up", "off"],
  pending: ["Waiting for invite", "wait"],
  scheduled: ["Starts later", "warn"],
  ended: ["Ended", "off"],
};

/** A machine tier's pill tone: Trial is static amber, Signing in pulses (in progress). */
export function tierTone(t) {
  if (t.tier === "licensed") return "live";
  if (t.tier === "trial") return "warn";
  return t.label === "Signing in" ? "wait" : "off";
}

const ACTION_NAME = {
  "sign-in": "Signed in",
  "sign-out": "Signed out",
  "org.create": "Created the organisation",
  "org.rename": "Renamed the organisation",
  "org.join-code.rotate": "Changed the join code",
  "org.suspend": "Suspended the organisation",
  "org.activate": "Reactivated the organisation",
  "membership.add": "Added a person",
  "membership.update": "Changed a membership",
  "membership.suspend": "Suspended a person",
  "membership.remove": "Removed a person",
  "invite.create": "Made an invite",
  "invite.revoke": "Revoked an invite",
  "invite.accept": "Accepted an invite",
  "join-request.create": "Asked to join",
  "join-request.approve": "Approved a join request",
  "join-request.decline": "Declined a join request",
  "show.create": "Created a show",
  "show.update": "Changed a show",
  "show.archive": "Archived a show",
  "machine.approve": "Approved a machine",
  "machine.deny": "Denied a machine",
  "machine.sign-in": "Machine signed in",
  "machine.enrol": "Machine enrolled",
  "machine.update": "Changed a machine",
  "machine.revoke": "Signed a machine out",
  "machine.refresh-reuse": "Machine credential reused; signed out",
  "lease.take": "Took a seat",
  "lease.release": "Freed a seat",
  "lease.refused": "No free seat; trial",
  "enrolment-token.create": "Made an enrolment token",
  "enrolment-token.revoke": "Revoked an enrolment token",
  "grant.create": "Granted seats",
  "grant.end": "Ended a grant",
  "grant.attach": "Grant moved to the new organisation",
  "platform.act-as": "Support started acting",
  "platform.act-as.stop": "Support stopped acting",
};

/** An R33 entry in words. `email`/`unverified` split an actor label "<email> (unverified)". */
export function auditView(entry) {
  const raw = entry.actor && entry.actor.label ? entry.actor.label : "";
  const unverified = raw.endsWith(" (unverified)");
  const label = unverified ? raw.slice(0, -" (unverified)".length) : raw;
  let actor;
  if (entry.actor_kind === "platform") actor = label ? `CoreVideo support (${label})` : "CoreVideo support";
  else if (entry.actor_kind === "machine") actor = label ? `Machine: ${label}` : "A machine";
  else if (entry.actor_kind === "system") actor = "CoreVideo";
  else actor = label || "Someone";
  return {
    actor,
    label,
    unverified,
    action: ACTION_NAME[entry.action] || entry.action,
    outcome: entry.outcome === "ok" ? "" : entry.outcome === "denied" ? "Refused" : entry.outcome === "failed" ? "Failed" : String(entry.outcome || ""),
  };
}

/** The message for an org or platform API error. */
export function errorText(code, status) {
  switch (code) {
    case "acting-not-allowed":
      return "Support can't create enrolment tokens. An admin or owner of this organisation can make one.";
    case "owner-only":
      return "Only an owner can do that: make, change or remove an owner.";
    case "admin-only":
      return "Only an admin or owner of this organisation can do that.";
    case "last-owner":
      return "This is the last owner. Make someone else an owner first.";
    case "self":
      return "You can't change or remove your own membership here.";
    case "conflict":
      return "Someone else changed this at the same time. Reload the page and try again.";
    case "already-used":
      return "That invite has already been used.";
    case "already-member":
      return "This person is already in the organisation. Decline the request instead.";
    case "not-pending":
      return "This request has already been decided. Reload the page to see it.";
    case "bad-name":
      return "Enter a name of up to 80 characters.";
    case "bad-email":
      return "Enter a valid email address, or leave it empty.";
    case "invite-open":
      return "Invite open";
    case "bad-products":
      return "Choose products from the list.";
    case "bad-shows":
      return "One of those shows isn't in this organisation any more. Reload the page.";
    case "bad-slug":
      return "Use 3 to 48 lower-case letters, digits and single hyphens, not at the start or end. Some words are reserved.";
    case "slug-taken":
      return "That address is taken. Choose another.";
    case "show-limit":
      return "This organisation has 200 shows, the most it can hold.";
    case "bad-mukana-event":
      return "The Mukana event id can only hold letters, digits, - and _ (up to 64).";
    case "bad-note":
      return "Keep the note under 200 characters, on one line.";
    case "bad-expires":
    case "bad-max-uses":
      return "Check how long the token lasts and how many machines can use it.";
    case "nothing-to-change":
      return "Nothing changed.";
    case "too-many-orgs":
      return "You own 20 organisations, the most one person can.";
    case "bad-target":
      return "Choose an organisation, or enter an email and a name for a new one.";
    case "bad-quantity":
      return "Enter a quantity from 1 to 1000. Volt is always 1.";
    case "bad-starts-at":
    case "bad-ends-at":
      return "Check the dates: the end must be after the start and in the future.";
    case "licence-granter-only":
      return "Only a licence granter can grant or end seats.";
    case "platform-admin-only":
      return "Only CoreVideo support can do that.";
    case "not-found":
      return "That isn't there any more. Reload the page.";
  }
  if (status === 0 || code === "network") return "Couldn't reach CoreVideo. Check your connection and try again.";
  if (status === 401) return "You've been signed out. Reload the page to sign in again.";
  if (code === "csrf" || code === "bad-origin") return "This page is out of date. Reload it and try again.";
  if (status === 429 || code === "rate-limited") return "Too many tries. Wait a minute, then try again.";
  if (status === 404) return "That isn't there any more. Reload the page.";
  if (status >= 500) return "Something went wrong on our side. Try again in a moment.";
  return "That didn't work. Check the details and try again.";
}

/** A show slug suggested from its name. */
export function slugFrom(name) {
  return String(name || "")
    .toLowerCase()
    .normalize("NFKD")
    .replace(/[̀-ͯ]/g, "")
    .replace(/[^a-z0-9]+/g, "-")
    .replace(/^-+|-+$/g, "")
    .slice(0, 48)
    .replace(/-+$/g, "");
}

/** Enrolment token lifetimes offered (R31 expires_in_hours, 1-2160). */
export const TOKEN_LIFETIMES = [
  [1, "1 hour"],
  [24, "1 day"],
  [168, "7 days"],
  [720, "30 days"],
  [2160, "90 days"],
];

/**
 * A show row's actions, in order. Members get none (the Intercom page is for org admins: R52-R63
 * are org-admin routes and the page is 404 for a member). Admins, owners and support acting for the
 * org get Intercom (a link to the show's Connect page; not on an archived show, which Connect
 * refuses joins for), Edit and Archive / Unarchive.
 */
export function showActions(show, { admin }) {
  if (!admin) return [];
  return [
    ...(show.archived ? [] : [{ id: "intercom", label: "Intercom", href: `/org/shows/${encodeURIComponent(show.id)}/connect` }]),
    { id: "edit", label: "Edit" },
    { id: "archive", label: show.archived ? "Unarchive" : "Archive" },
  ];
}
