# Scenes: the rail, the catalog, removal and restore

Read before touching the scene list (`StudioViewModel._scenes`), scene persistence
(`ProductionOutputPreferences.CustomScenes` / `RemovedCatalogSceneIds` / `SceneOrder` / `SceneHotkeys`), scene order, the New scene
starters, or anything that cues a scene by id (Magic Scene presets, shot layouts, the
outputs drill). The Scene Builder canvas itself is
[`scene-builder-workspace-spec.md`](scene-builder-workspace-spec.md).

## What a scene is, and where they come from

A `Scene` (`Models/ProductionModels.cs`) is an id, a name, a layout wire name and an
automation label; its routes live beside it in `_sceneRoutes[sceneId]` and are built lazily
from `SceneRoutingService.GetStarterRoutes` the first time anyone asks. The rail is seeded on
every launch from `ProductionCatalog.Scenes`, the five **catalog scenes**:

| Id | Name | Layout |
|---|---|---|
| `intro` | Intro | `host-focus` |
| `interview` | Interview | `two-up` |
| `speaker-slides` | Speaker + Slides | `speaker-slides` |
| `panel` | Panel | `smart-grid` |
| `closing` | Closing | `outro` |

Everything else is a **custom scene** (`custom-<8 hex>`): New scene, Duplicate, Save from the
canvas, CoreVideo Tiles. Two hidden `multiview-solo-a/b` scenes back the multiview
double-click one-up; they never appear on the rail (`VisibleScenes`).

## Naming (#1196)

The Sources tab's **+** starter chooser asks for a name before creating a scene.
**Rename** above the Scene Builder list renames the selected Preview scene; a
**Scene menu** (P6: Cue to Preview, Take, Edit scene…, Rename, Duplicate, Move up, Move down, Remove… disabled with the policy reason; `SceneMenuBuilder`) on either the Builder row or Studio scene button
targets that row's stable ID without cueing it.
Edit scene… cues the scene to Preview like a rail click, which pauses Magic Scene Set & Forget. The pause is shown on
the status line, and Back resumes it when it re-cues ([context-menus-and-edit-links.md](context-menus-and-edit-links.md#navigation-and-back), rule 6). Blank and case-insensitive duplicate
names are rejected; surrounding whitespace is trimmed. Cancel changes nothing.

**Program / Preview monitor menu** (P6: Take, Fade to black, Edit current scene…, Graphics on Program ▸ with one submenu per on-air graphic, its chip items relabelled (Hide becomes "Hide <name> from Program"), the source under the pointer, Sources in this scene ▸; `MonitorMenuBuilder`, `MonitorMenuActions`, wired in `StudioMenus.OnMultiviewTileMenu` for `pgm` / `pvw` tiles). Take, Fade to black and on-air Hide / Update are the labelled Program changes; Edit current scene… cues the scene to Preview for the Scene Builder. The pointer is hit-tested through the aspect-fit content rect (letterbox bars and ambiguous points yield no source items) against the monitor scene's layout (`SceneHitTest.RouteAt`); Tiles wall members have no shell geometry and are not individually hit. Snapshot is omitted: no still-capture path exists (backlog: Program snapshot). Shared model, navigation and safety rules: [context-menus-and-edit-links.md](context-menus-and-edit-links.md).

`SceneNamingDialog` uses `StudioViewModel.SceneNaming` and `SceneNamingPolicy`.
Rename updates metadata only, including the saved draft and current Preview draft
names. It must not call `UpdateScene`, commit route edits, refresh Auto policy or
Take. Scene IDs, ordering, saved/unsaved content and Program routes stay unchanged.
Preferences v17 stores `SceneNames` by ID for both catalog and custom scenes, after
custom scene restoration and catalog removal. Restore applies the set together so
two catalog scenes can exchange names without colliding with the initial defaults.

`SceneNamingTests` covers validation and preference compatibility;
`SceneNamingIntegrationProbe` runs the actual compiled dialogs, context menu,
cancel/validation flows, on-air and draft isolation, and fresh-model restoration
inside the isolated operator-settings probe.

## Order and hotkeys (#1610, 2026-12-26)

Owner, during a live show: "Why can't we move scene order around? That seems weird". Scenes now reorder in both lists,
the Studio Scenes rail and the Sources page scene list, catalog (starter) and custom scenes alike:

- **Drag** a row onto another row: the dragged scene takes that row's place and the rows between shift one place
  (`SceneOrderPolicy.MovedTo`; dropping on the last row makes it last). The drag carries the scene id in its own data
  format (`SceneReorderInput.Format`), so a Sources layer drag never reorders scenes and a scene drag never reorders layers.
  A drag never changes the selection, so it never cues Preview. Each row shows the Sources layer list's grip (`⋮`).
- **Alt+Up / Alt+Down** on a focused row (the Sources layer list's keys) and the Scene menu's **Move up / Move down**
  move it one place. At the ends the items are disabled with "Already first" / "Already last". The Sources list takes
  Alt+arrows in `PreviewKeyDown`, before its own arrow handling (which would select, and so cue, the next scene); focus
  returns to the moved row so the key repeats.
- A move changes the rail, `scene.list` and `state.scenes[]` (Remote TD) only. Program, Preview, routes and the core are
  untouched; the status line reads "<name> moved to <n> of <count>". `StudioViewModel.MoveScene` / `MoveSceneTo` refill only
  the visible slots of `_scenes` (the hidden multiview-solo scenes keep theirs) with `ObservableCollection.Move`, whose
  change events push `state.scenes[]` to remote clients.
- The number badge on a Studio rail row is the scene's place in the list (it renumbers after a move), like the Remote TD
  scene buttons. It triggers nothing.

**Hotkeys stay with the scene** (vMix / OBS). The Remote TD scene keys `q w e r t y u i o p` used to be handed out by
position in the remote page. CVP now owns them: `StudioViewModel.SceneHotkeys` gives each rail scene a key
(`SceneOrderPolicy.Hotkeys`): a scene keeps its key through any move, a removed scene frees its key, and a scene without
one (new, duplicated, restored, or past the tenth when a key frees up) takes the first free letter. They are reported as
`key` in `scene.list` and `state.scenes[]` (`""` for a scene with none) and Remote TD uses them (`map.js`; a CVP older than
#1610 sends no keys and still gets positional ones). The CVP desktop has no scene letter keys.

**Persistence** (prefs v21): `SceneOrder` holds the rail ids in order and `SceneHotkeys` maps id to key, both captured on
every save. At launch they are applied last, after custom scenes, catalog removals and names
(`RestoreSceneOrder`): scenes the saved order does not name keep their relative place after the named ones, ids no
longer present are ignored. A show saved before #1610 has neither field: the implicit order (catalog scenes in catalog
order, then custom scenes in save order) stands and the keys are handed out in it, which is exactly what Remote TD
showed before the upgrade, so nothing moves. New scenes and duplicates are added at the end; Restore starter scenes
re-adds a catalog scene after the nearest earlier catalog scene still present. Downgrade drops both fields and the
rail returns to the implicit order.

## Removal (#1070, 2026-10-31)

Owner, during live-show prep: "Not sure why we have scenes that can't be deleted. Intro -
Closing don't have the delete option." Until then only `custom-*` ids were removable.

The rule is now in `Services/SceneCatalogPolicy.RemovalRefusal` and applies to catalog and
custom scenes alike:

- the **on-air** scene (`ActiveSceneId`) cannot be removed ("The on-air scene cannot be removed");
- the **last visible** scene cannot be removed ("The last scene cannot be removed"); hidden
  multiview-solo scenes neither count as survivors nor are protected;
- anything else can go. Removing the Preview scene moves Preview to Program.

`SceneDisplayItem.CanRemove` feeds the trash button on the Studio rail; the command path
(`RemoveSceneCommand`) answers with the same refusal text in `CommandStatus`.

### Persistence

Custom scenes are saved whole (`CustomScenes`, scenes redesign S2). Catalog scenes are
re-seeded at launch, so a removal is persisted **by id**: `RemovedCatalogSceneIds` (prefs
v15) is captured on every save as "catalog ids absent from the rail" and applied in
`ApplyProductionOutputPreferences` **after** the custom scenes are restored, so the
last-scene guard counts them (`SceneCatalogPolicy.RemovalsToApply`). When the construction
default Program/Preview scene (`speaker-slides`) is in the removed set, both are moved to the
first surviving scene through the backing fields before the removal (the O1 vcam pattern: the
setters would schedule core syncs the bridge cannot take during construction). A persisted
set that would empty the rail is applied only as far as one visible scene remains. Absent field
= nothing removed; an older build drops the field and the catalog scenes simply reappear.

### Getting a scene back

- **New scene** (Sources tab, `+`) includes **CoreVideo Tiles · Auto-reflow wall**
  (`dynamic-gallery`, #1199). It uses the shared naming dialog and creates one
  editable Tiles wall on Preview, with core-owned eligible membership and no
  duplicate participant routes. The existing `NewDynamicGalleryCommand` uses the
  same starter/creation path. The wall remains a normal named scene in the list.
- The same menu has a starter for every catalog layout: Solo (`host-focus`),
  Two people (`two-up`), Screen + presenter (`speaker-slides`), **Panel grid** (`smart-grid`,
  Inputs 1 to 6) and **Closing** (`outro`), `StarterSceneFactory`. Each binds stable Show
  Inputs, never the active speaker.
- **Restore starter scenes** (same menu; control API `scene.restoreStarters`) re-adds every
  missing catalog scene at its catalog position with fresh starter routes
  (`SceneCatalogPolicy.MissingCatalogScenes`). Existing scenes, Program and Preview are
  untouched; a restored scene can be deleted again.

### Consumers that name catalog ids

- **Magic Scene / show-type presets** (`ProductionStateHelper.BuildAutomationRecommendation`)
  recommend `intro` / `interview` / `speaker-slides` / `panel`. When the recommended scene is
  not on the rail the recommendation names the **first scene** and says so in its reason
  (`SceneCatalogPolicy.ResolveRecommendedSceneId`), but as a suggestion only: confidence 0,
  action `hold`, no slot bindings, so `MagicSceneCoordinator` stays on its hold path and
  Set & Forget never auto-Takes a scene the operator did not choose with another layout's
  bindings. The native director branch already required the scene to exist.
- **Shot layouts** (`graphics.layout.*`) carry `sceneExists` in their listing and a layout whose
  scene is gone is reported, not cued (#1076).
- **Outputs drill** (`scripts/qa/outputs-drill.ps1`) cues `speaker-slides` (or `intro` with
  `-NoWebcam`) by id. It reads `scene.list` first, invokes `scene.restoreStarters` once when the
  planned scene is missing, re-reads, and refuses to start any output if it is still absent
  (`docs/qa/outputs-drill.md` step 6). The restore does not outlive the run: the drill puts the
  preferences file back byte-for-byte after the app exits. An installed app that predates
  `scene.list` (HTTP 400) skips the check with a note.
- **Graphics scene ties** (`graphics.playlist.ties.set`, `GraphicsSceneTies`). Ties persist by scene id plus name. Every rename path
  refreshes the stored names; a removed scene leaves its ties marked "(scene removed)" (removal itself is refused while a row is
  tied, with the rows named, unless the scene is gone). A multiview double-click solo is a cut like any other and obeys the same
  rules.
- `DirectorBindingHoldPolicy` compares ids only; a missing id simply never matches.

## Control API

| Action | Effect |
|---|---|
| `scene.list` | read: `{scenes:[{id,name,layout,key}], previewSceneId, activeSceneId}` under `data`, in the operator's rail order; `key` is the scene's Remote TD hotkey or `""` (#1610) |
| `scene.restoreStarters` | re-add any removed catalog scene; no-op when all are present |
| `scene.select` | now refuse-closed like the two below: an unknown scene id is a `422` that changes nothing, and the reply carries `previewSceneId` when applied (it used to answer `ok` and only write a status line) |
| `scene.cueWithRoutes`, `scene.route.set` | unchanged; an unknown scene id is a `422` that changes nothing |

### macOS: cues and a Take in progress (#1335, #1341)

The macOS shell has no live-scene draft, so a cue that would write the scene on Program is refused instead of
drafted. These answers are macOS-only; `contracts/control.manifest.json` is the Windows registry export and does
not carry them.

| Action | While | macOS answer |
|---|---|---|
| `scene.cueWithRoutes`, `scene.route.set` | the named scene is on Program | `422` `Scene '<id>' is on Program; a cue never changes Program.` Nothing changes. |
| `media.rundown.preview` | the named scene is on Program | `422` `The clip scene must be off Program before cueing another clip.` (Windows' sentence) |
| `scene.select`, `scene.cueWithRoutes`, `scene.route.set`, `media.rundown.preview` | an ordinary Take is in flight | The call waits for the Take to end (at most 6.5 s, the Take's own request timeout plus a margin), then runs against the buses the Take left. Calls that wait run in the order they arrived, and a `transport.take` or `media.rundown.take` that arrives while one waits runs after it. A "Take, cue next, Take" macro works. |
| the same four | the Take is still running after that wait | `422` `A Take is still running. Send this action again when it has finished.` Nothing changes. |
| the same four, and `media.rundown.take` | a Shot Layout Take is awaiting confirmation | `422` `A Shot Layout Take is awaiting confirmation from the media core, so Preview and scene edits are held. Send transport.take to check that Take, then send this action again.` Nothing changes. |
| the same five | an ordinary Take is unconfirmed (its request timed out and the core has not said which scene is on Program) | `422` `A Take is unconfirmed: the media core has not answered, so Preview and scene edits are held. Send transport.take to check that Take, then send this action again.` Nothing changes. |
| `media.rundown.take` | an ordinary Take is in flight | `422` `A Take is still running. Send this action again when it has finished.` (it used to answer that the clip must be cued on Preview) |
| `transport.take` | the previous Take is unconfirmed or a Shot Layout Take is pending | checks that Take: `ok` when the core took it, else the reason |

A Take the core refused always puts the previous Program back; a cue made while it was in flight is kept on
Preview. A Take whose request timed out is not guessed: the core is asked which scene is on Program. If it took
the scene the Take stands ("Take confirmed late."); if it did not, the previous Program comes back; if it does not
answer, the Take stays unconfirmed and holds Preview and scene edits until it is checked or abandoned.
A source slot can still be assigned during an unconfirmed Take. Sources reports that scene changes are held
until the Take settles.

If the media core restarts while a Take is awaiting an outcome, the shell restores the previous Program and sends
the replacement core the full scene state before it sends another Take. A late reply from the former core cannot
resolve the Take.
Abandon Take asks for confirmation. If the core is silent, the shell restores the previous Program locally.
Program may cut back when the core returns and receives that scene state.

## Tests

`SceneCatalogPolicyTests` (rules, persistence set, restore order, recommendation fallback),
`StarterSceneFactoryTests.CatalogOnlyLayoutsHaveStartersBoundToDistinctInputs`,
`AutomationPolicyTests.RecommendationFallsBackToTheFirstSceneWhenThePresetSceneWasRemoved`,
`ProductionOutputPreferencesStoreTests.Serializer_RoundTripsRemovedCatalogSceneIds`,
`SceneSelectArgsTests`, `SceneOrderTests` (#1610: Move up / Move down and drop at the edges, the saved-order merge, a
v20 show, hotkeys bound to the scene, `scene.list` order and keys, the Scene menu items),
`ControlActionRegistryTests.CoreActions_ArePresent` /
`SceneReadAndRestoreActionsTakeNoArgs` and
`StudioControlSurfaceCoverageTests.Adapter_HandlesEveryRegisteredAction` (new ids), and the
drill lib check in `scripts/qa/outputs-drill.test.ps1`. `StudioViewModel` is not constructible
in tests, so the launch-time removal path (`ApplyPersistedCatalogSceneRemovals`), the
Preview-moves-to-Program rule and the `scene.list` payload are covered through the policy
statics (`SurvivorAfterRemovals`, `RelocateAfterRemovals`, `PreviewAfterRemoval`,
`SceneListJson`), not end to end. Reorder is covered end to end in the app instead: `SceneOrderIntegrationProbe` (the
operator-settings probe) drives the compiled Sources scene list at 1920x1080 and 1360x768 (grips inside the list and the
window, drop targets), the Scene menu's Move up / Move down through UI Automation, a drop through `MoveSceneTo`,
`scene.list` and `state.scenes[]` order and keys, a fresh view model on the same show file, and a v20 show file; and
`StudioWorkspaceLayoutProbe.CheckSceneRailReorderAsync` checks the Studio rail at every qualified size and exercises its
Scene menu at 1360x768. `services/remote-gateway/test/pages/scene-keys.test.js` covers the Remote TD side.
