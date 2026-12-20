-- Whether people.email is verified (docs/reference/platform-api.md R7, R15, R21). Only a Google
-- sign-in with email_verified sets it; a Microsoft email is never verified ("nOAuth", Review Focus 1).
-- Every view that shows a person's email shows this flag beside it, so an admin deciding on a join
-- request can tell a claimed address from a proven one. An unverified address never replaces a
-- verified one at sign-in (src/auth/people.ts resolvePerson).
ALTER TABLE people ADD COLUMN email_verified INTEGER NOT NULL DEFAULT 0 CHECK (email_verified IN (0, 1));

-- Existing people: verified when one of their sign-ins carries the same address, verified.
UPDATE people SET email_verified = 1
WHERE email IS NOT NULL
  AND EXISTS (SELECT 1 FROM sign_ins s WHERE s.person_id = people.id AND s.email = people.email AND s.email_verified = 1);
