// What /activate shows for an R34 lookup (docs/reference/platform-api.md C7), as plain data, no
// DOM: activate.js renders it, test/pages.test.ts checks it.
//
// Rulings this encodes:
// - No free seat never blocks approval (spec 8.6): Approve stays enabled and the page says, before
//   approving, that the machine will run as a trial with a watermark on its outputs, and how to free
//   or add a seat (SUPPORT_CONTACT when set). The notice stays short so Approve is near on a phone;
//   when the watermark goes (the machine's next check-in: within a day for a venue machine, within
//   the hour for a cloud machine; spec 8.1, 8.2) and, for org admins, the machines holding seats
//   (R34 `holders`, oldest first, Release = R29) sit in a disclosure below the decision.
// - `show_required` (a member with a show allow-list): the show picker is mandatory. Approve stays
//   focusable; pressing it with no show puts "Choose a show first." on the picker (R35 would answer
//   403 show-required). With no show at all, Approve is not offered and the page says why.
// - An acting platform admin cannot approve (R35 403 no-product-access): no Approve button; Deny stays.
// - An expired code (client clock, or R35/R36 `expired`) ends the panel: no Approve on a dead code.

export const PRODUCT_NAME = { pro: "Pro", edge: "Edge", "volt-server": "Volt server" };
export const KIND_NAME = { venue: "Venue machine", cloud: "Cloud machine" };
export const OS_NAME = { windows: "Windows", macos: "macOS", mac: "macOS" };

/** "bcdf ghjk" -> "BCDF-GHJK"; partial input is upper-cased only. */
export function formatCode(raw) {
  const v = String(raw || "").toUpperCase().replace(/[^A-Z0-9]/g, "");
  return v.length === 8 ? `${v.slice(0, 4)}-${v.slice(4)}` : v;
}

function productName(p) {
  return PRODUCT_NAME[p] || String(p);
}

/**
 * When the watermark goes once a seat is free, in plain words: at the machine's next check-in (its
 * lease renewal: daily for a venue machine, hourly for a cloud machine; spec 8.1, 8.2).
 */
export function whenSeatFree(kind, subject = "this machine") {
  const within = kind === "cloud" ? "within the hour" : "within a day";
  return `Once a seat is free, the watermark goes when ${subject} next checks in, ${within}. It doesn't need to sign in again.`;
}

/** Seat-taking products: Pro and Edge. A volt-server takes no seat and has no trial. */
function takesSeat(p) {
  return p === "pro" || p === "edge";
}

/** "Contact" wording: a link to SUPPORT_CONTACT when set, else plain text naming no address. */
function contact(support) {
  return support ? { text: "contact CoreVideo", href: support } : { text: "contact your CoreVideo representative", href: null };
}

/** "seen 5 min ago" for a holder's last_seen_at. */
export function ago(iso, nowMs) {
  if (!iso) return "never seen";
  const t = Date.parse(iso);
  if (Number.isNaN(t)) return "never seen";
  const s = Math.max(0, Math.round((nowMs - t) / 1000));
  if (s < 60) return "seen just now";
  const m = Math.round(s / 60);
  if (m < 60) return `seen ${m} min ago`;
  const h = Math.round(m / 60);
  if (h < 24) return `seen ${h} h ago`;
  const d = Math.round(h / 24);
  return `seen ${d} day${d === 1 ? "" : "s"} ago`;
}

/** Holders, the longest unseen first (never-seen first of all): the likely machine to release. */
export function sortHolders(holders) {
  const key = (h) => (h.last_seen_at ? Date.parse(h.last_seen_at) : -Infinity);
  return [...holders].sort((a, b) => key(a) - key(b));
}

/** The code's expiry as the page shows it: { text, urgent (under 2 min), expired }. */
export function expiry(expiresIso, nowMs) {
  const left = Date.parse(expiresIso) - nowMs;
  if (!(left > 0)) return { text: "Expired", urgent: true, expired: true };
  const min = Math.floor(left / 60000);
  const text = min < 1 ? "In under a minute" : min < 60 ? `In ${min} min` : `In ${Math.floor(min / 60)} h ${min % 60} min`;
  return { text, urgent: left < 120000, expired: false };
}

/**
 * The page state for a lookup.
 * @param lookup R34 answer
 * @param opts { acting, showId, shows (R24 shows or null), support (SUPPORT_CONTACT or "") }
 * @returns {{
 *   approve: "enabled"|"hidden", approveLabel: string, needsShow: boolean, deny: boolean,
 *   blocker: null | { tone: string, text: string, href?: string, link?: string },
 *   seats: string|null, trial: string[]|null, holders: object[]|null, whenFree: string|null,
 *   addSeats: null | { before: string, link: { text: string, href: string|null }, after: string },
 *   showPicker: "hidden"|"optional"|"required", shows: {id:string,name:string}[], showHint: string
 * }}
 */
export function view(lookup, opts) {
  const req = lookup.request;
  const org = lookup.org;
  const product = productName(req.product);
  const out = {
    approve: "hidden",
    approveLabel: "Approve",
    needsShow: false,
    deny: false,
    blocker: null,
    seats: null,
    trial: null,
    holders: null,
    whenFree: null,
    addSeats: null,
    showPicker: "hidden",
    shows: [],
    showHint: "",
  };

  if (!org) {
    out.blocker = {
      tone: "info",
      text: "You're not in an organisation yet. Join or create one; your code stays in this tab and you'll come back here to approve it.",
      href: "/welcome",
      link: "Join or create an organisation",
    };
    return out;
  }

  const reason = lookup.reason;
  if (reason === "approved") {
    out.blocker = { tone: "ok", text: "This machine is already approved. It finishes signing in on its own." };
    return out;
  }
  if (reason === "consumed") {
    out.blocker = { tone: "ok", text: "This machine has already signed in." };
    return out;
  }
  if (reason === "denied") {
    out.blocker = { tone: "info", text: "This request was denied. To try again, start signing in again on the machine." };
    return out;
  }

  // The request is pending in this org from here on: it can be denied.
  out.deny = true;
  if (reason === "no-product-access") {
    out.blocker = opts.acting
      ? { tone: "warn", text: `You're acting for ${org.name} as support. Support can't approve machines. You can deny this request.`, acting: true }
      : { tone: "warn", text: `Your membership in ${org.name} doesn't include ${product}. Ask an admin of ${org.name} to add it, or switch organisation.` };
    return out;
  }
  if (reason === "volt-off") {
    out.blocker = { tone: "warn", text: `Volt is off for ${org.name}, so this Volt server can't be approved.` };
    return out;
  }
  if (!lookup.can_approve) {
    out.blocker = { tone: "warn", text: `You can't approve this machine in ${org.name}. Ask an admin of ${org.name}, or switch organisation.` };
    return out;
  }

  // Seats. No free seat: still approvable, as a watermarked trial (spec 8.6).
  let trial = false;
  if (takesSeat(req.product)) {
    const free = org.seats.available;
    if (free > 0) {
      out.seats = `${free} free ${product} seat${free === 1 ? "" : "s"} in ${org.name}.`;
    } else {
      trial = true;
      out.trial = [`No free ${product} seats in ${org.name}.`, "This machine will run as a trial with a watermark on its outputs."];
      out.whenFree = `${whenSeatFree(req.kind)} Operator monitors and multiview are never watermarked.`;
      if (Array.isArray(org.holders)) {
        out.holders = sortHolders(org.holders);
        out.addSeats = out.holders.length
          ? { before: "Free a seat by releasing a machine below, or ", link: contact(opts.support), after: " to add one." }
          : { before: "To add seats, ", link: contact(opts.support), after: "." };
      } else {
        out.addSeats = { before: `An admin of ${org.name} can free or add a seat.`, link: null, after: "" };
      }
    }
  }

  // Shows.
  const usable = (opts.shows || []).filter((s) => !s.archived).map((s) => ({ id: s.id, name: s.name }));
  out.shows = usable;
  const required = lookup.show_required === true;
  if (required) {
    out.showPicker = "required";
    out.showHint = "Choose one of your shows. The machine will only reach that show.";
  } else if (req.product !== "volt-server") {
    out.showPicker = "optional";
    out.showHint = "Optional. Without a show, the machine can reach every show.";
  }
  if (required && usable.length === 0) {
    out.blocker = { tone: "warn", text: `You have no shows in ${org.name} to attach this machine to, so you can't approve it. Ask an admin of ${org.name}.` };
    out.showPicker = "hidden";
    return out;
  }
  out.approve = "enabled";
  out.needsShow = required && !usable.some((s) => s.id === opts.showId);
  out.approveLabel = trial ? `Approve as trial in ${org.name}` : `Approve into ${org.name}`;
  return out;
}

/** The message for an R34-R36 or R29 error. */
export function errorText(code, status) {
  switch (code) {
    case "unknown-code":
      return "We can't find that code. Check it against the code on the machine's screen.";
    case "expired":
      return "This code has expired. Start signing in again on the machine to get a new one.";
    case "show-required":
      return "Choose a show first. You can only approve machines for your own shows.";
    case "no-product-access":
      return "Your membership doesn't include this product, so you can't approve this machine.";
    case "volt-off":
      return "Volt is off for this organisation, so this Volt server can't be approved.";
    case "not-pending":
      return "This request has already been decided. Enter the code again to see where it stands.";
    case "not-found":
      return "That show or organisation isn't available any more. Reload the page and try again.";
    case "admin-only":
      return "Only an admin of this organisation can release seats.";
    case "network":
      return "Couldn't reach CoreVideo. Check your connection and try again.";
    case "sign-in-required":
      return "You've been signed out. Reload the page to sign in again.";
    case "csrf":
    case "bad-origin":
      return "This page is out of date. Reload it and try again.";
    case "rate-limited":
      return "Too many tries. Wait a minute, then try again.";
  }
  if (status === 0) return "Couldn't reach CoreVideo. Check your connection and try again.";
  if (status === 401) return "You've been signed out. Reload the page to sign in again.";
  if (status === 429) return "Too many tries. Wait a minute, then try again.";
  return "Something went wrong. Try again in a moment.";
}

/** Errors that end the lookup: the panel closes and the message goes on the code field. */
export function endsLookup(code) {
  return code === "expired" || code === "not-pending" || code === "unknown-code";
}

/** The confirmation after R35, as short lines. */
export function approvedText(result, kind = "venue") {
  const name = result.machine && result.machine.name ? result.machine.name : "The machine";
  if (result.tier === "trial") {
    return [
      `Approved. ${name} finishes signing in on its own in a few seconds.`,
      "There's no free seat, so it runs as a trial with a watermark on its outputs.",
      whenSeatFree(kind, "it"),
    ];
  }
  return [`Approved. ${name} finishes signing in on its own in a few seconds, with a seat.`];
}

/**
 * The release confirmation (spec 8.2: a running show is never stopped; licences are checked only at
 * launch). `seat` names the product whose seat comes free ("Pro"), or is empty for a machine that
 * holds none (a trial machine, a Volt server).
 */
export function releaseWarning(name, seat = "") {
  const freed = seat ? ` and its ${seat} seat comes free` : "";
  return `Release ${name}? It signs out now${freed}. A show running on it keeps going; it has to sign in again before its next launch.`;
}

/** What a finished release says: a seat only when one came free. */
export function releaseDone(name, seat = "") {
  return seat ? `Released ${name}. 1 ${seat} seat is free.` : `Released ${name}.`;
}
