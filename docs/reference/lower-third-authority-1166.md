# Four-hour follow-on specification — lower-third authority (#1166)

**Superseded by graphics operate P1 Task 10 (2026-11-29, branch feat/graphics-operate):** the legacy keyer was retired
instead of routed. Instances are the only lower-third authority (adopted on core ready), `graphics.authority.set legacy` is
refused, the shell always syncs `key:lower-third` hidden, and the footer button / `graphics.lowerThird.*` drive only the
Guest row. See `graphics-playout.md`, "One truth for Preview and Program". Packaged pixel verification of the original
failed acceptance is still owed; the compiled probe `issue-1166-hide-leaves-nothing-on-program` runs without a core.

Observed on packaged c9ab4c55: graphics.lowerThird.set(false) accepts a playlist no-op while the native legacy lower third remains on-air. Guest playlist rows exist, but lower-third authority has not migrated to instances. This reproduces with Auto on and off.

Specification: Show may adopt playlist authority through the existing accepted-show path. Hide and toggle must target the authority that currently owns Program, including a legacy key when playlist rows exist. A manual Hide suppresses later Auto lower-third enablement until a deliberate Show/rebuild action resets that intent. Private Cue and unrelated graphics remain unchanged. A successful no-op is valid only when the owning authority already has no visible lower third.

Plan: reproduce the legacy-authority/playlist-present case through the actual routing consumer. Extract a focused authority/intent router if needed; keep new behavior out of StudioViewModel.cs. Cover legacy and instances, playlist present/absent, Show/Hide/toggle, rejected operations and manual suppression. Verify native output through packaged control and pixels/state, including Auto remaining active. Preserve the original failed evidence and do not replace it with unit-only acceptance.

Acceptance: legacy graphic keys out after accepted Hide; toggle keys out rather than adopting/showing another row; Auto does not restore it; managed playlist Show/Hide retains its existing behavior and private isolation. Run targeted/full managed regression and compiled Graphics probe, then actual populated-meeting rehearsal.

Risks: lowerThirdOnAir, nativeLowerThirdVisible and playlist strip describe different authorities; tests must inspect the active owner, not a convenient unrelated field. Native asynchronous key-out needs bounded observed completion. Owner usability remains independent.

Compiled regression: the real control action with a seeded Guest row and legacy authority fails before the fix: accepted Hide leaves ProgramLowerThirdEnabled true. After routing by active authority, all 50 Graphics checks pass, including Hide, toggle and idempotent Hide; the isolated playlist is restored before existing assigned-Show checks. Footer and control API toggle share the same owner-aware visible intent. Explicit successful legacy Hide records automation suppression even when already hidden. Actual native Auto/Program verification remains pending.

The first packaged follow-on correctly removed the native key, but restarting Auto re-enabled its `automation-lower-third` graphic row. The legacy visibility OR treated that row as an explicit graphic and bypassed manual suppression. `LegacyLowerThirdVisibilityPolicy` now excludes only that automation-owned row while manual suppression is active; deliberately enabled user graphics retain their behavior. Two regression tests fail against the old visibility calculation and pass with the focused policy. Live acceptance waits for both native visibility and the shell key-out animation to finish before observing Auto and restarting it. The failed initial live observations remain retained as evidence.

Packaged native acceptance on 84813fa1: all 46 live assertions pass in the populated test meeting. A visible legacy key with Guest rows keys out after Hide; both native visibility and shell animation finish; it stays hidden for 10 seconds under Auto and another 10 seconds after Auto restart; repeated Hide is idempotent and captions remain off. Separate manual cue/Take passes four checks, including 10 seconds of manual authority. Combined WinUI suite passes 1,974 cases; compiled Studio/Graphics/settings checks pass 8/50/33. Evidence is retained under D:/CoreVideo-QA/overnight-20261105/lower-third-final-live.json and manual-take-final.json. This accepts the bounded Hide defect; the broader directing matrix in #1146 remains open.
