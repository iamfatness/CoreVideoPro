// The founding organisation (spec 8.3): created at the owner's first sign-in, once.
//
// The owner is the Google account whose verified email is BOOTSTRAP_OWNER_EMAIL (a Worker secret,
// one address). A Microsoft email is never trusted for this, and neither is an unverified Google one.
// Bootstrap happens only while nobody holds licence_granter, checked inside the same D1 batch that
// writes it, so two racing sign-ins cannot both found an organisation. Grants are not created here:
// the owner sets the founding org's open-ended grant later.

import { newId } from "../lib/crypto";
import type { Identity } from "./people";

export const FOUNDING_ORG_NAME = "CoreVideo";
export const FOUNDING_PRODUCTS: readonly string[] = ["pro", "edge", "volt", "connect"];

/** BOOTSTRAP_OWNER_EMAIL lower-cased and trimmed, or null unless it is exactly one address. */
export function bootstrapEmail(env: Env): string | null {
  const v = (env.BOOTSTRAP_OWNER_EMAIL ?? "").trim().toLowerCase();
  return /^[^\s,;@]+@[^\s,;@]+$/.test(v) ? v : null;
}

/** Creates the founding org with `person_id` as its owner when every condition holds; true if it did. */
export async function maybeBootstrap(db: D1Database, env: Env, person_id: string, id: Identity, now: number): Promise<boolean> {
  const owner = bootstrapEmail(env);
  if (!owner || id.provider !== "google" || !id.emailVerified || id.email !== owner) return false;

  const org_id = newId("o");
  // Every statement after the first only runs if the first one created the org.
  const created = "EXISTS (SELECT 1 FROM orgs WHERE id = ?)";
  const results = await db.batch([
    db
      .prepare(
        "INSERT INTO orgs (id, name, status, founding, created_at, created_by) SELECT ?, ?, 'active', 1, ?, ? WHERE NOT EXISTS (SELECT 1 FROM platform_roles WHERE role = 'licence_granter')",
      )
      .bind(org_id, FOUNDING_ORG_NAME, now, person_id),
    db
      .prepare(
        `INSERT INTO memberships (org_id, person_id, org_role, crew_role, products, shows, status, created_at, created_by, last_used_at) SELECT ?, ?, 'owner', NULL, ?, NULL, 'active', ?, ?, ? WHERE ${created}`,
      )
      .bind(org_id, person_id, JSON.stringify(FOUNDING_PRODUCTS), now, person_id, now, org_id),
    db.prepare(`INSERT INTO platform_roles (person_id, role) SELECT ?, 'platform_admin' WHERE ${created}`).bind(person_id, org_id),
    db.prepare(`INSERT INTO platform_roles (person_id, role) SELECT ?, 'licence_granter' WHERE ${created}`).bind(person_id, org_id),
    // The audit row (src/lib/audit.ts shape), written only when the org was.
    db
      .prepare(
        `INSERT INTO audit (at, org_id, actor_kind, actor_id, actor_label, action, target, outcome, detail) SELECT ?, ?, 'person', ?, ?, 'org.bootstrap', ?, 'ok', NULL WHERE ${created}`,
      )
      .bind(now, org_id, person_id, id.email, org_id, org_id),
  ]);
  return results[0].meta.changes === 1;
}
