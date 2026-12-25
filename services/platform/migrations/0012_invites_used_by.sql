-- The invite each member accepted (docs/reference/platform-api.md C8 "Crew": `from_invite`, the
-- newest invite a person used in the org). The crew snapshot looks it up per membership.
CREATE INDEX invites_used_by ON invites (org_id, used_by) WHERE used_by IS NOT NULL;
