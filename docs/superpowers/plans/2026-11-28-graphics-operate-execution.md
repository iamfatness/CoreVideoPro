# Graphics operate programme: execution and coordination

Spec: `docs/superpowers/specs/2026-11-28-graphics-operate-design.md`. P1 plan: `2026-11-28-graphics-operate-p1-studio-rail.md`.
P2–P6 plans are written by a planner agent before their lane starts (rows marked **plan**).

## How we hit GitHub once (owner, 2026-11-28)

The owner doesn't want to wait for 40 minutes of CI on every pass.

- **One integration branch, `feat/graphics-operate`**, in worktree `C:\Users\walla\cvp-gfx-operate`, branched from origin/main.
- **Each slice** is built in its own worktree branched from the integration branch, by the model assigned below.
- **A slice merges locally** (`git merge --no-ff`) into the integration branch only after:
  - its local gate passes, and
  - a reviewer agent signs off.
- **Pushing for backup.** `git push origin feat/graphics-operate` is allowed at any time. CI runs only on PRs to main, so a push starts nothing.
- **One PR to main at the end**, "Graphics operate 1.3", carrying all six projects. CI runs once there, and failures are fixed on the branch.
- **Rebase cadence.** The integration branch merges origin/main locally at the start of each phase, to avoid a giant conflict at the end.

**Risk accepted by the owner:** Mac and Linux-compiler problems only surface in that final CI run. Mitigations:
- the Linux GCC compile check in the local gate below, when WSL has the toolchain;
- every native change keeps Metal and Mac code compiling by construction (shared code, no Windows-only types in shared headers).

The reviewer checks both.

## Local gate (replaces CI per slice)

Run the rows a slice touches. A slice's reviewer confirms the gate output is attached.

| Area touched | Command | Pass means |
|---|---|---|
| any C# | `dotnet test` on MediaCore.Tests, Control.Tests, WinUI.Tests (WinUI flags in the P1 plan) | 0 failed |
| WinUI UI | `scripts/test-studio-layout.ps1` (layout and graphics probes) | every check PASS, screenshots saved |
| native | `npm run build:native-dev`, then `native/build-dev/corevideo-native-tests.exe` | 0 failed; the core exe is under 5 MB (Release) |
| native shared code | WSL `cmake` + GCC compile of the native lib (skip with a note if there is no toolchain) | compiles |
| graphics raster | regenerate the Windows reference (`COREVIDEO_WRITE_GRAPHICS_REFERENCE`) | zero diff except new fixtures |
| contracts | `npm run contract:check` | clean (EOL-only diffs reverted) |
| Companion | `npm test && npm run lint && npm run build` in `companion-module-corevideopro` | pass |
| show engine | `npm test -w show-engine` | pass |
| scripts and contracts | `npm run test:scripts` (runs `contracts/control-manifest.test.mjs`, which pins the catalog action count; CI runs it) | 0 failed; a new control action means updating that count |

**Two workers never share a worktree.** The native build directory is per worktree, so the build
lock isn't contended. At most two native builds run at once, because a build is memory-heavy
(a 2026-11-28 cut was killed for low memory).

## Model assignment

These are judgement calls, by risk and how well each slice is specified:
- **opus** for cross-process work, on-air paths, core and compositor changes, and anything
  whose mistakes show up mid-show.
- **sonnet** for well-specified shell, UI and protocol slices.
- **haiku** for mechanical slices with exact instructions.
- **Reviewers are always opus.** Planners for P2–P6 are opus.

| # | Slice | Model | Depends on | Lane |
|---|---|---|---|---|
| **P1 Studio rail** | | | | |
| 1.1 | Rail state persisted (plan Task 1) | haiku | — | A |
| 1.2 | Vocabulary and colours (Task 2) | haiku | — | A (parallel with 1.1) |
| 1.3 | Air clock (Task 3) | sonnet | — | A (parallel) |
| 1.4 | GraphicsRailControl in Studio (Task 4) | opus | 1.1, 1.2, 1.3 | A |
| 1.5 | Design/Manage, per-row busy, confirm, refusals (Task 5) | sonnet | 1.4 | A |
| 1.6 | Per-row Update on air (Task 6) | opus | 1.4 | B |
| 1.7 | Hotkeys (Task 7) | sonnet | 1.5, 1.8 | B |
| 1.8 | Control actions and contracts (Task 8) | sonnet | 1.6 | B |
| 1.9 | Companion presets (Task 9) | sonnet | 1.8 | C (parallel with 1.10–1.12) |
| 1.10 | Retire legacy lower third and drawer (Task 10) | opus | 1.5 | B |
| 1.11 | Web page and Caption rows (Task 11) | sonnet | 1.10 | B |
| 1.12 | Q&A and Headline rows, show engine (Task 12) | opus | 1.10 | B |
| 1.13 | Graphics context menus (Task 13) | sonnet | 1.6 | C |
| 1.14 | P1 docs and evidence (Task 14) | haiku | all of P1 | A |
| **P2 Slots** | **plan** (opus) after 1.4 | | | |
| 2.1 | Core: `slot`/`stack` on instance commands, occupancy, suspended state, replace timing | opus | P1 merged | D |
| 2.2 | Shell: slot defaults by family, Manage slot column, "will replace" hint | sonnet | 2.1 | D |
| 2.3 | Multi-guest layouts → Tile names migration (with P4 row stub) | sonnet | 2.1 | D |
| 2.4 | Core thumbnail render request plus rail thumbnails (moved from P1) | opus | 2.1 | D |
| **P3 Scene ties** | **plan** (opus) after 2.1 | | | |
| 3.1 | Core: `sceneIds` set, `exceptSceneIds`, exit and entrance on every Program scene change, hidden-until-next-entry | opus | 2.1 | D |
| 3.2 | Shell: tie UI in Manage, scene badges, Preview shows tied graphics | sonnet | 3.1 | D |
| 3.3 | Shot layout reconciliation and migration offer | sonnet | 3.1 | D |
| **P4 Smart tile names** | **plan** (opus) after 3.1 | | | |
| 4.1 | Core: raise the 8-instance cap (`instances_.size() >= 8`, found by the P2 planner) to fit 16 tile plates plus other graphics, budget-checked. Compositor: per-frame instance→tile binding (generalise `followTilesNameLine`), multi-up eligibility, size thresholds | opus | 3.1 | D |
| 4.2 | Tile-name and compact templates in all seven packs, plus parity fixtures (Windows reference; Mac goldens are owner-Mac work after merge) | sonnet | 4.1 | D |
| 4.3 | Tile names row: name source (Sources → Zoom), junk-name flags, Fix name, Update rule, armed on one-up | sonnet | 4.1 | D |
| 4.4 | Migrate "Name each tile"; OHG `setNameplates` → tile names | sonnet | 4.3 | D |
| **P5 Export/import** | **plan** (opus) after 3.2 (schema settled) | | | |
| 5.1 | `.cvpgraphics` writer and reader, manifest hashes, font licence rules | sonnet | 3.2 | E |
| 5.2 | Import review screen, backup, scene mapping, `graphics.show.export/import` | sonnet | 5.1 | E |
| **P6 Right-click everywhere** | **plan** (opus) after P1 merged | | | |
| 6.1 | Deep-link navigation service (`edit://…`) with Back, plus control actions | opus | P1 | F (parallel with D/E) |
| 6.2 | Menus: sources, multiview tiles, scene rail | sonnet | 6.1 | F |
| 6.3 | Menus: Program/Preview monitors, audio strips, shot layouts | sonnet | 6.1 | F |
| **Finish** | | | | |
| F.1 | Merge origin/main, full local gate on the integration tip, CHANGELOG and version bump | sonnet | all | — |
| F.2 | Final whole-branch review | opus | F.1 | — |
| F.3 | Open the one PR, fix CI, owner acceptance on an installed build, release | (me) | F.2 | — |

## Lanes and order

- **A → B** (P1 core path) runs mostly in sequence. **C** (Companion and menus) runs in parallel once 1.6 and 1.8 land.
- **D** (P2 → P3 → P4) is sequential, because each one extends the core's instance model.
- **E** (P5) starts when the P3 schema settles. **F** (P6) starts when P1 merges. Both run in parallel with D.
- The P2–P6 plans are written by planner agents while the lanes before them build, so no lane waits on a plan.

## Rules every worker gets

- Read `CLAUDE.md`, the spec, the slice's plan task, and the gotchas for its area.
- Build native only with `npm run build:native-dev` (Release config); never hand-run cmake.
- No loosened tolerance. No input injection. Never touch the owner's running CoreVideo.
- Never bare `git stash`.
- Commits end with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Do not push or open PRs; the coordinator merges.
- Report: the local gate output, what changed, and what is unverified.
