// Input validators shared by the Worker, the Directory and the ShowRoom (one definition each).

export const SHOW_ID_RE = /^[A-Za-z0-9_-]{3,64}$/;
const EMAIL_RE = /^[^\s@<>"']{1,64}@[^\s@<>"']{1,255}$/;
export const MAX_NAME_LENGTH = 64;

/**
 * Display name: control characters stripped, whitespace collapsed, at most 64 characters.
 * Returns null when invalid; "" only when allowEmpty (undefined counts as empty then).
 */
export function cleanName(value: unknown, allowEmpty = false): string | null {
  if (typeof value !== "string") return allowEmpty && value === undefined ? "" : null;
  const v = value.replace(/[\u0000-\u001f\u007f]/g, "").replace(/\s+/g, " ").trim();
  if (v.length > MAX_NAME_LENGTH) return null;
  if (v.length === 0 && !allowEmpty) return null;
  return v;
}

export function cleanEmail(value: unknown): string | null {
  if (typeof value !== "string") return null;
  const v = value.trim().toLowerCase();
  return EMAIL_RE.test(v) ? v : null;
}

/** Invite lifetime: default 7 days, at most 90. Returns hours, or null when invalid. */
export const DEFAULT_INVITE_TTL_HOURS = 24 * 7;
export const MAX_INVITE_TTL_HOURS = 24 * 90;
export function inviteTtlHours(value: unknown): number | null {
  if (value === undefined) return DEFAULT_INVITE_TTL_HOURS;
  if (typeof value !== "number" || !Number.isFinite(value) || value <= 0 || value > MAX_INVITE_TTL_HOURS) return null;
  return value;
}
