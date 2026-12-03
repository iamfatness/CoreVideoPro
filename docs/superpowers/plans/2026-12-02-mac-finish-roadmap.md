# Finishing the macOS port: roadmap

Date: 2026-12-02. Base: `origin/main` 9bfc6e0d (Windows v1.2.0). Status: **proposed, awaiting owner review**.

Evidence is from reading code, docs and GitHub state. Nothing was built or run for this document.

## Owner decisions this plan follows (2026-12-02)

1. **Target:** parity includes Windows 1.3.0 (PR #1285, open and unmerged).
2. **Order:** ship the first Mac release (1.0.0) from what exists, then continue parity.

Earlier decisions still in force: Apple Silicon only; signed and notarized `.pkg` only; VST3, Zoom ISO
feed and WebM fallback dropped; Auto director, Set & Forget, OHG and EngineHost out of scope; Graphics
Designer and NDI receive kept; crash upload (#1254) left out of the first release.

## Where it stands

| Area | State |
|---|---|
| Studio, sources, media, grading, scenes, audio console, Tiles, virtual camera, NDI output, GPU streaming | On `main` |
| Release | Never published. Last qualification (2026-11-26) NOT QUALIFIED; 30 fps defect fixed since (#1265); no re-run |
| Release blocker found today | 77 graphics fixtures, 23 Mac reference images; the release ctest fails on any missing one |
| Release blocker found today | `release-macos.sh` takes its version from `package.json` (1.2.0), not Mac 1.0.0 |
| Phase 3/4 plans (done / total) | Audio 5/12, comms+social 15/18, control+leftovers 8/23, outputs+browser 6/18, graphics shell 15/17, Tiles 20/22, Metal 8/10 |
| Graphics Builder, feeds, Tiles S6 plan (28 tasks) | Never started; lives only on branch `mac-phase4-plans` |
| Windows 1.2 / 1.3 graphics on Mac | Core and Metal mostly render it; the Swift shell has almost none of the operator UI |
| Program buffer | Absent on Metal. Design only; 34-69 engineer-days |
| Control actions | About 50 of 110 |
| Comms tab | Hidden behind `COREVIDEO_SHELL_COMMS=1` pending live acceptance |

## Phases

Sizes: S (days), M (about a week), L (weeks), XL (a month or more) of one lane. These come from code
reading and are the least reliable numbers here. Past experience on this port: code arrived much faster
than estimated, scope grew, and live verification was the bottleneck.

### Phase R: ship Mac 1.0.0

Task-level plan: `2026-12-02-mac-release-1.0.0.md`. Nothing else starts shared-code work until it is cut,
except documents and read-only investigation.

### Phase P1: graphics operate (Windows 1.1-1.3 show surfaces)

Starts after #1285 merges. This is the gap an operator sees first.

| Slice | Size | Needs |
|---|---|---|
| Accept 1.3 documents without rejecting them (`webPage`, `caption`, `tileNames` rows); **do first** | S | - |
| 16 show-input slots (Mac has 10) | M | - |
| Palette UI, then colour control and eyedropper | M+M | - |
| Template picker over the 7 style packs | M | - |
| Slots (replace / overlap / wait), then layout conflict refusal | M+S | - |
| Scene ties | L | - |
| New row kinds (caption, then web) | M/L | web needs browser sources (P3) |
| Studio graphics rail, air clocks, row menu, F-key parity, row thumbnails | L | slots, ties, kinds |
| Smart tile names | L | slots, ties, picker |
| `.cvpgraphics` export/import | L | slots, ties, kinds |
| Right-click menus and jump-to-edit | L | rail |
| Legacy lower-third retirement with one-time migration and backup | M | rail |
| Graphics control and Companion actions (the 43 blocked rows) | L | rail, ties |

### Phase P2: graphics authoring

| Slice | Size | Needs |
|---|---|---|
| Metal private preview (G6), which today refuses lower-third drafts | M | - |
| Builder (G8) | XL | G6, picker |
| Designer: lifecycle and inspector, canvas and snapping, motion, content/SVG, live canvas | XL | Builder |
| HTTPS data feeds (G9), then WebSocket (G10) | L + M | own transport; security review |
| Tiles layers in Scene Builder (S6), Tiles names and actions | L + S | - |

### Phase P3: inputs and outputs

Can run beside P1; it touches different files.

| Slice | Size | Needs |
|---|---|---|
| Stream codec and fps controls (outputs plan Task 7) | S | Phase R stream fixes |
| SRT/RTMP ingest (Tasks 10-11) | M | - |
| Browser sources (Tasks 12-16) | L | - |
| NDI receive | M | ingest plumbing; NDI licence read |
| NDI control actions; HLS-over-https certificate check | S + S | owner ruling on HLS |

### Phase P4: audio, control and operations

| Slice | Size | Needs |
|---|---|---|
| Guest lip sync, bus-insert evidence (audio Tasks 6-8) | M | - |
| System audio capture (Tasks 9-12) | L | 2-day spike; macOS 14.2+ |
| Control and leftover Tasks 14-23 | L total | - |
| Engine leaves the meeting and stops raw media on quit (`main-macos.mm`; Windows does) | S | live check |
| Telemetry key delivery (a Finder launch sends nothing today) | S | owner decision |
| Crash upload (#1254) and release debug symbols | M | privacy review |

### Phase P5: Program buffer

`docs/superpowers/specs/2026-11-27-mac-program-buffer-design.md`, 34-69 engineer-days, behind
`COREVIDEO_MAC_PROGRAM_BUFFER=1` until every consumer is ready. Windows has it and `CLAUDE.md` makes it the
frame-delivery acceptance standard, so "parity" is not reached without it. Recommended: its own lane,
starting after Phase R's counters (that work is its slice S0), in parallel with P1.

### Live acceptance (start now, not at the end)

These are code-complete or nearly so and wait only on people or hardware. Batch them into the Phase R
owner session where possible.

| Session | Closes |
|---|---|
| Owner meeting on the release candidate | HD receive (#1226), virtual camera (#1218), webcam multiview tile (#1219), Zoom audio |
| Owner plus 1 co-host, about 45 min | Comms send-threading spike and acceptance; then remove the gate |
| Owner plus 6-9 co-hosts | Tiles live acceptance and range normalization |
| YouTube and Twitch accounts, 60 min | Social acceptance |
| NDI machine, SRT phone, streaming platforms | Output acceptance |

## Open decisions

| # | Decision | Recommendation | Needed by |
|---|---|---|---|
| D1 | Release pass/fail without a Program buffer | See release plan, Task 6 | Phase R |
| D2 | Wait for #1285 before P1, or build against its branch | Wait; it is 586 files and still moving | P1 |
| D3 | Program buffer: build, and when | Yes, parallel lane after Phase R | after Phase R |
| D4 | Does Designer parity mean the 1.3 Designer, not 1.0's | Yes, follows from the 1.3 target | P2 |
| D5 | Cues & automation workspace and legacy overlays in scope? | Out: overlaps retired automation; 1.3 removes the legacy keyer | P2 |
| D6 | NDI licence and attribution | Read before any release enables NDI for operators | **Phase R**: the release script already builds NDI output on |
| D7 | HLS over https certificate check | Refuse https HLS until verified | P3 |

## Definition of finished

Every Windows 1.3.0 operator feature is either on the Mac or listed here as dropped; the Program buffer
passes per-frame acceptance; the live sessions above are closed; and the Mac changelog says so.
