// What /activate shows for an R34 lookup (docs/reference/platform-api.md C7), as plain data, no
// DOM: activate.js renders it, test/pages.test.ts checks it.
//
// Rulings this encodes:
// - No free seat never blocks approval (spec 8.6): Approve stays enabled and the page says, before
//   approving, that the machine will run as a trial with a watermark on its outputs. Org admins get
//   the machines holding seats (R34 `holders`, Release = R29) and how to add seats.
// - `show_required` (a member with a show allow-list): the show picker is mandatory and Approve is
//   disabled until one of their shows is chosen (R35 answers 403 show-required otherwise).
// - An acting platform admin cannot approve (R35 403 no-product-access): no Approve button, a plain
//   message; Deny stays.

export const PRODUCT_NAME = { pro: "Pro", edge: "Edge", "volt-server": "Volt server" };
export const KIND_NAME = { venue: "Venue", cloud: "Cloud" };
export const OS_NAME = { windows: "Windows", macos: "macOS", mac: "macOS", linux: "Linux" };

/** "bcdf ghjk" -> "BCDF-GHJK"; partial input is upper-cased only. */
export function formatCode(raw) {
  const v = String(raw || "").toUpperCase().replace(/[^A-Z0-9]/g, "");
  return v.length === 8 ? `${v.slice(0, 4)}-${v.slice(4)}` : v;
}

function productName(p) {
  return PRODUCT_NAME[p] || String(p);
}

/** Seat-taking products: Pro and Edge. A volt-server takes no seat and has no trial. */
function takesSeat(p) {
  return p === "pro" || p === "edge";
}

/**
 * The page state for a lookup.
 * @param lookup R34 answer
 * @param opts { acting: boolean, showId: string (the picked show, "" for none), shows: R24 shows or null }
 * @returns {{
 *   approve: "enabled"|"disabled"|"hidden", deny: boolean,
 *   blocker: null | { tone: string, text: string, href?: string, link?: string },
 *   seats: string|null, trial: string|null, holders: object[]|null, addSeats: string|null,
 *   showPicker: "hidden"|"optional"|"required", shows: {id:string,name:string}[], showHint: string
 * }}
 */
export function view(lookup, opts) {
  const req = lookup.request;
  const org = lookup.org;
  const product = productName(req.product);
  const out = {
    approve: "hidden",
    deny: false,
    blocker: null,
    seats: null,
    trial: null,
    holders: null,
    addSeats: null,
    showPicker: "hidden",
    shows: [],
    showHint: "",
  };

  if (!org) {
    out.blocker = { tone: "info", text: "You're not in an organisation yet. Join or create one, then come back to this page.", href: "/welcome", link: "Join or create an organisation" };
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
      ? { tone: "warn", text: `You're acting for ${org.name} as support. Support can't approve machines. You can deny this request.` }
      : { tone: "warn", text: `Your membership in ${org.name} doesn't include ${product}. Ask an admin of ${org.name} to add it, or switch organisation.` };
    return out;
  }
  if (reason === "volt-off") {
    out.blocker = { tone: "warn", text: `Volt is off for ${org.name}, so this Volt server can't be approved.` };
    return out;
  }
  if (!lookup.can_approve) {
    out.blocker = { tone: "warn", text: "You can't approve this machine here." };
    return out;
  }

  // Seats. No free seat: still approvable, as a watermarked trial (spec 8.6).
  if (takesSeat(req.product)) {
    const free = org.seats.available;
    if (free > 0) {
      out.seats = `${free} free ${product} seat${free === 1 ? "" : "s"} in ${org.name}.`;
    } else {
      out.trial = `No free ${product} seats in ${org.name}. This machine will run as a trial with a watermark on its outputs.`;
      if (Array.isArray(org.holders)) {
        out.holders = org.holders;
        out.addSeats = org.holders.length
          ? "Release a machine you no longer use to free its seat now; that machine is signed out. To add seats, contact CoreVideo."
          : "To add seats, contact CoreVideo.";
      } else {
        out.addSeats = `An admin of ${org.name} can free a seat or add seats.`;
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
  const picked = usable.some((s) => s.id === opts.showId);
  if (required && usable.length === 0) {
    out.blocker = { tone: "warn", text: `You have no shows in ${org.name} to attach this machine to, so you can't approve it. Ask an admin of ${org.name}.` };
    out.approve = "disabled";
    return out;
  }
  out.approve = required && !picked ? "disabled" : "enabled";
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
      return "Choose a show before approving. You can only approve machines for your own shows.";
    case "no-product-access":
      return "Your membership doesn't include this product, so you can't approve this machine.";
    case "volt-off":
      return "Volt is off for this organisation, so this Volt server can't be approved.";
    case "not-pending":
      return "This request has already been decided. Look the code up again to see where it stands.";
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

/** The confirmation after R35. */
export function approvedText(result) {
  const name = result.machine && result.machine.name ? result.machine.name : "The machine";
  if (result.tier === "trial") {
    return `Approved. ${name} finishes signing in on its own in a few seconds. There's no free seat, so it runs as a trial with a watermark on its outputs until a seat is free.`;
  }
  return `Approved. ${name} finishes signing in on its own in a few seconds, with a seat.`;
}
