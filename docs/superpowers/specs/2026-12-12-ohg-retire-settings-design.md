# Retire OHG (#1424) and add a Settings button (#1427): design

Date: 2026-12-12. Repo state read: `origin/main` b29e2aad. Plan: `docs/superpowers/plans/2026-12-12-ohg-retire-settings.md`.

## 1. Intent and the why

Two owner rulings from 2026-12-12 drive this phase.

**Retire OHG.** The owner ruled, from the OHG gap analysis: strip OHG now and build clean names next. The owner asked "We keep our mukana question option right?" The answer is yes: the native Mukana question source stays. Other rulings that limit scope: no Next/Previous guest paging, no smart gallery, "Exclude from speaker director" is enough for active-speaker exclusion, and the rundown is the scenes. For the OHG files on the owner's PC the ruling was: "back up, then delete".

Today OHG runs in shadow mode and drives nothing, but it still costs the operator in three ways:
- It turns off the typed or pasted Q&A queue. `UsesQuestionFeed` is true whenever `OhgShow is not null` (`StudioViewModel.GraphicsPlayout.cs:20`).
- It keeps adding back the Q&A and Headline rail rows (`MainWindow.xaml.cs:431-479`, `StudioViewModelOhgFacade.cs:130-146`).
- It starts a Node child process at every launch (`MainWindow.xaml.cs:233-361`).

**Settings button.** The owner said: "we need to have a settings button we have a page but it is buried and only random controls expose that". The settings window (`ProductionSettingsWindow`) can be opened only from:
- the two "More" buttons beside the recording and streaming bitrates (`StudioWorkspace.xaml:855-859`, `964-968`);
- the OHG tab (`StudioViewModel.Ohg.cs:44`).

`OpenProductionSettingsCommand` (`StudioViewModel.cs:4894-4898`) is not bound anywhere. The top-bar tab labelled "Zoom" is a different page, `SettingsPage` (`StudioWorkspace.xaml:150-155`). That page also holds "Health and support" (`SettingsPage.xaml:169-172`), the OHG toggle (`:174-182`) and "Share anonymous health data" (`:187-224`). As a result, settings live in two places, and neither one is labelled "Settings". The controller proposed an always-visible Settings button, and the owner said "go ahead".

## 2. Goals, non-goals, anti-goals

**Goals**
1. Remove the OHG engine and everything that only exists for it. This covers the TypeScript engine, its .NET host, its WinUI tab, view models and settings, its control contract entries, the Companion variables, its CI steps and its packaging payload.
2. Keep working:
   - the native Mukana question source and the Q&A row;
   - the persisted row ids `ohg.question` / `ohg.headline`;
   - the four `ohg.gfx.question/headline.in/out` actions, which must now be **static manifest actions** (today they exist only while the engine runs).
3. `UsesQuestionFeed` becomes "a Mukana source is connected". This brings back the typed Q&A queue for anyone who had OHG configured.
4. On the first launch after the upgrade, move the owner's OHG files into a dated backup folder, once and visibly.
5. Add a Settings button with a gear icon to the Studio top bar. It is always visible, Ctrl+, opens it, and it opens the settings window at the section used last.
6. Move "Health and support" and "Share anonymous health data" into the settings window, so that every setting is in one place. The two Health buttons still take the operator there.

**Non-goals**
- Clean names (#1425), the tally page (#1426), video aux (#1428) and colour bars (#1429) are separate phases.
- Renaming the `ohg.*` row ids or action ids, and adding `graphics.*` aliases for them.
- Removing the generic `IControlActionProvider` / `ControlCatalog` provider seam in `CoreVideoPro.Control`. It loses its last consumer but stays (see §7).
- Mac ⌘, (a follow-up issue, §5.8).
- Removing the dead `DiagnosticsWindow` / `OpenDiagnosticsCommand` (`StudioViewModel.cs:4925-4948`). It is unbound today and unrelated.

**Anti-goals (a failure even if it builds)**
- A saved show or `.cvpgraphics` export loses its Q&A row, its local question queue, or its Headline row.
- A Companion button or OSC message that sends `ohg.gfx.question.in` stops working, or now answers "Unknown action".
- A preferences file that contains `"OhgShowEnabled": true` fails to load or resets other settings.
- The installer ships without a component that a shipped feature needs. One already exists: see the Daktronics finding in §5.6.
- The Settings button pushes a tab (Media, Health) out of view at 1360 px, or the button itself scrolls out of view.
- The app deletes owner files without making a backup, or touches anything outside `CoreVideoAppData.Root`.

## 3. Constraints

- Windows first. The Mac shell has no OHG. Its contract tests and generated manifest change only mechanically.
- Docs change in the same PR as the code (CLAUDE.md rule).
- Every XAML change follows `docs/reference/winui-crash-class-0xc000027b.md`: no x:Bind-driven Selector selection, and every UI callback is guarded.
- Operator-facing text is plain and written from the operator's side.
- Failures are loud. A file that cannot be retired is named in `launch.log` and then ignored. It never blocks the launch.
- QA on this box uses headless probes and an isolated profile only (`COREVIDEO_APP_DATA_DIR`). Never the owner's profile.
- The control contract is authored on Windows: `ControlActionRegistry` → `control.manifest.json` via `COREVIDEO_WRITE_CONTROL_CONTRACT=1`. `control.platforms.json` needs a row per action, and the Swift manifest is regenerated by `npm run contract:generate` (`contracts/README.md:244-275`).

## 4. Approaches considered

### 4.1 Retiring the owner's OHG files
- **A. The app moves them on the first launch after the upgrade (picked, my call).** A small `OhgFileRetirement` step at startup moves each known OHG file under `CoreVideoAppData.Root` into `retired-ohg\<timestamp>\`. A move within one folder tree is a rename. The moved file *is* the backup, and the original location is then empty, which is "back up, then delete". It is idempotent: when there is nothing to move it does nothing and logs nothing. Because it uses `CoreVideoAppData.Root`, an isolated run (outputs drill, probes) only ever touches its own profile.
- B. A one-time manual step after install. It is simple, but it gets forgotten. It also applies only to the owner's box: every beta tester who once saved an OHG config keeps an unexplained `ohg-show-config.json` that nothing reads.
- C. Leave the files. This contradicts the ruling.

A wins because it runs on every install, needs nobody to remember a step, cannot lose data (a move, not a delete), and is visible (one launch.log line naming the folder).

### 4.2 `ohg.gfx.*` after the engine is gone
- **A. Register the four ids as static actions in `ControlActionRegistry` (picked, my call).** The verified fact behind this: they are **not** in `control.manifest.json` today. They arrive from the engine's provider (`ControlCatalog.Rebuild`, `ControlCatalog.cs:142-188`), and `TryBind` refuses an unknown id with "Unknown action" (`ControlCatalog.cs:84-87`). Without this step they would die with the engine. The shell already handles them natively (`StudioControlSurface.cs:181-185` → `GraphicsPlayoutService.FeedAction`, `GraphicsPlayoutService.Feeds.cs:188-194`).
- B. Rename them to `graphics.qa.show` etc. and keep the old ids as aliases. This brings churn for Companion and a migration notice for no operator gain.

### 4.3 What needs Node after the engine goes (release-blocking check)
Every `node.exe` and `.mjs` reference in app code, packaging, installer and CI was searched. Findings:
- **The release package ships `scripts/graphics/daktronics-scoreboard.mjs`** (`package-alpha.ps1:119`). Its documented use is `.\node\node.exe .\daktronics-scoreboard.mjs http://BRIDGE/data varsity basketball` (`docs/reference/sports-scoreboard.md:28`). That uses the bundled Node runtime that OHG staging puts in `node\`. **Removing Node therefore breaks a documented, shipped feature.**
- Nothing else needs Node at runtime:
  - The shell, core, browser host, installer (`scripts/alpha/installer.nsi`) and Mac app do not spawn node.
  - `EngineHostTests` and the Mac `ControlApiTestsPhase2` use node in tests only.
  - The Companion module runs inside Companion.
  - The packaging scripts need node on the *build* machine for `stamp-version.mjs` (`package-native.ps1:19-26`), not in the app.

Options:
- **A. Keep the pinned `node.exe` in the release package for the scoreboard adapter and drop only the show-engine payload (recommended; owner question 1).** This is the smallest risk and leaves the feature unchanged. The installer still shrinks by the engine payload (about 1.2 MB of source, built to `dist/`), not by the roughly 80 MB `node.exe`.
- B. Port the 81-line adapter to PowerShell (Windows PowerShell 5.1 is always present) and drop Node completely. This is a bigger installer win, but it rewrites a feature that has not been rehearsed at a venue (`sports-scoreboard.md:36`) inside an OHG cleanup PR.
- C. Tell operators to install Node themselves. This is a regression for a shipped feature.

### 4.4 Where the Settings button lives
- **A. In the top bar's right-hand group (Grid column 2, next to the Engine and Zoom pills, `StudioWorkspace.xaml:211`), outside the scrolling tab row (picked, my call).** It is always visible at every width, because the tab row (`ScrollViewer`, column 1, `:128-209`) scrolls and column 2 does not.
- B. As the last tab in the scrolling row. It would scroll out of view at 1360 px, which defeats "always visible".
- C. Rename the "Zoom" tab to "Settings". The window and the page would still be separate, and the Zoom tab is about the meeting.

### 4.5 One PR or two
- **Two PRs, one plan (my call).** PR 1 is the Settings button and the Health move (Tasks 1-2). PR 2 is the OHG retirement (Tasks 3-9).
- Reasons:
  - PR 1 is small, operator-visible and low-risk. The owner can try it in the next beta without waiting on the contract and packaging review that PR 2 needs.
  - PR 2 then removes the OHG menu entry, panel and toggle from the already-moved surfaces.
- Each task leaves the build and tests green, so a single PR also works if the controller prefers one.

## 5. The design

### 5.1 What the operator sees: Settings

- **Top bar.** A gear button labelled **Settings** sits at the left end of the right-hand group, before the Engine pill.
  - Below a width threshold that the layout probe sets (start at 1600 px client width), it shows only the gear. The tooltip "Settings (Ctrl+,)" and the automation name "Settings" stay in both forms.
  - Clicking it, or pressing **Ctrl+,** on any tab, opens the settings window:
    - If the window is already open, it is brought forward on its current section.
    - If not, it opens on the section shown last in this session; the first time, that is **Output**.
  - Ctrl+, works even while a text box has focus, because it is not a typing key.
- **Settings window menu.** Output, Streaming, Audio, Recording, Multiviewer, FFmpeg, **Health and support** (new). After PR 2 the "OHG show" entry is gone.
- **Health and support section.** It holds the same `DiagnosticsView` that the Zoom page embeds today (the support bundle export and Extra logs included). Above it sits a "Diagnostics & telemetry" card with **Share anonymous health data**, the consent copy, the config status and **Preview what's sent**, all moved unchanged from `SettingsPage.xaml:184-224`.
  - Layout: header (Auto), telemetry card (Auto), `DiagnosticsView` (star row). `DiagnosticsView` keeps its own scroller (`DiagnosticsView.xaml:55`), so there is no scroller nested inside another.
- **Health buttons.** The top-bar **Health** (`StudioWorkspace.xaml:201`) and the footer **Health** (`:1180`) open the settings window on Health and support (`OnOpenHealth`, `StudioWorkspace.SceneNaming.cs:9-13`). They no longer switch to the Zoom tab.
- **"More" buttons.** These keep opening their own section (recording, streaming).
- **Zoom tab.** It now holds only Zoom connection, Zoom account and Zoom status. The "Optional workspaces" card goes in PR 2.
- **Last-used section.** It is remembered for the session only, in the view model. It is not saved to disk, because a section is a navigation detail, not a preference (§7).

### 5.2 What the operator sees: OHG gone

- There is no **OHG Show** tab, no "Enable OHG Show workspace" toggle and no OHG settings section. No Node process starts.
- **The Q&A row.**
  - *Mukana source connected:* exactly as today. The approval queue offers Approve, Skip and Sync, and **Sync** refreshes the native source (`GraphicsRailData.cs:424-425`).
  - *No Mukana source:* the typed or pasted local queue (Task 8.3 behaviour). This now also applies to an operator who used to have OHG configured.
  - The owner has a native source, so the owner's Q&A card looks the same.
- **Headline row.** A show that already has one keeps it. It is now a plain Title row whose text the operator edits. Nothing feeds it. Show and Hide work as before. The builder note for it changes from "text comes from the Headline feed" to a note that does not claim a feed (`GraphicsBuilder.RoundTrip.cs:29-32`).
- **Rows are not re-added automatically any more.** Deleting the Q&A or Headline row in Manage now sticks. Manage → **＋ Q&A question** adds it back. An `ohg.gfx.*.in` press on a show without the row still adds the missing feed rows first (`EnsureFeedRowsAsync`, unchanged; `StudioControlSurface.cs:1402`).
- **First launch after the upgrade:** launch.log shows one line, for example `ohg: retired 4 old OHG files to C:\Users\…\CoreVideoPro\retired-ohg\2026-12-14-091502`. Nothing appears on screen. The files were inert, and the operator has nothing to do.

### 5.3 Behaviour in every case: file retirement

`OhgFileRetirement.Run(appFolder, now)` runs once per launch at startup, before the control servers start (where `StartShowEngine` is called today, `MainWindow.xaml.cs:165`).

**Files it handles.** Only these names, directly in `appFolder` (= `CoreVideoAppData.Root`):
- `ohg-show-config.json`, `ohg-show-config.json.tmp`, `ohg-show-config.effective.json`, `ohg-show-state.json`, `show-engine.log`.
- Sources for the names:
  - `ShowConfigStore.cs:11-12,116` (the config, the state file and the `.tmp` atomic-write leftover);
  - `MainWindow.xaml.cs:426` (the effective config);
  - `ShowEngineLog.cs:28` (the log).

**Cases.**

| Case | Behaviour |
|---|---|
| None of the files exists | Nothing is created and nothing is logged. This is the steady state. |
| Some exist | It creates `appFolder\retired-ohg\<yyyy-MM-dd-HHmmss>\`. If that name is taken it appends `-2`, `-3` and so on, and never merges into an existing folder. It moves each file there without overwriting, then logs one line with the count and the folder. |
| A move fails (locked, access denied) | The file stays where it is. One launch.log line names it with the reason: "left in place; CoreVideo Pro ignores it". The next launch tries again. Files that moved stay moved. |
| The folder cannot be created | No file moves. One line names the failure. The launch continues. |
| A custom `statePath` in an old config pointed elsewhere | Not handled. The config is not parsed (its types are deleted). The file stays wherever it is, and nothing reads it. |
| Isolated runs (`COREVIDEO_APP_DATA_DIR`) | Only that profile is touched (`CoreVideoAppData.Root`). |

The step never throws. A failure is a result plus a log line.

### 5.4 Data, contract and compatibility changes

**Persisted, unchanged.**
- `GraphicsPlaylistRow.QuestionFeed = "ohg.question"` and `HeadlineFeed = "ohg.headline"` (`GraphicsPlaylist.cs:45`), with the row's `Feed` and `Questions` fields.
- Show files and `.cvpgraphics` exports load and save byte-compatibly.

**Preferences.**
- `ProductionOutputPreferences.OhgShowEnabled` (`ProductionOutputPreferencesStore.cs:84-86`) is deleted.
- System.Text.Json ignores unknown members with these options (`ProductionOutputPreferencesStore.cs:372-375`; there is no `UnmappedMemberHandling`), so an old file loads, and the next save drops the key.
- A test pins this with a v14 JSON that carries `"OhgShowEnabled": true` (the same shape as `scripts/qa/outputs-drill.test.ps1:77`).

**`StudioTab.OhgShow`** (`ProductionModels.cs:213`) is deleted. The tab is never persisted. `ActiveTabKey` is `ToString()` only, and `ParseTab("ohgshow")` falls through to Studio (`StudioTabPlumbing.cs:26-39`) once the case is removed.

**Control contract**

- **Remove:**
  - the action `showEngine.restart` (`ControlActionRegistry.cs:405-407`, manifest `:2229-2233`, platforms `:158`, fixtures `:515-532` and `:1760-1776`);
  - the state fields `ohg/health/engine` and `ohg/shadow/lastCommand` (`ControlManifest.cs:45`, `OscFeedback.cs:75-80,110`, platforms `:188-189`, fixtures `:2027-2033`);
  - the `ControlState` members `Ohg`, `OhgFields`, `OhgEngineHealth` and `OhgShadowLastCommand` (`ControlState.cs:161-172`).
- **Add** static actions, all with no parameters:

  | Id | Title |
  |---|---|
  | `ohg.gfx.question.in` | "Show Q&A question" |
  | `ohg.gfx.question.out` | "Hide Q&A question" |
  | `ohg.gfx.headline.in` | "Show headline" |
  | `ohg.gfx.headline.out` | "Hide headline" |

  - Descriptions say what the row does: for example, "Show the Q&A question row on Program. It never approves a question; an empty row is refused."
  - Mac rows are `blocked` on `GFX`, like every graphics action (`control.platforms.json:111-127`).
  - The ids join `StudioControlSurface.SupportedActionIds`.
- **Mac N/A example.** The mac fixtures and Swift tests used `showEngine.restart` as their "not available on macOS" example. They switch to `view.setMode` (reason "the Mac console has no view modes (owner decision 5)", platforms `:62`).
- **OSC exposure** of `ohg.gfx.*` changes from loopback-only to LAN, like every static action. The loopback-only setting came from the engine provider (`MainWindow.xaml.cs:282-284`), and `COREVIDEO_OSC_OHG_LAN` goes away. The refusal text in `OscControlRouter.cs:36` stops naming that variable.
- **Unchanged:** the route id text `ohg-host` in the `scene.cueWithRoutes` parameter description (`ControlActionRegistry.cs:107,114`). It is only an example string, and changing it ripples into three generated files for no gain (§7).

**Companion.**
- Delete `ohgFields.ts` and its test.
- In `main.ts:19-117,245-276`, delete the `ohg/` variables, the two shell scalars (`ohg_health_engine`, `ohg_shadow_lastCommand`) and the OHG tally feedbacks.
- The four `ohg.gfx.*` actions now appear through the normal manifest-driven action list.
- The owner's Companion uses no `ohg.*` actions (checked read-only, 2026-12-12).

**Mukana link migration.** `ApplyStandaloneQuestionConfig` (`MainWindow.xaml.cs:221-231`) is **dropped**, together with `MukanaQuestionSource.ApplyLegacy` (`MukanaQuestionSource.cs:130-133`) and its test (`MukanaQuestionSourceTests.cs:75`). Reasons:
- it only ever ran when an OHG config existed and no native preference file existed;
- the owner has a native source;
- the old link is preserved in the backed-up `ohg-show-config.json` if anyone needs it.

### 5.5 Code removed (verified against the code)

The gap analysis's §4 list was checked file by file. Corrections and additions:

- **Also in `CoreVideoPro.Control`.** `OhgStateFieldsTests.cs`, the `ControlState` members, `OscFeedback` lines and `ControlManifest.StateFields` entries named above. The gap analysis listed only the manifest json.
- **`MainWindow.xaml.cs` OHG span.** It is wider than "213-~560". It covers:
  - fields `:32-44`;
  - startup `:158-165`;
  - `ApplyStandaloneQuestionConfig` / `StartShowEngine` / `FindNodeOnPath` `:213-421`;
  - feed-row attach `:426-493`;
  - `ApplyShowConfigAsync` `:495-~604`;
  - `StopShowEngineAsync` and the bridge half `:608-~670`, and its call at `:686`.
- **`StudioControlSurface.cs`:**
  - `using CoreVideoPro.ShowEngine` `:3`;
  - the action-set entry `:104-108`;
  - bridge and adapter fields and constructor parameters `:114-157`;
  - `IsBridgeAction` `:161-176,188-199`;
  - `WithOhg` / `StoppedHealth` `:1321-1360`;
  - restart `:1362-1386`;
  - the engine forward inside `RunFeedActionAsync` `:1412-1416`;
  - `NoteAdapterRefusal` in `ReportFeedRefusal` `:1432`;
  - bridge handlers, host-command queue and `ReplaceOhgAdapter` `:1437-1512`;
  - unsubscribe `:1718-1723`;
  - `ohgEnabled:` at `:676`.

  **`RunFeedActionAsync` and the `FeedAction` routing stay.**
- **Also:**
  - `GraphicsPlayoutActions.cs:125` (`ohgEnabled:`);
  - `GraphicsWorkspaceLibrary.DefaultPlaylistFor`'s `ohgEnabled` parameter (`GraphicsWorkspaceLibrary.Playlist.cs:13-18`), which loses its only true caller;
  - `GraphicsRailData.cs:159,426-427`;
  - `GraphicsDesignerControl.cs:355` (`nameof(OhgShow)` listeners and the OHG Sync branch);
  - the acceptance probes' `OhgShow` guards and the `ShowConfigStore` check (`GraphicsAcceptanceProbe.Mukana.cs:12,23`, `.QaLocal.cs:17`, `.QaManage.cs:16`);
  - the layout probe's fake OHG view model (`StudioWorkspaceLayoutProbe.Questions.cs:4,18-40`, `StudioWorkspaceLayoutProbe.cs:401-448`), replaced by a probe-only question-feed switch (§5.7);
  - `SceneWorkspaceIntegrationProbe.cs:289-296` and `OperatorSettingsProbe.cs:73-74` (OHG toggle checks).
- **Stay:**
  - `ObservableCollectionSync` (Comms uses it, `CommsViewModel.cs`);
  - `GraphicsWorkspaceLibrary.OhgFeedRows` and the other MediaCore feed code. The name is kept because `AddQuestionRowAsync` and the probes use it (§7).
- **`SequentialAsyncQueue`** (`StudioControlSurface.cs:1469`, its only user) goes with `SequentialAsyncQueueTests`.
- **The .NET solution.** `CoreVideoPro.WinUI.sln:18,20` lists both ShowEngine projects. The `.slnx` does not. Windows CI does not run `CoreVideoPro.ShowEngine.Tests` (searched `ci.yml`).
- **Root `package.json`:**
  - the `workspaces` entry `:6-8`;
  - the `show-engine` scripts `:16-20`;
  - the `test:gate` fragments `:15`;
  - `test:show-engine-drill-judge` `:52`;
  - the `validate-show-engine-judge.test.mjs` entry inside `test:scripts` `:49`.
  - `package-lock.json` is regenerated.
- **`vitest.config.ts:4`** has a comment.
- **CI:**
  - `ci.yml` job `show-engine` `:232-277`;
  - `ci.yml:468` `npm run build:show-engine` in `native-shell-windows`;
  - `beta-candidate.yml:74`.
- **Native.** Only comments mention OHG or ShowEngine (`RouteSourcePolicy.h:62`, `GraphicsInstancesSceneTies.cpp:11`, `OutputDestinationSupervisor*.h/.cpp`). They are historical and stay; no native code changes.

### 5.6 Packaging (Node decision per §4.3 A; see §8 Q1)

**`scripts/sync-node-runtime-to-app.ps1`** becomes node-only:
- it stages the pinned `node.exe` to `<app>\node\node.exe` and writes the runtime manifest;
- it has no show-engine checks or copy;
- it drops the `>= 24` check, which existed for the engine (`:74-77`). It still requires the pinned hash in package-alpha.

**`package-alpha.ps1`.** Release packaging keeps staging node, and it is the only caller:
- the manifest file becomes `corevideo-node-runtime.json` with `entry='daktronics-scoreboard.mjs'` (was `corevideo-show-engine-runtime.json`, `:45-49`);
- the `show-engine/dist` payload rule `:160-163` is deleted;
- the publish-contamination check keeps `node` and `show-engine` as forbidden publish folders (`:31`).

**`package-native.ps1:169-170` and `package-native-msix.ps1:164-167,352`** stop staging node. They never ship the scoreboard adapter, so Node there served only the engine.

**`scripts/alpha/Test-AlphaPackage.ps1:26-29,48-62`:**
- `show-engine/*` is no longer required. The archive must contain **no** `show-engine/` entry; any such entry throws "Retired show-engine payload".
- These remain required: `node/node.exe`, `notices/node-v24.13.0-LICENSE.txt`, `corevideo-node-runtime.json` (entry `daktronics-scoreboard.mjs`) and `daktronics-scoreboard.mjs`.

**`Test-AlphaNodePackaging.ps1`.** Its synthetic cases are updated in the same way.

**`alpha-preflight.ps1:124`.** The "TypeScript typecheck" step is removed.

**Unchanged:** `beta-package-qualification.yml:75-79` (node is still in the package) and the installer (`installer.nsi` has no Node or show-engine entries).

**Upgrade.** A new version installs into its own folder. The previous version's `node\` and `show-engine\` go with the residual sweep, which removes payload it can prove by hash (`docs/reference/installer.md:7-19`). Nothing stale is left in the new install.

**Packaging verification (release-blocking; Task 8):**
- build a Release publish;
- run `package-alpha.ps1` to a throwaway `beta-2026-12-xx-verify` id under `artifacts/releases/`;
- run `Test-AlphaPackage.ps1` and `Test-AlphaNodePackaging.ps1` on the result;
- run the packaged `CoreVideoPro.WinUI.exe --verify-runtime <report>` with an isolated `COREVIDEO_APP_DATA_DIR`;
- run the packaged `node\node.exe daktronics-scoreboard.mjs` against a local stub bridge that returns one sample, with a fake `/invoke` listener, and confirm it posts `graphics.scoreboard.set`.

The tag-on-main gate and the release itself are out of scope.

### 5.7 Testability seams added

- **`StudioViewModel.ProbeUsesQuestionFeed`** (`internal bool?`). When set, `UsesQuestionFeed` returns it. The setter raises `GraphicsPlayoutStatus` changed, which is what the rail and the Designer already refresh on.
  - The layout probe uses it in place of the fake OHG view model, so the approval-queue check (`qa-row-expander-lists-the-approved-queue-and-approve-does-not-show`) still runs without a network source.
- **`ProductionSettingsSections`** (a pure static class, like `StudioTabPlumbing`). It normalizes section keys and holds the menu list, so the section memory is unit-testable without a XAML runtime.

### 5.8 Mac

The Mac shell already has a Settings tab in its top navigation: `StudioTab.settings`, the last item, `AppModel.swift:22,37`. Its `SettingsPane.swift` holds the Zoom account, output destinations, folders and diagnostics. Its footer "More" buttons go to that tab (`StudioFooter.swift:520,552`). It has no ⌘, binding: `ConsoleCommands` (`MenuBarCommands.swift`) installs none, and `ShellApp.swift:129-133` replaces only `.newItem`.

This phase changes on the Mac only:
- the regenerated `ControlManifest.generated.swift`;
- the N/A example in `ControlApiTests.swift:146-154` and `ControlOscServerTests.swift:74-77` (`view.setMode`), plus its count (`:146`);
- the comment `ControlOscRouter.swift:71`.

The plan opens a follow-up issue: "Mac: ⌘, opens Settings" (`CommandGroup(replacing: .appSettings)` → `selectedTab = .settings`). It is small, but it needs the Mac CI loop.

### 5.9 Failure behaviour summary

| Failure | Behaviour |
|---|---|
| Retirement move fails | launch.log line naming the file; the launch continues; the file is ignored. |
| `ohg.gfx.*` on a show without a lower-third template | The existing refusal "The Q&A and Headline rows need a lower-third template. Start the engine, then try again." (`GraphicsPlayoutService.Feeds.cs:128`). It is reported on the command status line (`ReportFeedRefusal`). |
| The settings window is open and the operator presses Settings or Ctrl+, | It is brought forward, never opened twice (the existing singleton, `StudioViewModel.cs:4903-4908`). |

### 5.10 Docs to update (in the same PRs)

**PR 1:**
- `docs/reference/studio-layout-fit.md`: a new "Settings button" section with the fit rule and probe check names.
- `CHANGELOG.md`.

**PR 2:**
- `CLAUDE.md`: remove "plus an optional fourth, the OHG show engine host" and the reference-table row.
- `docs/reference/gotchas.md`: move the two native rules from `ohg-show-engine-host.md:139-151`, generalised beside the #480 note at `:328-330`:
  - "an empty route renders BLANK (#480)", with the `LayerSourceSelectionPolicy` operator-gesture rule;
  - "a route to an unassigned slot must clear `ParticipantId`".
- `docs/reference/graphics-playout.md`:
  - line `:26` and the DATA paragraph `:1748`;
  - the "Q&A and Headline rows" section `:2404-2447`, rewritten for "Mukana connected / not". It keeps the explicit-action rule "Show / Hide only on an explicit action" (`:2437-2445`), without the engine forward, the OHG tab and the re-add text;
  - **Sync** now refreshes the Mukana source (no `ohg.mukana.sync`);
  - the CLAUDE.md row for graphics-playout reads "Q&A without OHG … OHG on unchanged". It is reworded.
- Delete `docs/reference/ohg-show-engine-host.md`, after the moves above.
- `docs/reference/show-input-capacity.md:62` and `docs/reference/context-menus-and-edit-links.md:70`: drop the OHG mentions.
- `docs/alpha-third-party-inventory.md:99-106`: "Bundled Node runtime", for the scoreboard adapter.
- `docs/reference/sports-scoreboard.md`: unchanged.
- `README.md:162,169`.
- `contracts/README.md`: one line noting `ohg.gfx.*` are static since #1424.
- `docs/qa/outputs-drill.md:31-32`, plus the comments in `scripts/qa/outputs-drill.ps1:38` and `outputs-drill-lib.ps1:751`: drop "OHG config" and `show-engine.log`.
- `docs/architecture-ownership.md:48,54,63`: the TypeScript show-engine rows are removed.
- `docs/mac-parity-plan.md:50-67`: one line that OHG was retired on Windows too (#1424).
- `CHANGELOG.md`.
- Move `docs/superpowers/plans/2026-09-07-show-engine-winui-workspace*.md` and `docs/superpowers/specs/2026-08-04-ohg-isadora-actor-reference.md` to `docs/archive/`.
- `docs/BACKLOG.md`: close the #1424 and #1427 rows and the OHG-dependent rows (`:47` "dispose the probe OHG view model", `:700` #1088).

## 6. Left to the builder

- The exact gear glyph (Segoe Fluent `&#xE713;` suggested) and the label-hide threshold. The threshold is whatever passes the probe at the four sizes; start at 1600 px.
- Whether the Health panel's telemetry preview (MaxHeight 320) sits in an Expander, as long as the window at its default 1180×780 shows the Health menu, the telemetry switch and the support export without scrolling the outer panel.
- The order of the deletions inside Task 6. The build must be green at the task's end.
- The wording of the new action descriptions and the Headline builder note, within the plain-language rule.

## 7. Calls I made

1. The app retires the OHG files itself on first launch (a move into `retired-ohg\<timestamp>\`), not a manual step.
2. Retirement covers only the five default file names in the app folder. A custom `statePath` elsewhere is left alone.
3. `ApplyStandaloneQuestionConfig` and `MukanaQuestionSource.ApplyLegacy` are dropped, with no one-time Mukana link migration.
4. The `ohg.gfx.*` ids become static registry actions under their current names, with no `graphics.*` aliases. Their OSC exposure becomes LAN like other actions.
5. Mac rows for `ohg.gfx.*` are `blocked` on GFX. The Mac N/A example switches to `view.setMode`.
6. The `ohg-host` example text in the `scene.cueWithRoutes` parameter description stays.
7. The `IControlActionProvider` / `ControlCatalog` provider seam stays, unused. Removing it rewrites the router and server constructors for no operator gain; a follow-up can remove it.
8. MediaCore identifiers that say "Ohg" (`OhgFeedRows`) and the persisted ids stay. Comments are corrected. `DefaultPlaylistFor` loses its `ohgEnabled` parameter.
9. The Headline row is kept as a plain, operator-edited Title row. Nothing feeds it.
10. Deleting the Q&A or Headline row now sticks. `ohg.gfx.*.in` still adds missing feed rows (`EnsureFeedRowsAsync`).
11. The Settings button goes in the right-hand top-bar group (always visible). It is icon-only below a probe-set width.
12. Ctrl+, works on every tab and with a text box focused.
13. The last-used settings section is remembered for the session, not saved to disk.
14. Health and the telemetry switch move into a new "Health and support" section of the settings window. The Zoom tab keeps the meeting controls only.
15. Two PRs (Settings first, then the retirement), one plan.
16. Mac ⌘, becomes a follow-up issue, not part of this phase.
17. The dead `DiagnosticsWindow` / `OpenDiagnosticsCommand` are not touched.

## 8. Questions only the owner can answer

1. **The Daktronics scoreboard adapter needs the bundled Node runtime** (`.\node\node.exe .\daktronics-scoreboard.mjs …`, `docs/reference/sports-scoreboard.md:28`). Removing Node with OHG would break it. Should we:
   - (a) keep shipping Node only for that adapter, or
   - (b) rewrite the adapter in PowerShell and drop Node completely, as a separate follow-up?

   **Recommended: (a) now, (b) as a follow-up issue.** The plan is written for (a). If you pick "drop Node now", Task 8 becomes "delete the Node staging and the adapter's Node instructions", and the adapter needs its rewrite first.

## 9. Owner answers and approval (2026-12-12)

The owner approved this design and its plan on 2026-12-12 through the phase review page. Answers to §8:

1. Daktronics scoreboard: **keep shipping Node for the adapter now; rewrite the adapter later as its own issue** (option a, as planned).
