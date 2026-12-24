// D1 schema facts the code and tests rely on.

/**
 * Tables that hold one organisation's data. Each has `org_id NOT NULL`, and every query on them is
 * scoped by the org id from the verified session or token, never from the request. Each later
 * migration appends its tenant tables here (test/router.test.ts checks the column).
 */
export const TENANT_TABLES: readonly string[] = ["memberships", "join_requests", "shows", "machines", "refresh_credentials", "leases", "enrolment_tokens"];

/**
 * Tables whose rows belong to one organisation when `org_id` is set and to the platform when it is
 * NULL. `invites`: org invites carry the org id and are queried with the session's org id like a
 * tenant table; a new-organisation invite (from a grant) has org_id NULL until it is accepted and
 * is reached only by its token hash or by platform routes. `grants`: an org's grants are read with
 * the session's org id (R12 seats) or by the platform routes (R44, R48-R50); a grant waiting on a
 * new-organisation invite has org_id NULL until that invite is accepted, and is reached only by the
 * platform routes and that acceptance. test/router.test.ts checks the column.
 */
export const NULLABLE_TENANT_TABLES: readonly string[] = ["invites", "grants", "device_codes"];

/*
 * `device_codes` (above): a pending code has org_id NULL and belongs to no org (whoever types the
 * user code approves it into their own current org); approve or deny sets the caller's org id, and
 * from then on only that org sees it (src/machines/device.ts). The machine itself reaches it only by
 * its device code hash, with its own key.
 *
 * Platform-level tables, deliberately in neither list: `revocations` carries org_id (NOT NULL) but
 * is read across organisations by the Service Binding's revocation list (contract C5), and holds
 * machine ids only. `dpop_jtis`, `slug_holds`, `sessions`, `login_states`, `sso_codes` and
 * `sso_grants` hold no tenant data (person-level).
 */
