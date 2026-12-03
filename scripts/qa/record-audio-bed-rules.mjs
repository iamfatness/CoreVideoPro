// Verdict rules for validate-record-audio.mjs --media-bed (plan 2026-12-03 C16a
// Task 3). Pure, so scripts/tests/record-audio-bed-rules.test.mjs can pin them
// without a core, ffmpeg or a recording.

// The largest |programYavg(bed) - programYavg(no-bed)| that still says "the bed
// left Program's picture alone" (plan Step 4). Never loosen it to pass a run.
export const MAX_BED_YAVG_DELTA = 0.5;

// Below this peak the --no-bed recording counts as silent.
export const SILENT_PEAK = 0.001;

// The --no-bed control PASSES only when an audio track was decoded AND at least
// one second of it (after the startup second mediaAudioVerdict skips) was
// measured silent. No track, an undecodable track, or too little audio to judge
// is a FAILURE: a control that cannot see audio cannot say the bed was absent.
// `sound` is mediaAudioVerdict's result. Returns a failure string, or null.
export function noBedSilenceFailure(sound) {
  if (!sound || sound.available !== true) {
    return `--no-bed: no audio track was decoded from the recording (${sound?.reason ?? "no verdict"}), so silence was not measured`;
  }
  if (typeof sound.peak !== "number" || !Number.isFinite(sound.peak)) {
    return `--no-bed: less than 1 s of audio could be measured (${sound.reason ?? `duration ${sound.durationSeconds ?? "n/a"} s`})`;
  }
  if (sound.peak >= SILENT_PEAK) {
    return `--no-bed recording is not silent (peak ${sound.peak}, rms ${sound.rms ?? "n/a"})`;
  }
  return null;
}

// The bed leg's picture check: Program's mean luma with the bed must equal the
// --no-bed run's within MAX_BED_YAVG_DELTA. A missing or unmeasured value on
// either side is a FAILURE, never a skip. Returns a failure string, or null.
export function bedYavgFailure(bedYavg, noBedYavg) {
  if (noBedYavg === undefined || noBedYavg === null || noBedYavg === "") {
    return "--media-bed needs --no-bed-yavg <programYavg printed by the --media-bed --no-bed run>; the picture check cannot be skipped";
  }
  const reference = Number(noBedYavg);
  if (!Number.isFinite(reference)) return `--no-bed-yavg is not a number: ${noBedYavg}`;
  if (typeof bedYavg !== "number" || !Number.isFinite(bedYavg)) {
    return "programYavg could not be measured on the bed recording";
  }
  const delta = Math.abs(bedYavg - reference);
  if (delta > MAX_BED_YAVG_DELTA) {
    return `the bed changed Program's picture: |programYavg ${bedYavg.toFixed(3)} - no-bed ${reference.toFixed(3)}| = ${delta.toFixed(3)} > ${MAX_BED_YAVG_DELTA}`;
  }
  return null;
}
