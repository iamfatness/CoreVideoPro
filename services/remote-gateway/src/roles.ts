// Role allow-lists, remote-protocol.md section 5.

import { AUDIO_ACTIONS, EXEMPT_FIELDS, LEASE_ACTIONS, READ_ONLY_ACTIONS, roleAllows } from "./access-rules";

export const ROLES = ["td", "a1", "a2", "gfx", "producer", "eic"] as const;
export type Role = (typeof ROLES)[number];

export function isRole(value: unknown): value is Role {
  return typeof value === "string" && (ROLES as readonly string[]).includes(value);
}

/** Roles that receive the meters channel. */
export const METER_ROLES: readonly Role[] = ["a1", "a2", "producer", "eic"];

/**
 * The role table (role-table.json) and the switcher-lease allow-list, from the one generated module the
 * pages also run (src/access-rules.ts). The gfx role reaches only the allow-list (lower thirds, Q&A,
 * scoreboard, clocks, reads), the same whatever lease rules CVP advertises: an older CVP (v1.5.0, rules 1)
 * still enforces its own lease on top, so a gfx call there works only while nobody holds the switcher,
 * exactly as before. CVP refuses a call whose target drives the switcher (needs-switcher).
 */
export function roleMayInvoke(role: Role, action: string, args?: unknown): boolean {
  return roleAllows(role, action, args);
}

/**
 * Audit kind for a forwarded invoke, from the generated data: lease actions, and every action that
 * changes the show except audio (switcher, graphics and Q&A invokes). Reads and audio (faders) are not
 * audited.
 */
export function auditKind(action: string): "lease" | "invoke" | null {
  if (LEASE_ACTIONS.has(action)) return "lease";
  if (AUDIO_ACTIONS.has(action) || READ_ONLY_ACTIONS.has(action)) return null;
  return "invoke";
}

/** Roles that may receive the A1 monitor-audio track (remote PFL). Every role may view the picture. */
export const MONITOR_AUDIO_ROLES: readonly Role[] = ["a1", "a2", "producer", "eic"];

/**
 * How long repeats of one action from one connection are folded into one audit row. Value updates
 * that run at rate (clock samples, scoreboard, instance data pushes: the actions with content
 * allow-lists, EXEMPT_FIELDS) are audited once a minute per action; every other change every 2 s
 * (joystick drags).
 */
export function auditWindowMs(action: string): number {
  return Object.hasOwn(EXEMPT_FIELDS, action) ? 60_000 : 2_000;
}
