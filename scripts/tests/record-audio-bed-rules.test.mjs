import assert from "node:assert/strict";
import test from "node:test";
import { bedYavgFailure, MAX_BED_YAVG_DELTA, noBedSilenceFailure } from "../qa/record-audio-bed-rules.mjs";

// mediaAudioVerdict's shapes, verbatim.
const decodedSilent = { available: true, durationSeconds: 11.2, peak: 0, peakDbfs: -Infinity, rms: 0, toneShare: 0, pass: false };
const decodedLoud = { ...decodedSilent, peak: 0.25, rms: 0.17, toneShare: 0.99, pass: true };
const noTrack = { available: false, pass: false, reason: "could not decode the recording's audio track" };
const tooShort = { available: true, pass: false, durationSeconds: 1.4, reason: "less than 1s of audio after the startup second" };

test("--no-bed passes only on a decoded track measured silent", () => {
  assert.equal(noBedSilenceFailure(decodedSilent), null);
  assert.equal(noBedSilenceFailure({ ...decodedSilent, peak: 0.0009 }), null);
});

test("--no-bed fails with no track, an undecodable track, or under 1 s of audio", () => {
  assert.match(noBedSilenceFailure(noTrack), /no audio track was decoded/);
  assert.match(noBedSilenceFailure(undefined), /no audio track was decoded/);
  assert.match(noBedSilenceFailure(tooShort), /less than 1 s/);
});

test("--no-bed fails when the recording is not silent", () => {
  assert.match(noBedSilenceFailure(decodedLoud), /not silent/);
  assert.match(noBedSilenceFailure({ ...decodedSilent, peak: 0.001 }), /not silent/);
});

test("the bed leg enforces |delta programYavg| <= 0.5, inclusive", () => {
  assert.equal(MAX_BED_YAVG_DELTA, 0.5);
  assert.equal(bedYavgFailure(120.0, "120.4"), null);
  assert.equal(bedYavgFailure(120.0, "120.5"), null);
  assert.match(bedYavgFailure(120.0, "120.51"), /changed Program's picture/);
  assert.match(bedYavgFailure(121.0, 120), /changed Program's picture/);
});

test("the bed leg's picture check cannot be skipped or pass on a missing measurement", () => {
  assert.match(bedYavgFailure(120.0, undefined), /needs --no-bed-yavg/);
  assert.match(bedYavgFailure(120.0, "abc"), /not a number/);
  assert.match(bedYavgFailure(null, "120"), /could not be measured/);
  assert.match(bedYavgFailure(Number.NaN, "120"), /could not be measured/);
});
