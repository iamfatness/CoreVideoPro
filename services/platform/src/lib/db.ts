// D1 schema facts the code and tests rely on.

/**
 * Tables that hold one organisation's data. Each has `org_id NOT NULL`, and every query on them is
 * scoped by the org id from the verified session or token, never from the request. Each later
 * migration appends its tenant tables here (test/router.test.ts checks the column).
 */
export const TENANT_TABLES: readonly string[] = ["memberships"];
