-- DPoP proof replay memory (docs/reference/platform-api.md C3). One row per accepted proof, keyed
-- `<jkt>.<jti>` (key thumbprint + proof jti), kept 600 s (twice the 300 s iat window) and swept by
-- the cron. Not a tenant table: it holds no organisation data. expires_at is epoch milliseconds.
CREATE TABLE dpop_jtis (
  jti         TEXT PRIMARY KEY NOT NULL,
  expires_at  INTEGER NOT NULL
);
CREATE INDEX dpop_jtis_expires ON dpop_jtis (expires_at);
