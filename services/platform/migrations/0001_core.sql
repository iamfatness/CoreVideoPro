-- Core schema: organisations, people and their sign-in identities, memberships, platform roles,
-- sessions, pending logins, audit. Times are Unix epoch milliseconds. Ids are `<prefix>_<16 chars>`
-- (src/lib/crypto.ts newId). Every tenant table carries org_id NOT NULL and is listed in
-- TENANT_TABLES (src/lib/db.ts).

CREATE TABLE orgs (
  id          TEXT PRIMARY KEY NOT NULL,
  name        TEXT NOT NULL,
  status      TEXT NOT NULL DEFAULT 'active' CHECK (status IN ('active', 'suspended')),
  founding    INTEGER NOT NULL DEFAULT 0 CHECK (founding IN (0, 1)),
  join_code   TEXT UNIQUE,
  created_at  INTEGER NOT NULL,
  created_by  TEXT
);

CREATE TABLE people (
  id               TEXT PRIMARY KEY NOT NULL,
  -- Display only unless a verified sign-in vouches for it (see sign_ins.email_verified).
  email            TEXT,
  name             TEXT NOT NULL DEFAULT '',
  status           TEXT NOT NULL DEFAULT 'active' CHECK (status IN ('active', 'suspended')),
  created_at       INTEGER NOT NULL,
  last_sign_in_at  INTEGER
);

-- A person is matched by (provider, subject) only. Google: `sub`. Microsoft: `tid:oid`.
CREATE TABLE sign_ins (
  provider        TEXT NOT NULL CHECK (provider IN ('google', 'microsoft')),
  subject         TEXT NOT NULL,
  person_id       TEXT NOT NULL REFERENCES people (id),
  email           TEXT,
  email_verified  INTEGER NOT NULL DEFAULT 0 CHECK (email_verified IN (0, 1)),
  created_at      INTEGER NOT NULL,
  PRIMARY KEY (provider, subject)
);
CREATE INDEX sign_ins_person ON sign_ins (person_id);

CREATE TABLE memberships (
  org_id      TEXT NOT NULL REFERENCES orgs (id),
  person_id   TEXT NOT NULL REFERENCES people (id),
  org_role    TEXT NOT NULL CHECK (org_role IN ('owner', 'admin', 'member')),
  crew_role   TEXT CHECK (crew_role IS NULL OR crew_role IN ('td', 'a1', 'a2', 'gfx', 'producer')),
  -- JSON array, subset of ["pro","edge","volt"].
  products    TEXT NOT NULL DEFAULT '[]',
  -- JSON array of show ids, or NULL for every show.
  shows       TEXT,
  status      TEXT NOT NULL DEFAULT 'active' CHECK (status IN ('active', 'suspended')),
  created_at  INTEGER NOT NULL,
  created_by  TEXT,
  PRIMARY KEY (org_id, person_id)
);
CREATE INDEX memberships_person ON memberships (person_id);

CREATE TABLE platform_roles (
  person_id  TEXT NOT NULL REFERENCES people (id),
  role       TEXT NOT NULL CHECK (role IN ('platform_admin', 'licence_granter')),
  PRIMARY KEY (person_id, role)
);

-- id_hash = HMAC-SHA256(SESSION_KEY, session id). The session id itself is never stored.
CREATE TABLE sessions (
  id_hash       TEXT PRIMARY KEY NOT NULL,
  person_id     TEXT NOT NULL REFERENCES people (id),
  current_org   TEXT,
  acting        INTEGER NOT NULL DEFAULT 0 CHECK (acting IN (0, 1)),
  csrf          TEXT NOT NULL,
  created_at    INTEGER NOT NULL,
  last_seen_at  INTEGER NOT NULL,
  expires_at    INTEGER NOT NULL
);
CREATE INDEX sessions_person ON sessions (person_id);

-- state_hash = HMAC-SHA256(SESSION_KEY, OAuth state). Rows live for the length of one sign-in.
CREATE TABLE login_states (
  state_hash  TEXT PRIMARY KEY NOT NULL,
  provider    TEXT NOT NULL CHECK (provider IN ('google', 'microsoft')),
  verifier    TEXT NOT NULL,
  nonce       TEXT NOT NULL,
  return_to   TEXT NOT NULL,
  expires_at  INTEGER NOT NULL
);

-- Never holds secrets, tokens, codes, cookies or their hashes.
CREATE TABLE audit (
  id           INTEGER PRIMARY KEY AUTOINCREMENT,
  at           INTEGER NOT NULL,
  org_id       TEXT,
  actor_kind   TEXT NOT NULL CHECK (actor_kind IN ('person', 'machine', 'platform', 'system')),
  actor_id     TEXT,
  actor_label  TEXT,
  action       TEXT NOT NULL,
  target       TEXT,
  outcome      TEXT NOT NULL CHECK (outcome IN ('ok', 'denied', 'failed')),
  detail       TEXT
);
CREATE INDEX audit_org ON audit (org_id, id);
