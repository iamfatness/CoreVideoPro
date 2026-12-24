// Organisations: creation, names, join codes.
//
// A join code is 10 characters from JOIN_CODE_ALPHABET (no vowels, so no words; no 0/1/O/I/U/Y),
// about 48 bits. It is stored normalised (no dash) in orgs.join_code and shown as XXXXX-XXXXX to
// the org's admins only. Lookups are rate limited per person (JOIN_LIMITER, 10 per minute), and a
// rotation replaces it at once. Codes never go into logs or the audit.

import { audit, type AuditActor } from "../lib/audit";
import { newId } from "../lib/crypto";
import { HttpError } from "../lib/http";

export const JOIN_CODE_ALPHABET = "BCDFGHJKLMNPQRSTVWXZ23456789";
const JOIN_CODE_LEN = 10;
export const JOIN_CODE_RE = new RegExp(`^[${JOIN_CODE_ALPHABET}]{${JOIN_CODE_LEN}}$`);
export const ALL_PRODUCTS = ["pro", "edge", "volt", "connect"] as const;
export const MAX_ORG_NAME = 80;
/** A person may own at most this many organisations (R9 409 too-many-orgs). */
export const MAX_OWNED_ORGS = 20;
/** Retries when a fresh join code collides with an existing one (UNIQUE). */
const CODE_ATTEMPTS = 3;

/** A fresh join code, shown form (XXXXX-XXXXX). Uniform over the alphabet (rejection sampling). */
export function newJoinCode(): string {
  const n = JOIN_CODE_ALPHABET.length;
  const limit = 256 - (256 % n);
  let out = "";
  while (out.length < JOIN_CODE_LEN) {
    const buf = new Uint8Array(16);
    crypto.getRandomValues(buf);
    for (const b of buf) {
      if (b < limit && out.length < JOIN_CODE_LEN) out += JOIN_CODE_ALPHABET[b % n];
    }
  }
  return formatCode(out);
}

/** Upper-case with spaces and dashes removed (what a person typed -> the stored form). */
export function normaliseCode(s: string): string {
  return s.toUpperCase().replace(/[\s-]+/g, "");
}

/** Stored form -> shown form. */
export function formatCode(stored: string): string {
  return `${stored.slice(0, 5)}-${stored.slice(5)}`;
}

/** A trimmed organisation name of 1-80 characters without control characters, or null. */
export function cleanOrgName(value: unknown): string | null {
  if (typeof value !== "string") return null;
  const v = value.trim();
  if (v.length < 1 || v.length > MAX_ORG_NAME || /[\u0000-\u001f\u007f-\u009f\u2028\u2029]/.test(v)) return null;
  return v;
}

function isUniqueViolation(err: unknown): boolean {
  return err instanceof Error && /UNIQUE constraint failed/i.test(err.message);
}

/**
 * A new organisation with `person_id` as its owner (all products, every show), a fresh join code,
 * and no seats. Audited `org.create`. The caller checks the owned-org cap.
 */
export async function createOrg(db: D1Database, person_id: string, name: string, now: number, actor?: AuditActor): Promise<{ id: string; name: string }> {
  const who: AuditActor = actor ?? { kind: "person", id: person_id, label: null };
  for (let attempt = 1; ; attempt++) {
    const id = newId("o");
    try {
      await db.batch([
        db.prepare("INSERT INTO orgs (id, name, status, founding, join_code, created_at, created_by) VALUES (?, ?, 'active', 0, ?, ?, ?)").bind(
          id,
          name,
          normaliseCode(newJoinCode()),
          now,
          person_id,
        ),
        db
          .prepare(
            "INSERT INTO memberships (org_id, person_id, org_role, crew_role, products, shows, status, created_at, created_by, last_used_at) VALUES (?, ?, 'owner', NULL, ?, NULL, 'active', ?, ?, ?)",
          )
          .bind(id, person_id, JSON.stringify(ALL_PRODUCTS), now, person_id, now),
        audit(db, { at: now, org_id: id, actor: who, action: "org.create", target: id }),
      ]);
      return { id, name };
    } catch (err) {
      if (attempt >= CODE_ATTEMPTS || !isUniqueViolation(err)) throw err;
    }
  }
}

/** Renames org `org_id`. Audited `org.rename`. */
export async function renameOrg(db: D1Database, org_id: string, actor: AuditActor, name: string, now: number): Promise<void> {
  await db.batch([
    db.prepare("UPDATE orgs SET name = ? WHERE id = ?").bind(name, org_id),
    audit(db, { at: now, org_id, actor, action: "org.rename", target: org_id }),
  ]);
}

/** Replaces org `org_id`'s join code; returns the new one (shown form). Audited without the code. */
export async function rotateJoinCode(db: D1Database, org_id: string, actor: AuditActor, now: number): Promise<string> {
  for (let attempt = 1; ; attempt++) {
    const code = newJoinCode();
    try {
      await db.batch([
        db.prepare("UPDATE orgs SET join_code = ? WHERE id = ?").bind(normaliseCode(code), org_id),
        audit(db, { at: now, org_id, actor, action: "org.join-code.rotate", target: org_id }),
      ]);
      return code;
    } catch (err) {
      if (attempt >= CODE_ATTEMPTS || !isUniqueViolation(err)) throw err;
    }
  }
}

/** Org `org_id`'s join code (shown form), or null. */
export async function joinCodeOf(db: D1Database, org_id: string): Promise<string | null> {
  const stored = await db.prepare("SELECT join_code FROM orgs WHERE id = ?").bind(org_id).first<string | null>("join_code");
  return stored ? formatCode(stored) : null;
}

/** Throws 409 too-many-orgs when `person_id` already owns MAX_OWNED_ORGS organisations. */
export async function checkOwnedCap(db: D1Database, person_id: string): Promise<void> {
  const n = await db.prepare("SELECT COUNT(*) AS n FROM memberships WHERE person_id = ? AND org_role = 'owner'").bind(person_id).first<number>("n");
  if ((n ?? 0) >= MAX_OWNED_ORGS) throw new HttpError(409, "too-many-orgs");
}
