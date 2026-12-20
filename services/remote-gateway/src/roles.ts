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
 * What CVP's switcher lease covers: every action except the reads above, audio.* and the lease
 * actions themselves (an allow-list of exemptions, so a new Program-changing action is covered).
 */
export function leaseCovers(action: string): boolean {
  return !action.startsWith("audio.") && !action.startsWith("control.lease.") && !LEASE_EXEMPT_READS.includes(action);
}

/** Audit kind for a forwarded invoke: lease actions and lease-covered (switcher) actions; else none. */
export function auditKind(action: string): "lease" | "invoke" | null {
  if (action.startsWith("control.lease.")) return "lease";
  return leaseCovers(action) ? "invoke" : null;
}

/** Roles that may receive the A1 monitor-audio track (remote PFL). Every role may view the picture. */
export const MONITOR_AUDIO_ROLES: readonly Role[] = ["a1", "a2", "producer"];
