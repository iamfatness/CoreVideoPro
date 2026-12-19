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
