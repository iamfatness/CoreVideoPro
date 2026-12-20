-- Licence grants (docs/reference/platform-api.md R48-R50; spec 8.3-8.5). Times are epoch milliseconds.
--
-- A grant gives an organisation N free seats of one product from starts_at until ends_at (NULL =
-- open-ended). Only a licence_granter creates or ends one; grants are never deleted, and ending one
-- only sets ends_at (it never touches machines or leases, spec 8.4). Active grants stack: an org's
-- `granted` seats for a product are the sum of its grants with starts_at <= now < ends_at
-- (src/platform/seats.ts grantedSql). `volt` is a switch, so a volt grant's quantity is always 1.
--
-- A grant to an email with no organisation yet has org_id NULL and invite_id naming the
-- new-organisation invite created with it. Accepting that invite (by its link only, never by email
-- match) creates the org and sets org_id in the same D1 batch (src/orgs/invites.ts). Org grants are
-- read with the session's org id (R12) or by the platform routes; pending ones by the platform
-- routes only (src/lib/db.ts NULLABLE_TENANT_TABLES).
CREATE TABLE grants (
  id          TEXT PRIMARY KEY NOT NULL,
  org_id      TEXT REFERENCES orgs (id),
  invite_id   TEXT REFERENCES invites (id),
  product     TEXT NOT NULL CHECK (product IN ('pro', 'edge', 'volt')),
  quantity    INTEGER NOT NULL CHECK (quantity BETWEEN 1 AND 1000),
  starts_at   INTEGER NOT NULL,
  ends_at     INTEGER,
  note        TEXT NOT NULL,
  created_by  TEXT NOT NULL REFERENCES people (id),
  created_at  INTEGER NOT NULL,
  CHECK (org_id IS NOT NULL OR invite_id IS NOT NULL),
  CHECK (product <> 'volt' OR quantity = 1)
);
CREATE INDEX grants_org ON grants (org_id, product, starts_at);
CREATE INDEX grants_invite ON grants (invite_id) WHERE invite_id IS NOT NULL;
