// People and their sign-in identities. A person is matched by (provider, subject) and nothing else:
// never by email, so a second account that reports the same address is a different person.

import { audit } from "../lib/audit";
import { newId } from "../lib/crypto";
import type { ProviderId } from "./providers";

export type Identity = { provider: ProviderId; subject: string; email: string; emailVerified: boolean; name: string };

/** `denied` carries the person id so the refusal can be audited against them. */
export type Resolved = { person_id: string; created: boolean } | { denied: "suspended"; person_id: string };

type Found = { person_id: string; status: string };

async function find(db: D1Database, id: Identity): Promise<Found | null> {
  return db
    .prepare("SELECT p.id AS person_id, p.status AS status FROM sign_ins s JOIN people p ON p.id = s.person_id WHERE s.provider = ? AND s.subject = ?")
    .bind(id.provider, id.subject)
    .first<Found>();
}

/**
 * The person signing in with `id`, created on first sign-in. Display fields (email, name) follow the
 * latest sign-in; whether the email is verified is kept on the sign-in row, per provider.
 */
export async function resolvePerson(db: D1Database, id: Identity, now: number): Promise<Resolved> {
  const email = id.email || null;
  const verified = id.emailVerified && email !== null ? 1 : 0;
  let found = await find(db, id);
  if (!found) {
    const person_id = newId("p");
    try {
      await db.batch([
        db.prepare("INSERT INTO people (id, email, name, status, created_at, last_sign_in_at) VALUES (?, ?, ?, 'active', ?, ?)").bind(
          person_id,
          email,
          id.name,
          now,
          now,
        ),
        db.prepare("INSERT INTO sign_ins (provider, subject, person_id, email, email_verified, created_at) VALUES (?, ?, ?, ?, ?, ?)").bind(
          id.provider,
          id.subject,
          person_id,
          email,
          verified,
          now,
        ),
        audit(db, { at: now, org_id: null, actor: { kind: "person", id: person_id, label: email }, action: "person.create", target: person_id, detail: id.provider }),
      ]);
      return { person_id, created: true };
    } catch (err) {
      // Two first sign-ins raced on the same subject: the other one created the person.
      found = await find(db, id);
      if (!found) throw err;
    }
  }
  if (found.status !== "active") return { denied: "suspended", person_id: found.person_id };
  await db.batch([
    db.prepare("UPDATE sign_ins SET email = ?, email_verified = ? WHERE provider = ? AND subject = ?").bind(email, verified, id.provider, id.subject),
    db
      .prepare("UPDATE people SET email = COALESCE(?, email), name = CASE WHEN ? = '' THEN name ELSE ? END, last_sign_in_at = ? WHERE id = ?")
      .bind(email, id.name, id.name, now, found.person_id),
  ]);
  return { person_id: found.person_id, created: false };
}
