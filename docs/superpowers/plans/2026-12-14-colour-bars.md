# Bars & tone (#1429) implementation plan

Spec: `docs/superpowers/specs/2026-12-14-colour-bars-design.md` (owner approved 2026-12-14).

**Goal:** a built-in Bars & tone source (RP 219 bars + 1 kHz tone) that routes, Takes and records like any other source, and changes nothing when unused.

**Architecture:** one header-only `core::BarsToneSource` (`native/src/core/BarsToneSource.h`) holds the picture (generated once per canvas size; constant frame id, so the compositor uploads it once) and a sample-counter tone generator (one 960-frame stereo block per 20 ms audio gather). `MediaCore` owns one instance for its life and puts it on the `SourceBus` only while a Program / Preview / held-Take route or the Show Inputs wall names it (`syncBarsToneDesired`, called from the existing route-sync points). The tone is live only while it is on Program, the same rule a media clip's Cued/Live audio follows. Its id is the capture-family `capture:builtin.bars`, routed as a `capture-input` layer with `captureDeviceId: "builtin.bars"`, like a browser source, so every capture consumer already understands it. The shell adds a `ShowInputKind.BarsTone`, an always-available "Built in" picker group, an audio strip while a Bars slot is in the show, and the −20/−18 dBFS level (`set-bars-tone`).

## Tasks (each: failing test first, then code, then green)

1. **Generator** — `BarsTonePicture.*`: RP 219 code values at every solid patch (1080p, 720p, 4K) via a Rec.709 limited-range oracle ±1; 4K = the 1080 layout doubled; the ramp; the −2 % PLUGE limit. `BarsToneSource.PictureIsGeneratedOncePerCanvasSize…`.
2. **Tone** — `BarsToneAudio.*`: 1000 ± 1 Hz, −20.0 ± 0.2 dBFS peak, stereo, no step larger than the sine's own over 60 s of ticks, exact continuation across a tick, −18 the only other level, silent while not live.
3. **Gather** — `BarsToneGather.*`: the frame survives the Zoom roster merge while a meeting is live (new `builtin` kind goes to the capture bucket).
4. **MediaCore** — `BarsToneMediaCore.*`: unused = not on the bus, Program pixels identical; on Program = bars composite + tone live; Preview only = picture, no tone; unrouted = leaves the bus; `set-bars-tone` sets −18 and refuses others.
5. **Shell** — `ShowInputKind.BarsTone` across every kind switch; picker group; route wire; audio strip + default sends; level setting persisted and sent; WinUI tests for the slot source id, route wire and audio expected ids.
6. **Mac** — the core is shared; the Mac shell kind lists are a parity row in the docs if the Swift side is not done here; Mac/stub CI must still compile.
7. **Docs** — `docs/reference/source-bus.md` entry, `docs/BACKLOG.md` row, spec "Builder decisions".
8. **Verify** — native filters + full suite, `dotnet test` suites touched, isolated e2e: Take Bars & tone via the control API, record Program, decode with ffmpeg for code values and tone.
