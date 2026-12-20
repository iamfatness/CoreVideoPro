// Role allow-lists, remote-protocol.md section 5.

export const ROLES = ["td", "a1", "a2", "gfx", "producer"] as const;
export type Role = (typeof ROLES)[number];

export function isRole(value: unknown): value is Role {
  return typeof value === "string" && (ROLES as readonly string[]).includes(value);
}

/**
 * A rule ending in ".*" matches that namespace and anything below it ("transport.*" matches
 * "transport.cut" but not "transport" or "transportx.cut"). Any other rule is an exact action.
 */
const ALLOW: Record<Role, readonly string[]> = {
  td: ["transport.*", "scene.*", "input.preview", "input.program", "graphics.*", "qa.*", "control.lease.*"],
  gfx: ["graphics.*", "qa.*"],
  a1: ["audio.*"],
  a2: ["audio.*"],
  producer: [],
};

const DENY: Record<Role, readonly string[]> = {
  td: [],
  gfx: [],
  a1: [],
  a2: ["audio.mastering.*", "audio.masterLimiter.*"],
  producer: [],
};

/** Roles that receive the meters channel. */
export const METER_ROLES: readonly Role[] = ["a1", "a2", "producer"];

function matches(rule: string, action: string): boolean {
  if (rule.endsWith(".*")) {
    const prefix = rule.slice(0, -1); // keep the trailing dot
    return action.startsWith(prefix) && action.length > prefix.length;
  }
  return action === rule;
}

export function roleMayInvoke(role: Role, action: string): boolean {
  if (DENY[role].some((r) => matches(r, action))) return false;
  return ALLOW[role].some((r) => matches(r, action));
}

/**
 * Reads CVP exempts from the switcher lease (ControlLease.ReadOnlyActionIds in
 * docs/reference/remote-control-api.md). Keep in step with public/client.js.
 */
export const LEASE_EXEMPT_READS: readonly string[] = [
  "scene.list",
  "qa.list",
  "zoom.speaker.status",
  "tiles.hands.state",
  "mukana.names.state",
  "graphics.playlist.list",
  "graphics.layout.list",
  "graphics.template.list",
  "graphics.strip",
];

/**
 * Namespaces outside CVP's switcher lease (ControlLease.LeaseExemptPrefixes). audio.*: the A1 desk is
 * not the switcher. control.lease.*: the lease actions. graphics.*, qa.* and ohg.gfx.*: graphics are not
 * switcher actions (owner ruling 2026-12-20), so a GFX operator fires them while a TD holds the lease;
 * roles still decide who may. Keep in step with public/client.js.
 */
export const LEASE_EXEMPT_PREFIXES: readonly string[] = ["audio.", "control.lease.", "graphics.", "qa.", "ohg.gfx."];

/**
 * Graphics actions that drive the switcher, so the lease still covers them (ControlLease.SwitcherGraphicsActionIds):
 * a shot layout cues its scene to Preview and Takes; cancel stops that cue; cut.ties arms the next cut.
 */
export const LEASE_SWITCHER_GRAPHICS: readonly string[] = [
  "graphics.layout.cue",
  "graphics.layout.take",
  "graphics.layout.cancel",
  "graphics.cut.ties",
];

/**
 * What CVP's switcher lease covers: every action except the reads above and the exempt namespaces,
 * less the switcher graphics (an allow-list of exemptions, so a new Program-changing action is covered).
 */
export function leaseCovers(action: string): boolean {
  if (LEASE_EXEMPT_READS.includes(action)) return false;
  if (LEASE_SWITCHER_GRAPHICS.includes(action)) return true;
  return !LEASE_EXEMPT_PREFIXES.some((p) => action.startsWith(p));
}

/**
 * Audit kind for a forwarded invoke: lease actions, and every action that changes the show except audio
 * (switcher invokes, graphics and Q&A); reads and audio are not audited.
 */
export function auditKind(action: string): "lease" | "invoke" | null {
  if (action.startsWith("control.lease.")) return "lease";
  if (action.startsWith("audio.") || LEASE_EXEMPT_READS.includes(action)) return null;
  return "invoke";
}

/** Roles that may receive the A1 monitor-audio track (remote PFL). Every role may view the picture. */
export const MONITOR_AUDIO_ROLES: readonly Role[] = ["a1", "a2", "producer"];
