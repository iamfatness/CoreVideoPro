// D1 schema facts the code and tests rely on.

/**
 * Tables that hold one organisation's data. Each has `org_id NOT NULL`, and every query on them is
 * scoped by the org id from the verified session or token, never from the request. Each later
 * migration appends its tenant tables here (test/router.test.ts checks the column).
 */
export const TENANT_TABLES: readonly string[] = ["memberships", "join_requests", "shows"];

/**
 * Tables whose rows belong to one organisation when `org_id` is set and to the platform when it is
 * NULL. `invites`: org invites carry the org id and are queried with the session's org id like a
 * tenant table; a new-organisation invite (from a grant) has org_id NULL until it is accepted and
 * is reached only by its token hash or by platform routes. test/router.test.ts checks the column.
 */
export const NULLABLE_TENANT_TABLES: readonly string[] = ["invites"];
