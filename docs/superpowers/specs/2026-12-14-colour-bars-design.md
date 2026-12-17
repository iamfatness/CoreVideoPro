# Colour bars and tone source (#1429) — short design

Owner rulings 2026-12-14. Small change.

## Intent

A standard line-up signal the operator can put anywhere: before a show, to check a venue screen, NDI receiver, recorder or Zoom path, and to judge levels and colour end to end. Today the app has Fade to black but no bars and tone.

## What gets built

- A built-in source called **Bars & tone**. It appears in Sources and every source picker, always available, and needs no setup.
- **Picture:** SMPTE RP 219 HD colour bars, rendered at the Program canvas size and frame rate. The core generates them on the GPU (Windows D3D11, Mac Metal) or as a static texture made once per canvas size. Values are exact Rec.709 limited-range code values, so scopes and decoders read the standard targets.
- **Tone:** 1 kHz sine at −20 dBFS by default, with −18 dBFS (EBU) as a setting on the source. It is continuous and phase-continuous across ticks, and stereo. The audio is the source's own, so it follows normal routing and A1 rules: it reaches Program audio only when the source is on air and not muted.
- It behaves like any other source. It can be Taken to Program, placed in a shot, routed to an aux bus or the webcam out (#1428), and recorded.

## Approaches

The only sensible approach is a persistent generated source in the existing source registry, where sources own their own clock and texture and buses select. The alternatives were a media clip of bars, which depends on a file, plays at the clip's size, loops audibly and is not exact, and an output-only test mode, which can't be routed or put in a shot. Both are worse.

## Constraints

- No per-tick CPU work beyond the tone generator. The picture is generated once per size change.
- Must not change Program, outputs or tests when unused.
- Windows and Mac parity. The Mac lane may follow, and is recorded in the parity docs.

## Acceptance

- Take Bars & tone to Program. The recorded Program MP4 and the NDI output each decode to the RP 219 code values within ±1 code value for 8-bit, and the tone measures 1000 Hz ± 1 Hz at −20.0 ± 0.2 dBFS (−18 when set) with no discontinuities over 60 s.
- With the source not routed, Program output is byte-identical to before (existing output tests unchanged).

## Left to the builder

- Registry kind: a new `Generated` kind or an existing one.
- The source id (`builtin.bars`, my suggestion) and where the dBFS setting lives in the UI.
- Whether 4K canvases use the 3840-wide RP 219 layout or a scaled 1920 pattern. My call: scale the 1920 layout exactly with nearest-neighbour edges.

## Builder decisions (2026-12-14)

- **Registry kind and id.** A new bus kind, `"builtin"`, with the capture-family id `capture:builtin.bars` (the suggested `builtin.bars` is the device id inside it). The shell routes it as a `capture-input` layer, like a browser source, so every `capture:` consumer (multiview wall, Tiles local members, ISO, display names) works unchanged; the `"builtin"` kind keeps every capture-adapter rule away from it. The shell has a matching `ShowInputKind.BarsTone` and a "Built in" picker group.
- **Where the dBFS setting lives.** A "Tone −20 dBFS / Tone −18 dBFS (EBU)" drop-down on the Sources page toolbar, persisted with the production output preferences and sent as `set-bars-tone` only while the source is in use. There is one Bars & tone source, so one setting.
- **4K.** As suggested: the 1920 layout scaled exactly with nearest-neighbour edges (4K is the 1080 picture with every pixel doubled; 720p takes every 1.5th pixel).
- **RP 219 options.** `*2` = 75 % white and `*3` = 0 % black (the I/Q options are NTSC legacy). The ramp runs 0 % to 100 % across bars 2 to 7. Geometry: d = 240, bars from 1440/7 with boundaries rounded per sixth of a bar.
- **Picture limit.** The canvas is full-range R'G'B', so the −2 % PLUGE step cannot go below black and reads Y 16 instead of Y 12. Every other patch converts to its RP 219 value within ±1 through a Rec.709 limited-range encoder.
- **Tone level convention.** dBFS is peak relative to full scale (a full-scale sine is 0 dBFS): −20 dBFS is peak 0.1, RMS −23.0 dBFS.
- **When the tone plays.** Only while Bars & tone is on Program (Program routes, or the outgoing scene of a held Take), the same Cued/Live rule as a media clip; the strip's mute and sends then apply. On Preview or the wall only, the picture is up and the tone is silent.
- **When it exists.** The core puts the source on its bus only while a route or the wall names it, so an unused Bars & tone adds nothing to Program, the outputs, the mixer or the snapshot.
- **Mac.** The core half is shared; the Mac shell entry, strip and level are a parity row (`docs/mac-parity-plan.md` §4 item 5).
- **Acceptance gap found, not fixed here.** The Program NV12 tap that feeds the recording, NDI and the webcam converts with BT.601 math, so coloured bars in a recording decode to BT.601 values (neutral patches and the tone pass). Filed as #1452; fixing it changes every output, so it waits for an owner ruling.
