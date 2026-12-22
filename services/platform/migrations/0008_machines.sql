-- Machines: device sign-in, refresh credentials, revocations (docs/reference/platform-api.md
-- R34-R38, R40, R43; spec 7.2-7.4). Times are epoch milliseconds.
--
-- No `leases` table here: Task 8 adds it with the real seat count (src/platform/seats.ts refuses to
-- run once a `leases` table exists without that count).

-- A machine signed in to one organisation. Its key never leaves it; only the public JWK and its
-- RFC 7638 thumbprint (jkt) are kept. `pending` from approval until the first token poll, then
-- `active`; `signed_out` / `released` / `revoked` end it (revocations row + refresh family revoked);
-- `abandoned` = approved but never collected (Task 9 sweep). A tenant table (src/lib/db.ts).
CREATE TABLE machines (
  id            TEXT PRIMARY KEY NOT NULL,
  org_id        TEXT NOT NULL REFERENCES orgs (id),
  product       TEXT NOT NULL CHECK (product IN ('pro', 'edge', 'volt-server')),
  name          TEXT NOT NULL,
  os            TEXT NOT NULL,
  kind          TEXT NOT NULL CHECK (kind IN ('venue', 'cloud')),
  jkt           TEXT NOT NULL,
  public_jwk    TEXT NOT NULL,
  show_id       TEXT REFERENCES shows (id),
  -- The approving person's id (device sign-in) or, from Task 9, the enrolment token id.
  signed_in_by  TEXT NOT NULL,
  status        TEXT NOT NULL CHECK (status IN ('pending', 'active', 'signed_out', 'released', 'revoked', 'abandoned')),
  created_at    INTEGER NOT NULL,
  last_seen_at  INTEGER
);
CREATE INDEX machines_org ON machines (org_id, status);
CREATE INDEX machines_show ON machines (org_id, show_id) WHERE show_id IS NOT NULL;

-- OAuth 2.0 device authorization (RFC 8628). The device code is stored only as SHA-256 hex; the
-- user code (8 characters, shown XXXX-XXXX) is a short-lived lookup key, stored normalised (no
-- dash, upper case). org_id is NULL while pending (any signed-in person may approve it into their
-- current org) and set by approve or deny; from then on only that org sees it. jkt binds the code to
-- the key that asked for it: only that key collects the grant. A nullable tenant table
-- (src/lib/db.ts NULLABLE_TENANT_TABLES).
CREATE TABLE device_codes (
  device_code_hash  TEXT PRIMARY KEY NOT NULL,
  user_code         TEXT NOT NULL UNIQUE,
  product           TEXT NOT NULL CHECK (product IN ('pro', 'edge', 'volt-server')),
  machine_name      TEXT NOT NULL,
  os                TEXT NOT NULL,
  kind_hint         TEXT CHECK (kind_hint IS NULL OR kind_hint IN ('venue', 'cloud')),
  jkt               TEXT NOT NULL,
  public_jwk        TEXT NOT NULL,
  status            TEXT NOT NULL CHECK (status IN ('pending', 'approved', 'denied', 'consumed')),
  org_id            TEXT REFERENCES orgs (id),
  show_id           TEXT REFERENCES shows (id),
  machine_id        TEXT,
  approved_by       TEXT,
  interval_s        INTEGER NOT NULL,
  last_poll_at      INTEGER,
  expires_at        INTEGER NOT NULL,
  created_at        INTEGER NOT NULL,
  CHECK (status = 'pending' OR org_id IS NOT NULL)
);
CREATE INDEX device_codes_expires ON device_codes (expires_at);

-- Refresh credentials: `cvr_` + 256 random bits, stored only as SHA-256 hex, bound to the machine
-- key (the machine's jkt), rotated on every use. One family per sign-in: each use marks the row used
-- and names its successor. Reuse of a spent credential (outside the 120 s retry rule) revokes the
-- whole family and the machine. `retries`: a used credential may be retried once within 120 s
-- (its successor then cancelled, `superseded = 1`); a second retry, or presenting a superseded
-- credential, is reuse. A tenant table (src/lib/db.ts).
CREATE TABLE refresh_credentials (
  id            TEXT PRIMARY KEY NOT NULL,
  machine_id    TEXT NOT NULL REFERENCES machines (id),
  org_id        TEXT NOT NULL REFERENCES orgs (id),
  family_id     TEXT NOT NULL,
  token_hash    TEXT NOT NULL UNIQUE,
  created_at    INTEGER NOT NULL,
  used_at       INTEGER,
  successor_id  TEXT,
  retries       INTEGER NOT NULL DEFAULT 0 CHECK (retries IN (0, 1)),
  superseded    INTEGER NOT NULL DEFAULT 0 CHECK (superseded IN (0, 1)),
  expires_at    INTEGER NOT NULL,
  revoked_at    INTEGER
);
CREATE INDEX refresh_credentials_family ON refresh_credentials (family_id);
CREATE INDEX refresh_credentials_machine ON refresh_credentials (org_id, machine_id);

-- Revocation list (contract C5): machine ids (and, from phase 3, token jtis) revoked in the last
-- access-token lifetime. Platform-level by design: the list is read across organisations by the
-- Service Binding (Task 9), so it is not a tenant table; org_id records whose entry it is.
CREATE TABLE revocations (
  kind        TEXT NOT NULL CHECK (kind IN ('machine', 'jti')),
  value       TEXT NOT NULL,
  org_id      TEXT NOT NULL REFERENCES orgs (id),
  revoked_at  INTEGER NOT NULL,
  expires_at  INTEGER NOT NULL,
  PRIMARY KEY (kind, value)
);
CREATE INDEX revocations_expires ON revocations (expires_at);
