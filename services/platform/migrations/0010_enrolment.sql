-- Enrolment tokens (docs/reference/platform-api.md R30-R32, R39; spec 7.2 "Enrolment tokens"). Times
-- are epoch milliseconds.
--
-- An org admin makes a token for one product (and optionally one show) with an expiry and a
-- maximum number of uses; a machine started with it signs itself in (R39). The token is `cve_` + 256
-- random bits, shown once and stored only as SHA-256 hex. `uses` counts machines enrolled, licensed
-- or trial alike (the token bounds machines, not seats); the enrol UPDATE is conditional on
-- `uses < max_uses`, so racing enrolments never exceed it. Tokens are revoked, never deleted.
-- `created_by` is the creating person's id (never logged). A tenant table (src/lib/db.ts).
CREATE TABLE enrolment_tokens (
  id          TEXT PRIMARY KEY NOT NULL,
  org_id      TEXT NOT NULL REFERENCES orgs (id),
  token_hash  TEXT NOT NULL UNIQUE,
  product     TEXT NOT NULL CHECK (product IN ('pro', 'edge', 'volt-server')),
  show_id     TEXT REFERENCES shows (id),
  expires_at  INTEGER NOT NULL,
  max_uses    INTEGER NOT NULL CHECK (max_uses BETWEEN 1 AND 1000),
  uses        INTEGER NOT NULL DEFAULT 0 CHECK (uses >= 0 AND uses <= max_uses),
  note        TEXT,
  created_by  TEXT NOT NULL,
  created_at  INTEGER NOT NULL,
  revoked_at  INTEGER
);
CREATE INDEX enrolment_tokens_org ON enrolment_tokens (org_id, created_at);
