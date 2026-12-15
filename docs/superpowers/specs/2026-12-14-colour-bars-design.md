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
