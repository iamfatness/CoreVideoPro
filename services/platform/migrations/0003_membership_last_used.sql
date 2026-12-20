-- When the person last opened this organisation (sign-in or POST /api/session/org), epoch ms.
-- A new session opens the most recently used active membership. NULL = never opened.
ALTER TABLE memberships ADD COLUMN last_used_at INTEGER;
