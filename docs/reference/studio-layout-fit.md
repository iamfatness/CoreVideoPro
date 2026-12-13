# Studio footer fit

The footer has three existing groups: automation/graphics, the fixed transport
group, and output/audio telemetry. Its former Auto-plus-Star grid centered a
fixed 718-pixel transport group in whatever width remained after automation.
That group could neither shrink nor reflow. At a 1360-pixel client width the
compiled view clipped Virtual camera/options and Details and overlapped Take
with the graphics controls. An idle 1904-pixel client fit. Display resolution
alone therefore did not establish whether a window's available content fit.
`App.BringMainWindowToForeground` explicitly opens a 1440x900 window, even on a
1920x1080 display. Its client width is below the former footer's combined
minimum; it cannot be qualified by checking only a maximized 1080p canvas.

`StudioFooterLayoutPanel` measures the existing groups and puts transport on a
separate row when their combined width does not fit. Wider views retain the
side-by-side arrangement. It does not recreate controls or change commands,
outputs, sources, scene layout, video resolution or display settings.

Automation controls and telemetry cells have bounded footprints. Status changes
and long assigned-look names must not move live transport controls; full health
text remains on tooltips and Details. Primary actions must not require horizontal
scrolling at the tested client sizes.

`--verify-studio-layout <report.json>` creates a separate offscreen compiled
Studio using in-memory production preferences and an isolated Graphics document.
It checks containment, overlap, long labels/statuses and fixed-window control
stability at 1904x1000, 1600x900, a conservative default-startup client budget of
1424x860, and 1360x768 with raster-scale evidence. It also
checks Graphics inside the complete shell, private-authoring footer visibility,
and restoration on return to Studio. These are geometry/UI checks, not native
video-presentation or output-performance acceptance. `ftb-refusal-bar` (graphics
1.3.0 final review row 26): with no core, a Fade to black press through
`SetProgramBlackoutAsync` is refused "media core is offline"; the
`ProgramBlackoutRefusalBar` error bar must open with that text inside Studio, is
captured as `studio-ftb-refused.png`, and closing it dismisses the refusal.
`take-button-taking-label-fits` (lossless cold cut): with `ColdTake.IsTakeWarming`
set for the check only, the fixed 84 px Take button must show "Taking…" whole
(natural width within its 58 px content box, the label not squeezed); captured as
`studio-footer-take-warming.png` and `studio-take-button-warming.png`. First run
2026-12-12: needs 50.0 px, gets 49.2 px (a standalone measure differs from the
presenter's text by under 1 px), not clipped.

`transition-button-smart-move-fits` (#1421): with Smart move at 1000 ms the Choose Take transition button (172 px, widened from 128) shows "Smart move" and "· 1000 ms" whole, inside the button and the footer; captured as `studio-transition-button-smart-move.png`.

`scripts/test-studio-layout.ps1` runs the Studio and Graphics probes against the
prepared build, rejects old/missing/failed reports, and is part of the Windows
CI job. Qualification requires 100% raster scaling and never changes the host's
display settings. The normal Windows results artifact retains reports and PNGs.

## Opaque review images (#1135)

`ReviewImageWriter` captures the compiled XAML subtree, then composites its
premultiplied BGRA pixels over the configured opaque `StudioBackgroundBrush`
before PNG encoding. A subtree can omit the shell behind transparent areas.
The former PNG preserved nearly transparent white Fluent fills and text edges;
a viewer without the Studio backdrop could show white control plates and
jagged text. An opaque capture carries its own backdrop and preserves already
opaque pixels. This changes QA artifacts, not the live control styles.

The existing 750 ms animation-settling delay remains separate from that alpha
boundary. A longer delay is not evidence that an image is readable. The codec
regression decodes the written PNG and checks translucent fills, text edges,
transparent holes and opaque panels against the declared backdrop.
[RenderTargetBitmap pixels](https://learn.microsoft.com/en-us/windows/windows-app-sdk/api/winrt/microsoft.ui.xaml.media.imaging.rendertargetbitmap.getpixelsasync)
· [Encoder pixel/alpha contract](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.imaging.bitmapencoder.setpixeldata)

The Graphics probe retains the initial builder state, then a populated private
fixture at 1360×768 and 1600×900. It captures the inspector at both ends, checks
that its final timing inputs scroll fully into view, and checks the fixed Save
action against the whole captured page rather than only its own container.
A partial field at the edge of a scroll viewport is distinct from a clipped
fixed action. Geometry, PNG opacity and human visual inspection are separate
evidence. Read the fresh screenshots before claiming visual qualification.

RenderTargetBitmap does not qualify SwapChainPanel video, protected content or
native Program delivery. The native pixel/output probes own those paths. A
readable UI PNG is not evidence of a live preview frame or installed behavior.

## Studio graphics rail (P1)

The rail (`GraphicsRailControl`, column 3) defaults to 380 px, 60 px wider than
the compact panel it replaced. Geometry: width 300..560 (`GraphicsRailLayout.ClampWidth`,
resized by its left edge, saved on release), collapsed 44 px (expand chevron, AIR label, a red dot per
on-air graphic and a green ring per cued one, which keeps the tally visible), expanded by default on a
fresh profile. The rail scrolls vertically only; no action may sit outside it at 1280x720 or 3840x2160. At 1360 px and below the multiviewer header's
labelled buttons no longer fit and the Graphics rail toggle was clipped. When
the labelled row does not fit, `StudioWorkspace.OnDirectorHeaderSizeChanged`
drops the button text and keeps icon, tooltip and automation name.

`--verify-studio-layout` checks the rail with a seeded playlist, a shot layout
and a fabricated native graphics state (no core): `rail-visible-on-cold-launch`
(380 px on a fresh profile), `rail-section-order`, the ON AIR chips,
`rail-layout-card-click-selects-without-cue`, `rail-fits-at-1280x720-and-3840x2160`
(rail actions inside the rail, no horizontal scroll, multiviewer header buttons
inside their bar, also at every footer size), `rail-removed-row-keeps-on-air-chip-with-hide`,
`rail-collapse-keeps-tally` (44 px with the on-air tally) and
`rail-greys-out-while-core-reconnecting`. Review images land in `rail/`
(populated, collapsed, empty, core reconnecting, update-dirty, Q&A queue, Clear all confirm, 1280x720, 3840x2160).
Known gap: at 1280x720 the footer's Health button is clipped at the right edge (not a rail change; unfixed).
The fit loop also runs at 1360x768 and 1904x1000 (`studio-rail-1360x768.png`, `studio-rail-1904x1000.png`), the rail's
visual-review sizes.

**Rail look (1.3.0 visual pass).** `GraphicsRailLook` owns the rail's grid and controls; change the look there, not
per control. 12 px panel padding, 20 px between sections, 8 px header-to-cards, 6 px between cards. Type sizes: 9
(badges), 11 (secondary lines and field headers), 12 (buttons), 13 (names), 14 (panel and EDIT titles). Every rail
button is the one filled 26 px Studio control plate (`StudioControlBrush`, the transport buttons' fill), with amber
fill for Update and a square ✕. Tally fills match the Scenes cards: on-air chips and single-graphic rows get
`StudioAirTintBrush` and a red border, cued ones get `StudioLiveTintBrush` and a green border; a selected row's
white border outranks the tally border. Held and armed chips keep the plain card. A row is one 64x36 picture
tile (F-key tag top-left, tally dot top-right on a dark well), then the text column, then the buttons. The F-key
moved onto the tile because a separate key column left names about 30 px wide at the 300 px minimum. Text
sub-lines start under the name (`TextInset`); guest lines, countdown and Q&A start under the tile. Shot layouts
list vertically at rail width, with no horizontal scroller. EDIT uses the theme's `StudioField` style and
`StudioFieldHeaderTemplate`, applied as styles so the amber "edits not on air" outline still sets and clears on top.
Time on air uses `StudioAirTextBrush` (6.2:1 on the tint; `StudioAirBrush` text measured about 4.3:1).
Critique and before/after captures: `.superpowers/sdd/programme-final/rail-redesign/`.

**Picture rail (1.3.0 W4, Direction A).** The rail is ON AIR (header, a 16:9 key preview capped at 96 px tall and Program-only
pills: "Names · N" for Tile names, a pill that cannot fit beside the preview wraps to a full-width line under it; only the 300 px
minimum lets `PillLine` squeeze a name), FOR THIS SHOT, SHOW picture tiles (a changed graphic shows a "Changed · Update" strip under
its caption, never a button on the picture), BRANDING rows (64x36 picture with the F-key tag, a tally ring, "on air 0:13" / "cued" /
"off", a tally-red switch), DATA cards (rail type scale, Q&A approval collapsed with its "N waiting" count, Publish data a quiet button)
and SHOT LAYOUTS. No theme blue anywhere in the rail. The collapsed 44 px column has one entry per row and an amber ring for a changed
graphic. (The "Rail look" paragraph above describes the retired row list; the tokens and `GraphicsRailLook` still apply.)
`CaptureRailDirectionAAsync` seeds eleven rows (Headline, Guest, Show title, Coming up next, Tile names, Logo, Live bug, Sponsor, Countdown,
Q&A, a data-bound League table) with the thumbnail fixture's pictures and checks, each a `checks.Add` line plus a failure:
`rail-section-order`; `rail-tiles-fit-300|380|560` (4 tiles, 2 / 2 / 3 columns; every tile, F-key tag, edit button, time chip, Changed strip and
tally border inside the **scroller's viewport** (`ViewportWidth`, without the vertical scrollbar), the F-key tag, edit and Update inside their
own tile; the per-part viewport checks carry the guarantee. The two whole-content lines (`ExtentWidth` and the sections' `DesiredSize` against `ViewportWidth`) are tripwires only: with horizontal scrolling off the extent is laid out at the viewport width and XAML clamps `DesiredSize`, so they rarely fire and prove nothing alone; `ScrollableWidth` is always 0 and proves nothing at all, nothing); `rail-tile-tally` (border `#E5433F` on air, `#22C86E` cued, the hairline when idle, the amber `#E8A41F` Update fill for changed);
`rail-focus-survives-state-refresh`; `rail-key-preview-states` (unsupported; graphics on air with no picture; nothing on air; unsupported wins);
`rail-for-this-shot` (reads what the operator gets: the visible label "Name people", the switch row's tooltip and help text, the exact sentence per
state, and the no-Program-scene case, which the probe reaches through `GraphicsRailShot.SceneIdForProbe` because `ActiveSceneId` can never be
empty); `rail-branding-switch-follows-core` (on air = on, cued = off, a click the core ignores snaps back); `rail-text-not-truncated`
(`IsTextTrimmed`, or a no-wrap line wider than its box, for every visible text at 300 / 380 / 560 px; the one named exception is a SHOW tile caption, allowed to trim only while its tooltip and its tile's automation name carry the full name, and the seed's long caption must trim so that path is exercised; `RailTruncationAllowedAt300` lists any other allowed text, none today); `rail-contrast` (every visible TextBlock at 300, 380 and 560 px: translucent
scrims composited down to the nearest opaque fill, 4.5:1 for enabled text, 3:1 for text in disabled controls, with the lowest disabled ratio and the foreground and background it read printed in the check line and a failure if a disabled text reads the normal bright foreground; text over a tile picture is judged over both
black and white beneath its scrim; an unmeasurable foreground fails); `rail-a-fold` and `rail-cued-branding-remove-cue`. Not judged: text in a
closed flyout (pill detail) because it is not in the visual tree. Captures in `rail/`: `rail-a-300.png`, `rail-a-380.png`, `rail-a-560.png` (whole
rail on a tall page), `rail-a-1360x768.png` and `rail-a-1904x1000.png` (three people on the shot), `rail-a-1360x768-no-people.png` (the ruled
fold at its best), `rail-a-collapsed.png`, plus `rail-a-380-one-person.png` and `rail-a-1904x1000-one-person.png`. The probe has no core, so
the pictures are the fixture's mock-ups and the footer says the slot settings were not applied.

## Edit Back button (P6)

The Studio nav shows **Back to <tab>** after an Edit… jump (`EditBackButton`, Alt+Left). Fit rule: below 1500 px of nav width (1400 until the Settings button, #1427)
the label is hidden and the arrow, tooltip and automation name remain. At 1360x768 the labelled button grew the nav scroll by
57 px and pushed Media out, which is why the rule exists. `CheckBackButtonFitsAsync` asserts the nav does not scroll at 1904,
1600, 1424 and 1360; 1280 and 1425-1499 are not probed. Back must also return focus to the origin control. See
[context-menus-and-edit-links.md](context-menus-and-edit-links.md).

## Settings button (#1427)

The top bar has an always-visible **Settings** button (`SettingsButton`, gear plus word) at the start of the right-hand,
non-scrolling group in `StudioWorkspace.xaml`, so it never scrolls away with the tab row. It runs
`StudioViewModel.OpenProductionSettingsCommand` (opens on the last section used this session, or only activates the
window if it is open); Ctrl+, does the same on every tab (`StudioWorkspace.SettingsButton.cs`, `VirtualKey` 188, not
gated on text focus). `Button` has no `KeyboardAcceleratorTextOverride`, so the hint "Settings (Ctrl+,)" is the tooltip.
Fit rule: the word shows from `SettingsLabelMinWidth` = **1600** px of Studio width (`StudioWorkspace.ShowsSettingsLabel`);
below it only the gear stays (39 px, tooltip and automation name "Settings"). Because the button takes about 94 px
(39 px without the word) from the centred tab row, the Edit Back label threshold moved from 1400 to **1500** px:
at 1424 the labelled Back plus Settings grew the tab scroll by 40 px.
`CheckSettingsButtonFitsAsync` fails `settings-button-fits {size}` when Settings is not visible or sized, leaves
`NavTitleBar`, overlaps any visible button in the bar, grows the tab `ScrollViewer.ScrollableWidth` by more than 1 px over
a baseline measured with it collapsed, or is not named "Settings". Checks: `settings-button-fits-at-1904x1000`, `-1600x900`,
`-1424x860`, `-1360x768`, with `studio-settings-{w}x{h}.png`. First run 2026-12-12: 94x36 with the word at 1904 and
1600, 39x36 gear only at 1424 and 1360, tab scroll 0 with and without the button at every size. Sizes between those four
(for example 1500-1599) are not probed.
