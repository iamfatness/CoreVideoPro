-- Single sign-on for web surfaces (docs/reference/platform-api.md C9; platform addendum
-- 2026-12-24-platform-sso-connect-addendum.md). Times are epoch milliseconds, as `sessions`; the SSO
-- contract converts to Unix seconds at its boundary.
--
-- sso_codes: one-time authorization codes from R67 GET /sso/authorize. The code is 256 random bits,
-- sent once on the client's registered redirect URI and stored only as
-- HMAC-SHA256(SESSION_KEY, "sso-code:" + code), so a copy of the database cannot be redeemed. Bound
-- to the client, its redirect URI, the person and the PKCE S256 challenge. 60 s, single use (the
-- redeem deletes the row); the sweep deletes expired rows. No tenant data (person-level).
CREATE TABLE sso_codes (
  code_hash     TEXT PRIMARY KEY NOT NULL,
  client        TEXT NOT NULL,
  person_id     TEXT NOT NULL REFERENCES people (id),
  challenge     TEXT NOT NULL,
  redirect_uri  TEXT NOT NULL,
  expires_at    INTEGER NOT NULL
);
CREATE INDEX sso_codes_expires ON sso_codes (expires_at);

-- sso_grants: a web surface's refresh credential for one person (PlatformSso ssoRedeem / ssoAccess /
-- ssoRevoke). Stored only as HMAC-SHA256(SESSION_KEY, "sso-grant:" + grant). 12 h idle, 7 days
-- absolute, ended by the client's sign-out or the person's suspension. No tenant data (person-level).
CREATE TABLE sso_grants (
  id_hash       TEXT PRIMARY KEY NOT NULL,
  client        TEXT NOT NULL,
  person_id     TEXT NOT NULL REFERENCES people (id),
  created_at    INTEGER NOT NULL,
  last_used_at  INTEGER NOT NULL,
  expires_at    INTEGER NOT NULL
);
CREATE INDEX sso_grants_person ON sso_grants (person_id);
