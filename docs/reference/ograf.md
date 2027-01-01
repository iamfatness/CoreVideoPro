# OGraf graphics (Windows)

EBU OGraf v1 graphics rendered by CVP on Program-clocked CEF targets, above CVP's own graphics.
CVP displays and controls packages that are managed outside it; it never writes a package folder.
Spec: `docs/superpowers/specs/2026-12-24-ograf-cef-design.md`. Plan:
`docs/superpowers/plans/2027-01-01-ograf-lanes-2-4.md`. Mac: not available (`ograf.*` is Windows only).

## Pieces

| Piece | Where |
|---|---|
| Vendored OGraf v1 schemas (ebu/ograf `4e28f1e`, MIT) | `third_party/ograf/` |
| Schema validator (manifests, graphic data) | `native/src/ograf/OgrafSchema.{h,cpp}` |
| Package catalog and revision cache | `native/src/ograf/OgrafCatalog.{h,cpp}` |
| Controller (instances, paired loads, recovery) | `native/src/ograf/OgrafController.{h,cpp}` |
| Core end of each target's control pipe | `native/src/ograf/OgrafCorePipe.{h,cpp}` |
| Target layers in the compositor | `native/src/ograf/OgrafLayers.h` |
| Harness page (runs inside each target) | `native/browser-host/ograf/harness.{html,mjs}` |
| Host harness mode, scheme, pipe client | `native/browser-host/cef/OgrafScheme*`, `OgrafChannel*`, `HostOptions.h` |

## Packages

A source is a folder, on local disk or a network share (`ograf-source-add {path}`). CVP scans it for
`*.ograf.json` and validates each manifest against the pinned v1 schema. A package that fails is listed with
its errors and cannot load: a schema error (`/main required`), `main is outside the package folder` (`..`,
an absolute path or a junction), `duplicate graphic id <id> (also in <folder>)`,
`package exceeds 64 MiB / 2048 files`, or `unsupported schema keyword <k>` in the graphic's data schema.
A load refuses `supportsRealTime: false` and unmet `renderRequirements` (`render requirement not met:
resolution.width`).

A change notification plus a rescan every 10 s finds changes, also on a share that never notifies. A
folder that goes offline is `unreachable` with the OS error; its packages stay listed.

**Revision cache:** a load snapshots the package into `<cache>\<revision>\` (the revision is the first 16
hex of a sha256 over every file), written under a temp name and renamed. Instances keep the revision they
loaded while the folder changes or goes offline. Cache root: `COREVIDEO_OGRAF_CACHE_DIR`, else
`COREVIDEO_APP_DATA_DIR\ograf-cache`, else `%LOCALAPPDATA%\CoreVideoPro\ograf-cache`.

## Targets

4 Program (`program-1`..`program-4`) and 4 Preview (`preview-1`..`preview-4`) targets, one
`corevideo-browser-host.exe` per target, rendering at the Program canvas size on the Program clock (the
lane 1 frame ring). The first source added starts `program-1` and `preview-1`. At most 16 instances per
target. A new target host is refused while free commit is low (`memory low: <n> MB free`).

Layer order, bottom to top: the scene, Tile names and Designer graphics, the OGraf targets in target
order, the trial watermark, Fade to black. The NDI graphics key and the rail key preview carry OGraf.
ISO recordings never do. A target without a picture draws nothing (never a slate over Program).

**Preview / Program parity:** a Preview load also loads the same graphic, data and revision, hidden, on
the Program target with the same number (instance `<id>.pgm`). The Preview shows only when both loads
resolve; otherwise the Preview load answers 503 `Program could not load <graphic>: <reason>`. A Program
instance stays hidden until its first `playAction`.

## Commands

Requests (JSON-RPC), each replying at once with `{type:"ograf-result", ok, statusCode, statusMessage,
instanceId?, pairedInstanceId?, actionSeq?}` (202 = accepted, the outcome follows):

| Request | Fields |
|---|---|
| `ograf-source-add` / `ograf-source-remove` | `path` / `sourceId` |
| `ograf-load` | `target`, `graphicId`, `data?`, `revision?`, `instanceId?` |
| `ograf-play` | `instanceId`, `goto?`, `delta?`, `skipAnimation?` |
| `ograf-stop` | `instanceId`, `skipAnimation?` |
| `ograf-update` | `instanceId`, `data` (partial), `skipAnimation?` |
| `ograf-custom` | `instanceId`, `actionId`, `payload?`, `skipAnimation?` |
| `ograf-dispose` / `ograf-clear` | `instanceId` / `target?` |

The graphic's outcome arrives as the structural event `{type:"ograf-action-result", instanceId, seq,
method, statusCode, statusMessage, currentStep?}` (a wake-up; readers take it from `recentActions`).

**Status codes:** 400 invalid data or params (with the JSON path, `/name expected string`), 404 unknown
graphic, instance, target or custom action, 409 duplicate instance id, 503 target unavailable, memory or
instance cap, 500 renderer lost mid-action, 504 timeout (`load` 10 s, actions 30 s, `dispose` 3 s; the
graphic is removed anyway). A graphic's own codes pass through; a thrown error is 550.

## Snapshot `ograf` node

- `sources[]`: `sourceId`, `path`, `state` (`ok` | `scanning` | `unreachable`), `error`, `packages[]`
  (`graphicId`, `name`, `version`, `revision`, `thumbnails`, `errors[]`, `stepCount`, `customActions`,
  `actionDurations`, `schema`).
- `targets[]`: `targetId`, `kind`, `z`, `health` (`idle` | `starting` | `live` | `failed`), `lastError`,
  `generation`, `framesPainted`, `framesHeld`, `framesLate`, `framesDropped`, `restartCount`.
- `instances[]`: `instanceId`, `pairedInstanceId`, `graphicId`, `revision`, `target`, `state` (`loading`,
  `ready`, `playing`, `stopped`, `recovering`, `error`), `currentStep`, `data`, `lastAction`,
  `recentActions[<=8]`, `recoveries`, `onAirSinceMs`, `error`.

## Recovery

A target host that dies holds its last frame 2 s, then draws nothing, and restarts with the browser
backoff (5, 10, 20, 40, 60 s; gives up after 5: `renderer host gave up after 5 restarts`). Each instance
on it reloads at its last data and revision; one that was playing returns to its step with
`skipAnimation: true` and shows only when that resolves. A failure leaves it in `error` with
`recovery failed: <reason>`. A canvas size change restarts every target the same way. **Limit:** a graphic
with hidden state of its own (a running clock, a count) comes back from its data and step only.

## Host harness mode

`corevideo-browser-host.exe --ograf-harness --control-pipe \\.\pipe\CoreVideoPro.ograf.<pid>.<n>.<g>
--ograf-cache <dir> --profile-key ograf-<target>` plus the frame ring arguments (`--url` is refused). The
page is fixed: `https://ograf.corevideo.invalid/harness.html`, served with `/r/<revision>/<path>` from the
cache only (any other path is 404). Main-frame navigation away from it is blocked. The control pipe
(current user only, local only) carries 4-byte little-endian length + JSON frames, at most 1 MiB. A lost
pipe is exit 10. OGraf targets play media without a user gesture. Self-test:
`scripts/qa/browser-host-selftest.ps1 -Ograf`.
