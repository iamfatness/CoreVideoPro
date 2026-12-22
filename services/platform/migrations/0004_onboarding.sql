-- Onboarding: invites and join requests (docs/reference/platform-api.md R9-R11, R18-R23).
-- Times are epoch milliseconds.

-- An invite joins one person to an organisation with the membership it names (org_id set), or,
-- from a grant (Task 6), creates a new organisation named new_org_name with that person as owner
-- (org_id NULL until accepted, then the new org's id). Org invites are read and written only with
-- the org_id of the admin's session; the token itself is never stored, only its SHA-256.
-- `email` (lower-cased) is optional: an open email invite is also accepted at sign-in by a verified
-- Google email equal to it. Single use: used_at / used_by are set once.
CREATE TABLE invites (
  id            TEXT PRIMARY KEY NOT NULL,
  org_id        TEXT REFERENCES orgs (id),
  email         TEXT,
  token_hash    TEXT NOT NULL UNIQUE,
  org_role      TEXT NOT NULL CHECK (org_role IN ('owner', 'admin', 'member')),
  crew_role     TEXT CHECK (crew_role IS NULL OR crew_role IN ('td', 'a1', 'a2', 'gfx', 'producer')),
  -- JSON array, subset of ["pro","edge","volt"].
  products      TEXT NOT NULL DEFAULT '[]',
  -- JSON array of show ids, or NULL for every show.
  shows         TEXT,
  new_org_name  TEXT,
  grant_id      TEXT,
  expires_at    INTEGER NOT NULL,
  used_at       INTEGER,
  used_by       TEXT REFERENCES people (id),
  revoked_at    INTEGER,
  created_by    TEXT,
  created_at    INTEGER NOT NULL,
  CHECK (org_id IS NOT NULL OR new_org_name IS NOT NULL)
);
CREATE INDEX invites_org ON invites (org_id, created_at);
CREATE INDEX invites_open_email ON invites (email) WHERE email IS NOT NULL AND used_at IS NULL AND revoked_at IS NULL;

-- A person asking to join an organisation with its join code. One pending request per person per
-- organisation; declined people may ask again.
CREATE TABLE join_requests (
  id          TEXT PRIMARY KEY NOT NULL,
  org_id      TEXT NOT NULL REFERENCES orgs (id),
  person_id   TEXT NOT NULL REFERENCES people (id),
  status      TEXT NOT NULL CHECK (status IN ('pending', 'approved', 'declined')),
  created_at  INTEGER NOT NULL,
  decided_by  TEXT,
  decided_at  INTEGER
);
CREATE UNIQUE INDEX join_requests_one_pending ON join_requests (org_id, person_id) WHERE status = 'pending';
CREATE INDEX join_requests_org ON join_requests (org_id, created_at);
CREATE INDEX join_requests_person ON join_requests (person_id, created_at);
