// Role allow-lists, remote-protocol.md section 5.

import { isLeaseCovered, READ_ONLY_ACTIONS } from "./lease-actions";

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

/**
 * Roles limited to the actions outside the switcher lease. GFX fires overlay graphics and Q&A at any
 * time (owner ruling 2026-12-20), so it must never reach a graphics action that changes Program
 * composition or the next Take (graphics.layout.take, graphics.toPreview, Tile names, ...): with the
 * lease free, that would let GFX cut Program. Which actions those are is generated from CVP's
 * registry (src/lease-actions.ts).
 */
const LEASE_EXEMPT_ONLY: ReadonlySet<Role> = new Set<Role>(["gfx"]);

export function roleMayInvoke(role: Role, action: string): boolean {
  if (DENY[role].some((r) => matches(r, action))) return false;
  if (LEASE_EXEMPT_ONLY.has(role) && isLeaseCovered(action)) return false;
  return ALLOW[role].some((r) => matches(r, action));
}

/**
 * Audit kind for a forwarded invoke: lease actions, and every action that changes the show except
 * audio (switcher, graphics and Q&A invokes). Reads (READ_ONLY_ACTIONS, generated from CVP's
 * registry) and audio (faders, not logged) are not audited.
 */
export function auditKind(action: string): "lease" | "invoke" | null {
  if (action.startsWith("control.lease.")) return "lease";
  if (action.startsWith("audio.") || READ_ONLY_ACTIONS.has(action)) return null;
  return "invoke";
}

/** Roles that may receive the A1 monitor-audio track (remote PFL). Every role may view the picture. */
export const MONITOR_AUDIO_ROLES: readonly Role[] = ["a1", "a2", "producer"];
