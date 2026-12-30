"""Tests for outputs-drill-judge.py (#443): verdict aggregation from sample judge
outputs, and the offline orchestration against small synthetic evidence that is
decoded by the real recording/ISO/camera/admission judges.

The synthetic videos carry the same 36-cell QA identity bands the core paints
(COREVIDEO_QA_PROGRAM_COUNTER / COREVIDEO_QA_ISO_COUNTER); the ISO trace uses
the judge's own binary layout; the OS camera evidence follows the
camera-pixel-receiver-v1 NDJSON the receiver writes. The end-to-end cases need
ffmpeg, ffprobe and node on PATH (skipped otherwise).
"""
import importlib.util
import json
import pathlib
import shutil
import subprocess
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('outputs_drill_judge', HERE / 'outputs-drill-judge.py')
judge = importlib.util.module_from_spec(spec)
spec.loader.exec_module(judge)
iso_spec = importlib.util.spec_from_file_location('iso_pixels_for_drill', HERE / 'iso-pixel-verdict.py')
iso = importlib.util.module_from_spec(iso_spec)
iso_spec.loader.exec_module(iso)

# Shapes copied from the 2026-10-22 soak's offline-bounded verdicts.
PROGRAM_PASS = {'schema': 'recording-pixel-verdict-v1', 'recordedPixelContinuityPassed': True, 'samples': 108036,
                'firstIdentity': 13238, 'lastIdentity': 121273, 'requestedFirstIdentity': 13238,
                'requestedLastIdentity': 121273, 'identityRangeComplete': True, 'invalid': 0, 'repeated': 0,
                'missing': 0, 'reordered': 0, 'rangeViolations': 0, 'decoderComplete': True, 'decoderErrors': '',
                'minimumSeconds': 1800}
ISO_PASS = {'isoPixelArrivalFidelityPassed': True, 'expectedSamples': 53891, 'recordedSamples': 53891,
            'missing': 0, 'repeated': 0, 'firstIdentity': 11250, 'lastIdentity': 119030, 'invalid': 0,
            'rangeViolations': 0, 'firstMismatchIndex': None, 'decoderComplete': True, 'decoderErrors': ''}
CAMERA_PASS = {'schema': 'camera-pixel-verdict-v1', 'osCameraContinuityVerified': True, 'samples': 108038,
               'firstIdentity': 13237, 'lastIdentity': 121274, 'invalid': 0, 'repeated': 0, 'missing': 0,
               'reordered': 0, 'errors': [], 'coverage': {'complete': True}}
ADMISSIONS_PASS = {'schema': 'program-source-admission-capture-v1', 'samples': 1800, 'failedSamples': 0,
                   'missingEvidenceSamples': 0, 'sourceAdmissionsVerified': True}
FLAGS_TRUE = {flag: True for flag in judge.GATING_FLAGS}


class RowsAndAggregation(unittest.TestCase):
    def all_pass_rows(self):
        return [judge.gate_program_admissions(judge.recording_row('Program recording', 'program', PROGRAM_PASS, 'p', True), ADMISSIONS_PASS),
                judge.iso_row('zoom:1', ISO_PASS, 'judges/iso.json'),
                judge.camera_row(CAMERA_PASS, 'judges/os-camera.json', True, True),
                judge.recording_row('Stream', 'stream', PROGRAM_PASS, 'judges/stream.json', True)]

    def test_every_output_pass_is_overall_pass_with_counts(self):
        rows = self.all_pass_rows()
        verdict = judge.aggregate(rows, {'seconds': 1800, 'workload': 'w'})
        self.assertEqual(verdict['overall'], 'PASS')
        self.assertEqual([r['status'] for r in rows], ['PASS'] * 4)
        self.assertEqual((rows[0]['expected'], rows[0]['decoded'], rows[0]['missing']), (108036, 108036, 0))
        self.assertEqual((rows[1]['expected'], rows[1]['decoded']), (53891, 53891))
        self.assertEqual(rows[2]['expected'], 121274 - 13237 + 1)

    def test_one_missing_frame_fails_overall(self):
        missing = dict(PROGRAM_PASS, recordedPixelContinuityPassed=False, missing=1, samples=108035)
        rows = self.all_pass_rows()
        rows[3] = judge.recording_row('Stream', 'stream', missing, 'judges/stream.json', True)
        verdict = judge.aggregate(rows, {})
        self.assertEqual(rows[3]['status'], 'FAIL')
        self.assertIn('missing=1', rows[3]['reason'])
        self.assertEqual(verdict['overall'], 'FAIL')

    def test_iso_hold_pattern_passes_but_says_the_source_stalled(self):
        verdict = dict(ISO_PASS, heldFrames=3, heldExcused=3, holdsMatched=True,
                       coverage={'maximumSourceArrivalGapMs': 3016.0})
        row = judge.iso_row('zoom:1', verdict, 'p')
        self.assertEqual(row['status'], judge.PASS)
        self.assertEqual(row['held'], 3)
        self.assertIn('held=3, source stalled', row['reason'])
        self.assertIn('3016 ms', row['reason'])

    def test_iso_healthy_row_has_no_held_note(self):
        row = judge.iso_row('zoom:1', dict(ISO_PASS, heldFrames=0, heldExcused=0, holdsMatched=True), 'p')
        self.assertEqual((row['status'], row['held'], row['reason']), (judge.PASS, 0, None))

    def test_iso_hold_count_mismatch_fails_and_says_so(self):
        verdict = dict(ISO_PASS, isoPixelArrivalFidelityPassed=False, heldFrames=0, heldExcused=2, holdsMatched=False)
        row = judge.iso_row('zoom:1', verdict, 'p')
        self.assertEqual(row['status'], judge.FAIL)
        self.assertIn('writer reported 0, file shows 2', row['reason'])

    def test_iso_repeat_fails(self):
        row = judge.iso_row('zoom:1', dict(ISO_PASS, isoPixelArrivalFidelityPassed=False, repeated=2, firstMismatchIndex=7), 'p')
        self.assertEqual(row['status'], 'FAIL')
        self.assertIn('repeated=2', row['reason'])

    def test_judge_error_is_not_judged_and_never_pass(self):
        rows = self.all_pass_rows()
        rows[1] = judge.iso_row('zoom:1', {'error': 'ValueError: No source arrivals'}, 'p')
        self.assertEqual(rows[1]['status'], 'NOT JUDGED')
        self.assertIn('No source arrivals', rows[1]['reason'])
        self.assertEqual(judge.aggregate(rows, {})['overall'], 'NOT JUDGED')

    def test_unbounded_clean_recording_is_its_own_status_and_never_pass(self):
        row = judge.recording_row('Program recording', 'program', PROGRAM_PASS, 'p', False)
        self.assertEqual(row['status'], 'UNBOUNDED')
        self.assertIn('cannot PASS', row['reason'])
        rows = self.all_pass_rows()
        rows[0] = judge.gate_program_admissions(row, ADMISSIONS_PASS)
        self.assertEqual(rows[0]['status'], 'UNBOUNDED')
        self.assertEqual(judge.aggregate(rows, {})['overall'], 'NOT JUDGED')

    def test_unbounded_recording_with_a_gap_still_fails(self):
        row = judge.recording_row('Stream', 'stream', dict(PROGRAM_PASS, recordedPixelContinuityPassed=False, missing=2), 'p', False)
        self.assertEqual(row['status'], 'FAIL')

    def test_program_needs_source_admissions(self):
        clean = judge.recording_row('Program recording', 'program', PROGRAM_PASS, 'p', True)
        failed = judge.gate_program_admissions(clean, dict(ADMISSIONS_PASS, sourceAdmissionsVerified=False, failedSamples=3))
        self.assertEqual(failed['status'], 'FAIL')
        self.assertIn('failed=3', failed['reason'])
        self.assertEqual(judge.gate_program_admissions(clean, {'error': 'CalledProcessError'})['status'], 'NOT JUDGED')
        self.assertEqual(judge.gate_program_admissions(clean, None)['status'], 'NOT JUDGED')
        bad = judge.recording_row('Program recording', 'program', dict(PROGRAM_PASS, recordedPixelContinuityPassed=False, missing=1), 'p', True)
        self.assertEqual(judge.gate_program_admissions(bad, ADMISSIONS_PASS)['status'], 'FAIL')

    def test_throughout_flags(self):
        self.assertEqual(judge.throughout_failures(FLAGS_TRUE), [])
        self.assertEqual(judge.throughout_failures(dict(FLAGS_TRUE, sourceProgressThroughout=False)), ['sourceProgressThroughout'])
        verdict = judge.aggregate(self.all_pass_rows(), {'throughoutFailures': ['remotes1080Throughout']})
        self.assertEqual(verdict['overall'], 'FAIL')
        self.assertIn('remotes1080Throughout', verdict['notes'][0])

    def test_hardware_placement_is_not_a_gating_flag_but_program_encoder_is(self):
        # #935 / owner ruling D8: an ISO on the software encoder is a note; Program on it is a FAIL.
        self.assertNotIn('hardwareEncodersThroughout', judge.GATING_FLAGS)
        self.assertIn('programEncoderHardwareThroughout', judge.GATING_FLAGS)
        self.assertEqual(judge.throughout_failures(dict(FLAGS_TRUE, hardwareEncodersThroughout=False)), [])
        self.assertEqual(judge.throughout_failures(dict(FLAGS_TRUE, programEncoderHardwareThroughout=False)),
                         ['programEncoderHardwareThroughout'])

    def test_required_flags_are_named_explicitly(self):
        self.assertEqual(judge.REQUIRED_FLAGS, ('programEncoderHardwareThroughout', 'remotes1080Throughout',
                                                'sourceProgressThroughout', 'programSourcesAdmittedThroughout'))

    def test_software_iso_notes_carry_the_measured_cost_or_say_not_measured(self):
        measurement = {'encoderPlacement': {'zoom:8': {'paths': ['software'], 'changed': False},
                                            'zoom:1': {'paths': ['hardware'], 'changed': False}},
                       'encoderCost': {'samples': 1800, 'logicalProcessors': 28, 'coreCpuPercent': {'mean': 31.2, 'peak': 47.9},
                                       'software': {'zoom:8': {'isoIndex': 8, 'meanVideoWorkUs': 9400, 'peakIntervalVideoWorkUs': 14100,
                                                               'droppedFramesStart': 0, 'droppedFramesEnd': 0, 'frameRate': 60}}}}
        self.assertEqual(judge.software_iso_sources(measurement), ['zoom:8'])
        notes = judge.software_iso_notes(measurement)
        self.assertEqual(notes, ['ISO-8 zoom:8 on software encoder: mean 9.4 ms of 16.7 ms per frame, peak interval 14.1 ms, '
                                 'dropped frames 0 -> 0, core CPU mean 31.2 % / peak 47.9 %'])
        bare = judge.software_iso_notes({'encoderPlacement': {'zoom:8': {'paths': ['software'], 'changed': False}}})
        self.assertEqual(bare, ['ISO zoom:8 on software encoder: mean not measured, peak interval not measured, '
                                'dropped frames not measured, core CPU not measured'])
        changed = judge.software_iso_notes({'encoderPlacement': {'zoom:8': {'paths': ['hardware', 'software'], 'changed': True}}})
        self.assertTrue(any('changed encoder during the run' in n for n in changed), changed)
        self.assertEqual(judge.software_iso_notes({}), [])

    def test_iso_row_carries_encoder_but_status_comes_only_from_identity(self):
        row = judge.with_encoder(judge.iso_row('zoom:8', ISO_PASS, 'p'), 'software')
        self.assertEqual((row['status'], row['encoder']), ('PASS', 'software'))
        bad = judge.with_encoder(judge.iso_row('zoom:8', dict(ISO_PASS, isoPixelArrivalFidelityPassed=False, missing=1), 'p'), 'software')
        self.assertEqual(bad['status'], 'FAIL')
        text = judge.summary_text(judge.aggregate([row], {'seconds': 60, 'workload': 'w'}))
        self.assertRegex(text, r'ISO zoom:8\s+PASS.* encoder=software')

    def test_verdict_schema_is_v3(self):
        self.assertEqual(judge.aggregate([], {})['schema'], 'outputs-drill-verdict-v3')

    def test_fail_outranks_not_judged(self):
        rows = [judge.not_judged('ISO a', 'iso', 'x'),
                judge.recording_row('Program recording', 'program', dict(PROGRAM_PASS, recordedPixelContinuityPassed=False, repeated=3), 'p', True)]
        self.assertEqual(judge.aggregate(rows, {})['overall'], 'FAIL')

    def test_no_outputs_is_not_pass(self):
        self.assertEqual(judge.aggregate([], {})['overall'], 'NOT JUDGED')

    def test_collection_failure_is_fail_even_if_rows_pass(self):
        verdict = judge.aggregate(self.all_pass_rows(), {'collectionFailure': 'Native core restarted'})
        self.assertEqual(verdict['overall'], 'FAIL')
        self.assertTrue(verdict['notes'][0].startswith('Live collection aborted: Native core restarted'))

    def test_camera_unproven_serving_module_is_not_judged(self):
        self.assertEqual(judge.camera_row(CAMERA_PASS, 'p', True, False)['status'], 'NOT JUDGED')

    def test_camera_not_covering_interval_fails(self):
        self.assertEqual(judge.camera_row(CAMERA_PASS, 'p', False, True)['status'], 'FAIL')

    def test_summary_has_one_line_per_output_and_skips(self):
        verdict = judge.aggregate(self.all_pass_rows()[:2], {'seconds': 60, 'workload': 'w', 'skipped': ['Stream'],
                                                            'supplementary': {'programGpuDeadlines': 'PASS'}})
        text = judge.summary_text(verdict)
        self.assertTrue(text.startswith('Outputs drill: PASS'))
        self.assertRegex(text, r'Program recording\s+PASS\s+expected=108036 decoded=108036 missing=0 repeated=0')
        self.assertRegex(text, r'ISO zoom:1\s+PASS')
        self.assertRegex(text, r'Stream\s+SKIPPED')
        self.assertIn('supplementary; not part of the overall verdict', text)

    def test_webcam_not_exercised_is_reported_and_never_changes_the_verdict(self):
        verdict = judge.aggregate(self.all_pass_rows()[:1], {'seconds': 60, 'workload': 'w', 'notExercised': ['Webcam source']})
        self.assertEqual(verdict['overall'], 'PASS')
        self.assertEqual(verdict['notExercised'], ['Webcam source'])
        self.assertRegex(judge.summary_text(verdict), r'Webcam source\s+NOT EXERCISED')
        self.assertEqual(judge.aggregate(self.all_pass_rows()[:1], {})['notExercised'], [])

    def test_bounded_camera_identities(self):
        rows = [{'sample': i + 1, 'arrivalHostUs': 1000 + i * 10, 'identity': 50 + i} for i in range(10)]
        self.assertEqual(judge.bounded_camera_identities(rows, 1020, 1060), (52, 56, 5))
        self.assertIsNone(judge.bounded_camera_identities(rows, 5000, 6000))


# ---------------------------------------------------------------- -GraphicsFtb (graphics 1.3.0 Task 6.5)

def ndi_rows(identities, offset=-1_700_000_000.0, key=False, black=(), on=(), fps=60, invalid=(), late=None, drift_ppm=0.0,
             sent_late=None, timecode_shift_ms=0.0):
    """ndi-receive.py capture rows: timecode = (identity / fps - offset) s in 100 ns ticks.
    late: {identity: ms} the sender STAMPED that frame that much late (its timecode off
    the frame clock, as a send-time timecode was before #1688); drift_ppm: the sender's
    clock running that much fast against the frame clock. sent_late: {identity: ms}
    libNDI SENT it that much late (only the receive-side timestamp moves; #1689).
    timecode_shift_ms: every timecode moved by that much (a key not on its fill frames)."""
    rows = []
    late, sent_late = late or {}, sent_late or {}
    for index, identity in enumerate(identities):
        lit = identity in on
        seconds = identity / fps * (1 + drift_ppm * 1e-6) - offset + late.get(identity, 0) / 1000 + timecode_shift_ms / 1000
        rows.append({'index': index, 'timecode': int(round(seconds * 10_000_000)),
                     'timestamp': int(round((seconds + sent_late.get(identity, 0) / 1000) * 10_000_000)),
                     'width': 1920, 'height': 1080, 'fourcc': 'BGRA' if key else 'BGRX',
                     'frameRateN': fps * 1000, 'frameRateD': 1000,
                     'maxLumaOutsideCounters': 16.0 if (key or identity in black) else 128.0,
                     'maxAlpha': 255 if lit else 0, 'maxAlphaInBounds': [255 if lit else 0] if key else [], 'maxAlphaOutsideBounds': 0,
                     'qaIdentity': None if (key or identity in invalid) else identity})
    return rows


def held_on_new_timecodes(rows, fps=60):
    """A real held repeat goes out in its own slot (#1688): a new timecode one frame on from
    the previous row's, unlike a duplicate delivery of the same frame (same timecode)."""
    for previous, row in zip(rows, rows[1:]):
        if row['qaIdentity'] is not None and row['qaIdentity'] == previous['qaIdentity']:
            row['timecode'] = previous['timecode'] + 10_000_000 // fps
    return rows


def ndi_summary(rows, dropped=0, complete=True, box=None):
    return {'schema': 'ndi-receive-summary-v1', 'frames': len(rows), 'droppedVideoFrames': dropped, 'complete': complete,
            'error': None if complete else 'connection lost', 'bounds': [box] if box else []}


class GraphicsFtbRows(unittest.TestCase):
    SPAN = (104, 140)

    def test_a_duplicate_delivery_at_connect_is_dropped_and_listed(self):
        # 20261229-170033-1718-repro1: rows 0 and 1 carried the same identity AND timecode.
        rows = ndi_rows([100] + list(range(100, 166)))
        verdict = judge.ndi_identity_verdict(ndi_summary(rows), rows, self.SPAN)
        self.assertEqual((verdict['repeated'], verdict['samples']), (0, 66))
        self.assertEqual(verdict['duplicateDeliveriesDropped'],
                         [{'row': 1, 'qaIdentity': 100, 'timecode': rows[0]['timecode']}])
        row = judge.ndi_program_row(verdict, 'p')
        self.assertEqual(row['status'], 'PASS')
        self.assertIn('dropped 1 duplicate delivery at connect (rows 1', row['reason'])

    def test_a_mid_run_duplicate_is_never_dropped(self):
        # Same identity AND timecode in the middle of the capture: judged as sent, a repeat.
        rows = ndi_rows(list(range(100, 131)) + [130] + list(range(131, 166)))
        verdict = judge.ndi_identity_verdict(ndi_summary(rows), rows, self.SPAN)
        self.assertEqual((verdict['repeated'], verdict['duplicateDeliveriesDropped']), (1, []))
        row = judge.ndi_program_row(verdict, 'p')
        self.assertEqual((row['status'], row['repeated']), ('FAIL', 1))

    def test_only_two_connect_duplicates_are_dropped(self):
        rows = ndi_rows([100, 100, 100, 100] + list(range(101, 166)))
        verdict = judge.ndi_identity_verdict(ndi_summary(rows), rows, self.SPAN)
        self.assertEqual([d['row'] for d in verdict['duplicateDeliveriesDropped']], [1, 2])
        self.assertEqual(verdict['repeated'], 1)  # the third copy is judged
        self.assertEqual(judge.ndi_program_row(verdict, 'p')['status'], 'FAIL')

    def test_a_held_repeat_with_a_new_timecode_is_still_a_repeat(self):
        rows = held_on_new_timecodes(ndi_rows(list(range(100, 131)) + [130] + list(range(132, 166))))
        verdict = judge.ndi_identity_verdict(ndi_summary(rows), rows, self.SPAN)
        self.assertEqual((verdict['repeated'], verdict['missing']), (1, 1))
        self.assertEqual(verdict['duplicateDeliveriesDropped'], [])
        kept, dropped = judge.drop_duplicate_deliveries(rows)
        self.assertEqual((len(kept), dropped), (len(rows), []))

    def test_a_duplicate_is_dropped_before_the_counted_hold_excuse(self):
        # One duplicate at connect plus one counted held repeat: only the duplicate goes; the
        # counted repeat is then excused exactly (it was refused while the duplicate counted).
        rows = ndi_rows([100] + list(range(100, 131)) + [130] + list(range(132, 166)))
        held_on_new_timecodes(rows[1:])  # the held 130 only; rows 0 and 1 stay a duplicate delivery
        windows = judge.switch_held_deliveries([CountedSwitchRepeats.switch(120, 150, 0, 1)])
        verdict = judge.ndi_identity_verdict(ndi_summary(rows), rows, self.SPAN)
        identities = [r['qaIdentity'] for r in judge.drop_duplicate_deliveries(rows)[0]]
        excused = judge.apply_counted_repeats(verdict, identities, windows)
        self.assertNotIn('holdExcuseRefused', excused)
        self.assertEqual((excused['repeated'], excused['missing'], excused['heldExcused']), (0, 0, 1))
        raw = [r['qaIdentity'] for r in rows]
        undeduplicated = dict(verdict, repeated=2)
        refused = judge.apply_counted_repeats(undeduplicated, raw, windows)
        self.assertEqual(refused['holdExcuseRefused']['frame'], 1)

    def test_ndi_program_is_judged_per_frame(self):
        rows = ndi_rows(range(100, 166))
        verdict = judge.ndi_identity_verdict(ndi_summary(rows), rows, self.SPAN)
        row = judge.ndi_program_row(verdict, 'judges/ndi-program.json')
        self.assertEqual((row['status'], row['expected'], row['decoded'], row['missing'], row['repeated']),
                         ('PASS', 66, 66, 0, 0), row)
        cases = {'missing=1': [i for i in range(100, 166) if i != 130],
                 'repeated=1': list(range(100, 131)) + list(range(130, 166)),
                 'reordered=1': list(range(100, 130)) + [131, 130] + list(range(132, 166))}
        for expected, identities in cases.items():
            rows = held_on_new_timecodes(ndi_rows(identities))
            row = judge.ndi_program_row(judge.ndi_identity_verdict(ndi_summary(rows), rows, self.SPAN), 'p')
            self.assertEqual(row['status'], 'FAIL', (expected, row))
            self.assertIn(expected, row['reason'])
        rows = ndi_rows(range(100, 166), invalid={120})
        row = judge.ndi_program_row(judge.ndi_identity_verdict(ndi_summary(rows), rows, self.SPAN), 'p')
        self.assertEqual((row['status'], row['invalid']), ('FAIL', 1))

    def test_ndi_program_never_passes_by_absence(self):
        rows = ndi_rows(range(100, 166))
        short = ndi_rows(range(110, 166))
        for summary, capture, span, words in (
                (ndi_summary(rows, dropped=2), rows, self.SPAN, 'dropped 2'),
                (ndi_summary(rows, complete=False), rows, self.SPAN, 'did not complete'),
                (ndi_summary(short), short, self.SPAN, 'graphics timeline needs'),
                (ndi_summary(rows), rows, None, 'intervals.json missing'),
                (ndi_summary(rows), [{k: v for k, v in r.items() if k != 'qaIdentity'} for r in rows], self.SPAN, 'too old')):
            row = judge.ndi_program_row(judge.ndi_identity_verdict(summary, capture, span), 'p')
            self.assertEqual(row['status'], 'NOT JUDGED', (words, row))
            self.assertIn(words, row['reason'])

    def test_ndi_clock_offset_places_frames_on_the_frame_clock(self):
        rows = ndi_rows(range(100, 166), offset=-1_700_000_123.25)
        fit = judge.ndi_clock_offset(rows, 60)
        self.assertAlmostEqual(fit['offsetSeconds'], -1_700_000_123.25, places=4)
        self.assertLess(fit['maxDeviationMs'], 0.01)
        self.assertEqual((fit['frames'], fit['span']), (66, None))
        rows[10]['timecode'] += 9 * 10_000    # stamped 9 ms late: over half a frame (8.33 ms)
        with self.assertRaisesRegex(ValueError, 'more than half a frame'):
            judge.ndi_clock_offset(rows, 60)
        with self.assertRaisesRegex(ValueError, 'no decoded QA counter'):
            judge.ndi_clock_offset(ndi_rows(range(100, 166), key=True), 60)

    def test_counted_held_repeats_do_not_move_the_clock_fit(self):
        # #1689 drill: frame 9386 held over four slots at a canvas switch; each repeat
        # carries its own slot's timecode, so only the first row of an identity is fitted.
        identities = list(range(100, 140)) + [139] * 4 + list(range(144, 200))
        rows = ndi_rows(range(100, 200))
        for row, identity in zip(rows, identities):
            row['qaIdentity'] = identity
        fit = judge.ndi_clock_offset(rows, 60)
        self.assertLess(fit['maxDeviationMs'], 0.01)
        self.assertEqual(fit['frames'], 96)

    def test_ndi_clock_fit_places_frames_by_timecode_not_send_time(self):
        # #1689: after a stall libNDI sends pending frames late (66-70 ms in the forced-stall
        # drills); their timecodes stay on the frame clock, so the fit does too.
        span = judge.fit_span(ftb_intervals())
        rows = ndi_rows(range(100, 100 + 60 * 120), sent_late={125: 66.5, 126: 50, 127: 33})
        fit = judge.ndi_clock_offset(rows, 60, span)
        self.assertLess(fit['maxDeviationMs'], 0.01)

    def test_a_key_on_its_fill_frames_is_placed_and_one_off_them_is_named(self):
        program = ndi_rows(range(100, 166))
        self.assertIsNone(judge.key_on_program_frames(program, ndi_rows(range(110, 170), key=True)))
        reason = judge.key_on_program_frames(program, ndi_rows(range(100, 166), key=True, timecode_shift_ms=3))
        self.assertIn('65 of 65 NDI key timecodes are not NDI Program frame times', reason)
        self.assertIn('no time span', judge.key_on_program_frames(program, ndi_rows(range(500, 510), key=True)))

    def test_ndi_clock_fit_spans_the_graphics_timeline_only(self):
        intervals = ftb_intervals()
        span = judge.fit_span(intervals)
        self.assertAlmostEqual(span[0], 104.5 / 60 - 5)       # the first edge minus 5 s
        self.assertAlmostEqual(span[1], 139.5 / 60 + 5)       # the last window end plus 5 s
        # A 20 ms stall at 50 s, far outside the span: ignored; inside it (frame 125): refused, naming the frame.
        rows = ndi_rows(range(100, 100 + 60 * 120), late={3000: 20})
        fit = judge.ndi_clock_offset(rows, 60, span)
        self.assertLess(fit['maxDeviationMs'], 0.01)
        self.assertEqual(fit['frames'], len([i for i in range(100, 100 + 60 * 120) if span[0] <= i / 60 <= span[1]]))
        with self.assertRaisesRegex(ValueError, r'by 20\.0 ms at frame 125 in the fitted span'):
            judge.ndi_clock_offset(ndi_rows(range(100, 100 + 60 * 120), late={125: 20}), 60, span)
        with self.assertRaisesRegex(ValueError, 'at frame 3000'):
            judge.ndi_clock_offset(rows, 60)                  # the whole-capture fit would have refused it

    def test_ndi_clock_fit_survives_5_ppm_drift_over_2000_s(self):
        identities = range(100, 100 + 60 * 2000)
        intervals = {'edges': [{'at': 1000.0, 'kind': 'show'}], 'ftbSteady': [{'start': 1030.0, 'end': 1060.0}],
                     'graphicOn': [{'start': 1000.0, 'end': 1029.0}], 'transitions': [{'start': 1090.0, 'end': 1090.5}]}
        fit = judge.ndi_clock_offset(ndi_rows(identities, drift_ppm=5.0), 60, judge.fit_span(intervals))
        self.assertLess(fit['maxDeviationMs'], 0.5)           # 5 ppm over the 100.5 s span: 0.25 ms either side
        self.assertEqual(fit['span'], [995.0, 1095.5])

    def test_timeline_frames_cover_windows_edges_and_transitions(self):
        intervals = {'fps': 60, 'ftbSteady': [{'start': 2.0, 'end': 3.0}],
                     'graphicOn': [{'start': 1.0, 'end': 1.5}], 'transitions': [{'start': 3.0, 'end': 3.5}],
                     'edges': [{'at': 0.9, 'kind': 'show'}]}
        self.assertEqual(judge.timeline_frames(intervals), (54, 210))

    def ftb_verdict(self, program='PASS', key='PASS', key_window=None):
        return {'outputs': [
            {'output': 'Program recording', 'kind': 'program', 'status': program, 'framesInFtb': 1700,
             'reason': None if program == 'PASS' else '3 FTB-steady frame(s) show picture over black', 'coverage': []},
            {'output': 'NDI key', 'kind': 'ndi-key', 'status': key, 'framesInFtb': 1700,
             'reason': None if key == 'PASS' else 'key frame(s) misbehave',
             'firstFailure': {'window': key_window} if key_window else None, 'coverage': []}]}

    def test_judge_fails_overall_when_ftb_verdict_fails(self):
        passing = RowsAndAggregation.all_pass_rows(self)
        rows = passing + judge.ftb_rows_from_verdict(self.ftb_verdict(), 'judges/ftb/ftb-verdict.json')
        self.assertEqual([r['output'] for r in rows[-2:]], ['FTB Program recording', 'FTB NDI key'])
        self.assertEqual(judge.aggregate(rows, {})['overall'], 'PASS')
        failing = passing + judge.ftb_rows_from_verdict(self.ftb_verdict(program='FAIL'), 'p')
        verdict = judge.aggregate(failing, {})
        self.assertEqual(verdict['overall'], 'FAIL')
        self.assertRegex(judge.summary_text(verdict), r'FTB Program recording\s+FAIL.*picture over black')
        not_judged = passing + judge.ftb_rows_from_verdict(self.ftb_verdict(key='NOT JUDGED'), 'p')
        self.assertEqual(judge.aggregate(not_judged, {})['overall'], 'NOT JUDGED')
        self.assertEqual(judge.aggregate(passing + judge.ftb_rows_from_verdict({}, 'p'), {})['overall'], 'NOT JUDGED')

    def test_vcam_without_a_sample_set_is_not_judged_and_blocks_pass(self):
        rows = RowsAndAggregation.all_pass_rows(self) + judge.ftb_rows_from_verdict(self.ftb_verdict(), 'p')
        rows.append(judge.not_judged('FTB OS virtual camera', 'graphics-ftb', judge.VCAM_FTB_REASON))
        verdict = judge.aggregate(rows, {})
        self.assertEqual(verdict['overall'], 'NOT JUDGED')
        self.assertIn('no full-frame capture of the virtual camera', judge.summary_text(verdict))

    def test_plan_problems_make_the_key_not_judged_unless_it_failed_under_black(self):
        problems = ['Hide: the exit may outlast the 0.5 s key transition']
        rows = judge.ftb_rows_from_verdict(self.ftb_verdict(), 'p', problems)
        self.assertEqual(rows[0]['status'], 'PASS')           # Program rows: steady windows only, no transition
        self.assertEqual(rows[1]['status'], 'NOT JUDGED')
        self.assertIn('exit may outlast', rows[1]['reason'])
        self.assertIn('the verdict said PASS', rows[1]['reason'])
        steady = judge.ftb_rows_from_verdict(self.ftb_verdict(key='FAIL', key_window='ftbSteady'), 'p', problems)
        self.assertEqual(steady[1]['status'], 'FAIL')
        outside = judge.ftb_rows_from_verdict(self.ftb_verdict(key='FAIL', key_window='outside'), 'p', problems)
        self.assertEqual(outside[1]['status'], 'NOT JUDGED')

    def test_ndi_flag_gates_and_capture_jitter_is_in_the_summary(self):
        self.assertIn('ndiHealthyThroughout', judge.GATING_FLAGS)
        self.assertEqual(judge.throughout_failures(dict(FLAGS_TRUE, ndiHealthyThroughout=False)), ['ndiHealthyThroughout'])
        rows = ndi_rows(range(100, 166))
        rows[20]['timestamp'] += 40_000   # one 20.7 ms step
        facts = judge.capture_facts(ndi_summary(rows), rows)
        self.assertEqual((facts['frames'], facts['droppedVideoFrames']), (66, 0))
        self.assertAlmostEqual(facts['maxStepMs'], 20.667, places=2)
        offsets = {'NDI Program': {'maxDeviationMs': 0.4, 'span': [-3.258333, 7.325], 'frames': 635, 'worstFrame': 300},
                   'Program recording': {'maxDeviationMs': 0.0, 'frames': 120, 'fitted': 'its first 120 frames'}}
        verdict = judge.aggregate([], {'supplementary': {'graphicsFtb': {'captures': {'NDI Program': facts}, 'clockOffsets': offsets}}})
        text = judge.summary_text(verdict)
        self.assertRegex(text, r'NDI Program capture\s+frames=66 dropped=0 maxStepMs=20\.66')
        self.assertRegex(text, r'NDI Program frame clock\s+fitted over -3\.258\.\.7\.325 s \(635 frames\) maxDeviationMs=0\.4 worst at frame 300')
        self.assertRegex(text, r'Program recording frame clock\s+its first 120 frames \(120 frames\) maxDeviationMs=0\.0')


# ---------------------------------------------------------------- synthetic evidence

FREQUENCY, START = 10_000_000, 50_000_000
END = START + FREQUENCY + FREQUENCY // 60 * 2
WEBCAM = 'capture:f4978a7f6d614c0d'
PROGRAM_SOURCES = [WEBCAM, 'capture:screen:0']


def paint(identity, width=1920, height=1080, picture=128):
    """One yuv420p frame carrying the QA identity bands decode_rows reads."""
    luma = bytearray([picture]) * (width * height)
    cell = (width // 36) & ~1
    for index in range(36):
        bit = True if index in (0, 35) else False if index in (1, 34) else bool(identity >> (index - 2) & 1)
        top, bottom = (235, 16) if bit else (16, 235)
        for y in range(0, 32):   # the core's band height (paintDeliveryCounter)
            luma[y * width + index * cell:y * width + (index + 1) * cell] = bytes([top]) * cell
        for y in range(height - 32, height):
            luma[y * width + index * cell:y * width + (index + 1) * cell] = bytes([bottom]) * cell
    return bytes(luma) + bytes([128]) * (width * height // 2)


def encode(path, identities, container_args=(), picture=lambda identity: 128, lossless=False):
    quality = ('-qp', '0') if lossless else ('-crf', '12')   # lossless: no ringing next to the counter bands
    process = subprocess.Popen(['ffmpeg', '-v', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'yuv420p', '-s', '1920x1080',
                                '-r', '60', '-i', 'pipe:0', '-c:v', 'libx264', '-preset', 'ultrafast', *quality,
                                '-pix_fmt', 'yuv420p', *container_args, str(path)], stdin=subprocess.PIPE)
    for identity in identities:
        process.stdin.write(paint(identity, picture=picture(identity)))
    process.stdin.close()
    if process.wait(timeout=120):
        raise RuntimeError('ffmpeg encode failed')


def write_trace(path, source, frames):
    epoch = 777
    tag = iso.source_tag(source, epoch)
    events = [iso.EVENT.pack(epoch, tag, 5, -1, frame, START + 100 + i * (FREQUENCY // 60), 1 + i,
                             1920 << 32 | 1080, 11, 0) for i, frame in enumerate(frames)]
    header = iso.HEADER.pack(b'CVTRACE1', 1, iso.EVENT.size, FREQUENCY, epoch, len(events), 0, 0, 1,
                             START - 1000, START + 3 * FREQUENCY)
    path.write_bytes(header + b''.join(events))


def camera_lines(drop=None, points=None, luma=None):
    """camera-pixel-receiver-v1 NDJSON rows: one sample per 16.667 ms, identity 99
    just before the interval, 100.. inside it, brackets past the end. With points,
    the --picture-points form: the header lists them and each sample carries
    pictureLuma (luma(identity) gives one byte per point)."""
    start_us = START * 1_000_000 // FREQUENCY
    header = {'schema': 'camera-pixel-receiver-v1', 'receiverMode': 'os-camera', 'width': 1920, 'height': 1080,
              'fpsNumerator': 60, 'fpsDenominator': 1, 'startUnixUs': 1_700_000_000_000_000}
    if points is not None:
        header['picturePoints'] = [list(p) for p in points]
    rows = [header]
    count = 0
    for i in range(66):
        if drop is not None and 99 + i == drop:
            continue
        count += 1
        row = {'sample': count, 'arrivalUs': 1_000 + i * 16_667, 'pts100ns': 10 + i * 166_667,
               'arrivalHostUs': start_us - 10_000 + i * 16_667, 'identity': 99 + i}
        if points is not None:
            row['pictureLuma'] = bytes(luma(99 + i)).hex()
        rows.append(row)
    rows.append({'complete': True, 'samples': count, 'frameFailures': 0})
    return rows


def write_camera(directory, drop=None, points=None, luma=None):
    directory.mkdir()
    lines = [json.dumps(row) for row in camera_lines(drop, points, luma)]
    (directory / 'receiver.ndjson').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    (directory / 'result.json').write_text(json.dumps({'exitCode': 0}), encoding='utf-8')


def admission(source_id, ok=True):
    return {'sourceId': source_id, 'state': 'ready' if ok else 'stale', 'actualEpoch': 1, 'requestedEpoch': 1,
            'actualFrameId': 9, 'requestedFrameId': 9, 'actualCapture100ns': 5, 'requestedCapture100ns': 5}


def write_samples(path, admissions_ok=True):
    rows = []
    for i, qpc in enumerate(range(START, END + 1, FREQUENCY // 2)):
        rows.append(json.dumps({'utc': f'2026-10-23T00:00:0{i}Z', 'qpc': str(qpc), 'snapshot': {
            'programFrame': {'health': 'live', 'videoSources': [{'sourceId': s} for s in PROGRAM_SOURCES]},
            'programSourceAdmission': {'version': 1, 'sources': [admission(PROGRAM_SOURCES[0], admissions_ok or i != 1),
                                                                 admission(PROGRAM_SOURCES[1])]}}}))
    path.write_text('\n'.join(rows) + '\n', encoding='utf-8')


@unittest.skipUnless(shutil.which('ffmpeg') and shutil.which('ffprobe') and shutil.which('node'), 'ffmpeg/ffprobe/node not on PATH')
class EndToEndOffline(unittest.TestCase):
    """run() over synthetic evidence through the real judges."""

    def evidence(self, root, identities, camera=True, flags=None, admissions_ok=True, camera_drop=None, extra_measurement=None, iso_as_string=False,
                 picture=lambda identity: 128, camera_points=None, camera_luma=None):
        recordings = root / 'recordings'
        recordings.mkdir()
        lossless = picture(0) != 128 or any(picture(i) != 128 for i in identities)
        encode(recordings / 'Program.mp4', identities, picture=picture, lossless=lossless)
        encode(recordings / 'ISO-01.mp4', identities)
        encode(root / 'stream-received.ts', identities, ('-f', 'mpegts'), picture=picture, lossless=lossless)
        write_trace(root / 'arrival-trace.bin', WEBCAM, list(range(100, 160)))
        write_samples(root / 'samples.ndjson', admissions_ok)
        if camera:
            write_camera(root / 'os-camera', camera_drop, camera_points, camera_luma)
            (root / 'camera-serving-identity.json').write_text('{}', encoding='utf-8')
        (root / 'drill.json').write_text(json.dumps({
            'seconds': 1, 'workload': 'synthetic', 'programSourceIds': PROGRAM_SOURCES,
            'outputs': {'program': True, 'iso': WEBCAM if iso_as_string else [WEBCAM], 'stream': True, 'camera': camera},
            'tools': {'ffmpeg': 'ffmpeg', 'ffprobe': 'ffprobe', 'node': shutil.which('node')}, 'notes': []}), encoding='utf-8')
        (root / 'measurement.json').write_text(json.dumps({
            'start': {'qpc': str(START)}, 'end': {'qpc': str(END)}, 'qpcFrequency': FREQUENCY, 'minimumSeconds': 1,
            **(flags if flags is not None else FLAGS_TRUE), **(extra_measurement or {})}), encoding='utf-8')
        (root / 'finalized.json').write_text(json.dumps({
            'recording': {'lifecycle': {'finalized': True}, 'artifactPath': str(recordings / 'Program.mp4'),
                          'streams': [{'kind': 'program'}, {'kind': 'iso', 'sourceId': WEBCAM, 'path': str(recordings / 'ISO-01.mp4')}]},
            'deliveryEvidence': {'captureComplete': True}}), encoding='utf-8')

    def run_drill(self, identities=range(100, 166), **kwargs):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            self.evidence(root, identities, **kwargs)
            verdict = judge.run(root)
            return verdict, {row['output']: row for row in verdict['outputs']}

    def test_one_iso_written_as_a_bare_string_is_one_row_not_one_per_character(self):
        # 2026-10-25 shakeout: PowerShell unrolled the one-element ISO list, drill.json
        # carried a string, and the judge printed 'ISO c', 'ISO a', ... per character.
        verdict, rows = self.run_drill(iso_as_string=True)
        self.assertEqual([r['output'] for r in verdict['outputs'] if r['kind'] == 'iso'], ['ISO ' + WEBCAM], verdict)
        self.assertEqual(rows['ISO ' + WEBCAM]['status'], 'PASS')

    def test_clean_bounded_run_passes_every_output(self):
        verdict, rows = self.run_drill()
        self.assertEqual({k: v['status'] for k, v in rows.items()},
                         {'Program recording': 'PASS', 'ISO ' + WEBCAM: 'PASS', 'OS virtual camera': 'PASS', 'Stream': 'PASS'}, verdict)
        self.assertEqual(verdict['overall'], 'PASS')
        program = rows['Program recording']
        self.assertEqual((program['expected'], program['decoded'], program['missing'], program['repeated']), (62, 62, 0, 0))
        iso_row = rows['ISO ' + WEBCAM]
        self.assertEqual((iso_row['expected'], iso_row['decoded'], iso_row['missing'], iso_row['repeated']), (60, 60, 0, 0))
        self.assertNotEqual(verdict['supplementary'].get('programGpuDeadlines'), 'PASS')  # synthetic V1 trace proves no deadlines

    def test_one_dropped_frame_fails_program_iso_and_stream(self):
        verdict, rows = self.run_drill([i for i in range(100, 166) if i != 130])
        self.assertEqual(verdict['overall'], 'FAIL')
        for name in ('Program recording', 'ISO ' + WEBCAM, 'Stream'):
            self.assertEqual(rows[name]['status'], 'FAIL', rows[name])
            self.assertEqual(rows[name]['missing'], 1, rows[name])
        self.assertEqual(rows['OS virtual camera']['status'], 'PASS')

    def test_camera_gap_fails_the_camera(self):
        verdict, rows = self.run_drill(camera_drop=120)
        self.assertEqual(rows['OS virtual camera']['status'], 'FAIL')
        self.assertEqual(rows['OS virtual camera']['missing'], 1)
        self.assertEqual(verdict['overall'], 'FAIL')

    def test_camera_skipped_means_unbounded_never_pass(self):
        verdict, rows = self.run_drill(camera=False)
        self.assertEqual(rows['Program recording']['status'], 'UNBOUNDED')
        self.assertEqual(rows['Stream']['status'], 'UNBOUNDED')
        self.assertEqual(rows['ISO ' + WEBCAM]['status'], 'PASS')
        self.assertEqual(verdict['skipped'], ['OS virtual camera'])
        self.assertEqual(verdict['overall'], 'NOT JUDGED')

    def test_false_throughout_flag_fails_a_clean_run(self):
        verdict, _ = self.run_drill(flags=dict(FLAGS_TRUE, sourceProgressThroughout=False))
        self.assertEqual(verdict['overall'], 'FAIL')
        self.assertEqual(verdict['throughoutFailures'], ['sourceProgressThroughout'])

    def test_missing_throughout_flags_fail(self):
        verdict, _ = self.run_drill(flags={})
        self.assertEqual(verdict['overall'], 'FAIL')
        self.assertIn('remotes1080Throughout (not recorded)', verdict['throughoutFailures'])
        self.assertIn('programEncoderHardwareThroughout (not recorded)', verdict['throughoutFailures'])
        self.assertNotIn('hardwareEncodersThroughout (not recorded)', verdict['throughoutFailures'])

    def test_software_iso_placement_alone_does_not_fail_a_clean_run(self):
        verdict, rows = self.run_drill(flags=dict(FLAGS_TRUE, hardwareEncodersThroughout=False),
                                       extra_measurement={'encoderCost': {'software': {WEBCAM: {'isoIndex': 1, 'meanVideoWorkUs': 9400}}}})
        self.assertEqual(verdict['overall'], 'PASS', verdict)
        self.assertEqual(verdict['throughoutFailures'], [])
        self.assertEqual(rows['ISO ' + WEBCAM]['encoder'], 'software')
        self.assertTrue(any('on software encoder' in n for n in verdict['notes']), verdict['notes'])
        self.assertEqual(verdict['schema'], 'outputs-drill-verdict-v3')

    def test_software_iso_with_missing_identity_still_fails(self):
        verdict, rows = self.run_drill([i for i in range(100, 166) if i != 130],
                                       flags=dict(FLAGS_TRUE, hardwareEncodersThroughout=False),
                                       extra_measurement={'encoderPlacement': {WEBCAM: {'paths': ['software'], 'changed': False}}})
        self.assertEqual(rows['ISO ' + WEBCAM]['status'], 'FAIL')
        self.assertEqual(rows['ISO ' + WEBCAM]['encoder'], 'software')
        self.assertEqual(verdict['overall'], 'FAIL')

    def test_program_on_software_encoder_fails_a_clean_run(self):
        # Owner ruling D8: Program on the software encoder stays a FAIL for RC.
        verdict, _ = self.run_drill(flags=dict(FLAGS_TRUE, hardwareEncodersThroughout=False, programEncoderHardwareThroughout=False))
        self.assertEqual(verdict['overall'], 'FAIL')
        self.assertEqual(verdict['throughoutFailures'], ['programEncoderHardwareThroughout'])

    def test_unadmitted_program_source_fails_program(self):
        verdict, rows = self.run_drill(admissions_ok=False)
        self.assertEqual(rows['Program recording']['status'], 'FAIL')
        self.assertIn('admissions not verified', rows['Program recording']['reason'])
        self.assertEqual(verdict['overall'], 'FAIL')

    def test_collection_failure_file_marks_everything_not_judged(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            (root / 'drill.json').write_text(json.dumps({
                'seconds': 60, 'workload': 'w', 'outputs': {'program': True, 'iso': ['zoom:1'], 'stream': True, 'camera': True},
                'tools': {}, 'notes': []}), encoding='utf-8')
            (root / 'collection-failure.json').write_text(json.dumps({'error': 'Native core restarted'}), encoding='utf-8')
            verdict = judge.run(root)
            self.assertEqual(verdict['overall'], 'FAIL')
            self.assertEqual([row['status'] for row in verdict['outputs']], ['NOT JUDGED'] * 4)


# Synthetic -GraphicsFtb evidence on a 60 fps frame clock: the title is on for
# frames 105..115, Fade to black is steady for frames 120..139 (identities are
# frame numbers, so timeline second = identity / 60).
FTB_BOX = {'x': 96, 'y': 920, 'width': 1080, 'height': 96}
FTB_BLACK = set(range(120, 140))
FTB_ON = set(range(105, 116))


def ftb_intervals():
    return {'schema': 'graphics-ftb-intervals-v1', 'fps': 60,
            'ftbSteady': [{'start': 119.5 / 60, 'end': 139.5 / 60}],
            'graphicOn': [{'start': 104.5 / 60, 'end': 115.5 / 60, 'bounds': FTB_BOX}],
            'edges': [{'at': 104.5 / 60, 'kind': 'show'}, {'at': 115.5 / 60, 'kind': 'hide'},
                      {'at': 116.5 / 60, 'kind': 'ftbOn'}, {'at': 139.5 / 60, 'kind': 'ftbOff'}],
            'transitions': [], 'offsets': {}, 'outputs': [], 'planProblems': []}


def write_ndi_capture(folder, source, rows, box=None):
    folder.mkdir(exist_ok=True)
    (folder / f'{source}.ndjson').write_text(''.join(json.dumps(r) + '\n' for r in rows), encoding='utf-8')
    (folder / f'{source}.receive.json').write_text(json.dumps(ndi_summary(rows, box=box)), encoding='utf-8')


# The vcam's sample set (coordinator ruling, Task 6.5 fix round 0): 64 points in
# the title's box (16 x 4) and 4 outside it, above the bottom counter rows.
VCAM_POINTS = [(FTB_BOX['x'] + 30 + 66 * c, FTB_BOX['y'] + 12 + 24 * r) for r in range(4) for c in range(16)] + \
              [(100, 100), (1800, 100), (960, 540), (1800, 700)]


def vcam_picture(identity):
    """Delivered luma per point: black under FTB, the graphic (60) in the box while it is on, picture (128) elsewhere."""
    if identity in FTB_BLACK:
        return [16] * len(VCAM_POINTS)
    return [60 if (identity in FTB_ON and i < 64) else 128 for i in range(len(VCAM_POINTS))]


class VcamSampled(unittest.TestCase):
    """vcam_sampled_verdict: Fade to black on the virtual camera from sampled points (SAMPLED)."""

    ftb = judge.load_module('graphics_ftb_verdict_test', 'graphics-ftb-verdict.py')

    def verdict(self, luma=vcam_picture, drop=None, points=VCAM_POINTS, declared=None):
        rows = camera_lines(drop, points, luma)
        sampling = {'box': FTB_BOX, 'points': [list(p) for p in (declared or points)]}
        return judge.vcam_sampled_row(judge.vcam_sampled_verdict(rows, sampling, ftb_intervals(), 60, self.ftb), 'p')

    def test_clean_samples_pass_and_say_sampled(self):
        row = self.verdict()
        self.assertEqual(row['status'], 'PASS', row)
        self.assertEqual(row['reason'], 'vcam: SAMPLED (68 points, 64 in graphic box), not full-frame')
        self.assertEqual(row['decoded'], 20)   # FTB-steady frames judged
        self.assertEqual(row['sampled'], {'points': 68, 'inBox': 64})

    def test_a_leak_inside_the_box_fails(self):
        leak = lambda identity: [200 if identity == 130 and i == 5 else v for i, v in enumerate(vcam_picture(identity))]
        row = self.verdict(leak)
        self.assertEqual(row['status'], 'FAIL', row)
        self.assertIn('first at frame 130', row['reason'])
        self.assertIn('in the graphic box Y=200 > 18', row['reason'])
        self.assertTrue(row['reason'].startswith('vcam: SAMPLED (68 points, 64 in graphic box), not full-frame; '))
        edge = lambda identity: [19 if identity == 125 and i == 66 else v for i, v in enumerate(vcam_picture(identity))]
        self.assertEqual(self.verdict(edge)['status'], 'FAIL')   # Y 19 outside the box: one over the limit

    def test_a_blind_sampler_is_not_judged(self):
        blind = lambda identity: [16 if (identity in FTB_BLACK or i < 64) else 128 for i in range(len(VCAM_POINTS))]
        row = self.verdict(blind)
        self.assertEqual(row['status'], 'NOT JUDGED', row)
        self.assertIn('blind to the graphic cannot pass', row['reason'])

    def test_a_gap_is_not_judged(self):
        row = self.verdict(drop=125)
        self.assertEqual(row['status'], 'NOT JUDGED', row)
        self.assertIn('1 frame(s) missing', row['reason'])

    def test_too_few_box_samples_or_other_points_are_not_judged(self):
        few = VCAM_POINTS[1:]
        row = self.verdict(lambda identity: vcam_picture(identity)[1:], points=few)
        self.assertEqual(row['status'], 'NOT JUDGED')
        self.assertIn('only 63 samples in the graphic box', row['reason'])
        other = self.verdict(declared=VCAM_POINTS[:-1] + [(10, 900)])
        self.assertEqual(other['status'], 'NOT JUDGED')
        self.assertIn('other points', other['reason'])


@unittest.skipUnless(shutil.which('ffmpeg') and shutil.which('ffprobe') and shutil.which('node'), 'ffmpeg/ffprobe/node not on PATH')
class GraphicsFtbEndToEnd(unittest.TestCase):
    """run() of a -GraphicsFtb drill: NDI Program identity plus every output's FTB row
    from the real graphics-ftb-verdict.py, each output placed by its own QA counter."""

    def run_ftb(self, camera=False, recording_picture=None, key_on=FTB_ON, intervals=None, vcam_luma=None,
                ndi_identities=range(100, 166), late=None, drift_ppm=0.0, sent_late=None, key_timecode_shift_ms=0.0):
        black = lambda identity: 16 if identity in FTB_BLACK else 128
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            EndToEndOffline.evidence(self, root, range(100, 166), camera=camera, picture=recording_picture or black,
                                     camera_points=VCAM_POINTS, camera_luma=vcam_luma or vcam_picture)
            drill = json.loads((root / 'drill.json').read_text(encoding='utf-8'))
            drill['outputs']['ndi'] = True
            drill['graphicsFtb'] = {'enabled': True}
            (root / 'drill.json').write_text(json.dumps(drill), encoding='utf-8')
            (root / 'graphics').mkdir()
            (root / 'graphics' / 'intervals.json').write_text(json.dumps(intervals or ftb_intervals()), encoding='utf-8')
            (root / 'graphics' / 'vcam-sampling.json').write_text(json.dumps(
                {'box': FTB_BOX, 'points': [list(p) for p in VCAM_POINTS]}), encoding='utf-8')
            ndi = root / 'ndi'
            (root / 'graphics' / 'captures.json').write_text(json.dumps(
                {'folder': str(ndi), 'program': 'HOST (Program)', 'key': 'HOST (Program Graphics)'}), encoding='utf-8')
            write_ndi_capture(ndi, 'HOST (Program)', ndi_rows(ndi_identities, black=FTB_BLACK, late=late, drift_ppm=drift_ppm,
                                                              sent_late=sent_late))
            write_ndi_capture(ndi, 'HOST (Program Graphics)', ndi_rows(ndi_identities, key=True, on=key_on, late=late,
                                                                      drift_ppm=drift_ppm, sent_late=sent_late,
                                                                      timecode_shift_ms=key_timecode_shift_ms), FTB_BOX)
            verdict = judge.run(root)
            return verdict, {row['output']: row for row in verdict['outputs']}

    def test_graphic_and_ftb_pass_on_every_output_it_can_capture(self):
        verdict, rows = self.run_ftb()
        for name in ('NDI Program', 'FTB Program recording', 'FTB Stream', 'FTB NDI Program', 'FTB NDI key'):
            self.assertEqual(rows[name]['status'], 'PASS', (name, rows[name]))
        self.assertEqual(rows['FTB Program recording']['decoded'], 20)   # frames judged under black
        self.assertEqual(rows['NDI Program']['expected'], 66)
        offsets = verdict['supplementary']['graphicsFtb']['clockOffsets']
        self.assertEqual(sorted(offsets), ['NDI Program', 'Program recording', 'Stream'])
        self.assertIn('NDI key capture', judge.summary_text(verdict))
        self.assertEqual(verdict['overall'], 'NOT JUDGED')   # no OS camera: Program and stream are UNBOUNDED

    def test_with_the_camera_a_sampled_vcam_pass_counts_toward_overall_pass(self):
        verdict, rows = self.run_ftb(camera=True)
        vcam = rows['FTB OS virtual camera']
        self.assertEqual(vcam['status'], 'PASS', vcam)
        self.assertTrue(vcam['reason'].startswith('vcam: SAMPLED (68 points, 64 in graphic box), not full-frame'), vcam)
        self.assertEqual(rows['Program recording']['status'], 'PASS')
        self.assertEqual(verdict['overall'], 'PASS', verdict)
        self.assertRegex(judge.summary_text(verdict), r'FTB OS virtual camera\s+PASS.*vcam: SAMPLED \(68 points, 64 in graphic box\), not full-frame')

    def test_a_vcam_leak_inside_the_box_fails_overall(self):
        leak = lambda identity: [200 if identity == 130 and i == 5 else v for i, v in enumerate(vcam_picture(identity))]
        verdict, rows = self.run_ftb(camera=True, vcam_luma=leak)
        self.assertEqual(rows['FTB OS virtual camera']['status'], 'FAIL', rows['FTB OS virtual camera'])
        self.assertIn('in the graphic box', rows['FTB OS virtual camera']['reason'])
        self.assertEqual(verdict['overall'], 'FAIL')

    def test_a_graphic_over_black_in_the_recording_fails_overall(self):
        picture = lambda identity: 16 if identity in FTB_BLACK and identity != 130 else 128
        verdict, rows = self.run_ftb(camera=True, recording_picture=picture)
        self.assertEqual(rows['FTB Program recording']['status'], 'FAIL', rows['FTB Program recording'])
        self.assertIn('frame 30', rows['FTB Program recording']['reason'])   # identity 130 is the file's frame 30
        self.assertEqual(verdict['overall'], 'FAIL')

    def test_a_stall_outside_the_timeline_span_leaves_every_ndi_row_judged(self):
        # A long capture (120 s) with one 20 ms sender stall at frame 3000 (50 s), far outside the fitted span.
        verdict, rows = self.run_ftb(ndi_identities=range(100, 100 + 60 * 120), late={3000: 20})
        for name in ('FTB NDI Program', 'FTB NDI key', 'NDI Program'):
            self.assertEqual(rows[name]['status'], 'PASS', (name, rows[name]))
        fit = verdict['supplementary']['graphicsFtb']['clockOffsets']['NDI Program']
        self.assertLess(fit['maxDeviationMs'], 0.01)
        self.assertRegex(judge.summary_text(verdict), r'NDI Program frame clock\s+fitted over -3\.258\.\.7\.325 s')

    def test_a_stall_inside_the_timeline_span_holds_the_ftb_rows_naming_the_frame(self):
        verdict, rows = self.run_ftb(ndi_identities=range(100, 100 + 60 * 120), late={125: 20})
        for name in ('FTB NDI Program', 'FTB NDI key'):
            self.assertEqual(rows[name]['status'], 'NOT JUDGED', (name, rows[name]))
            self.assertIn('20.0 ms at frame 125', rows[name]['reason'])
        self.assertEqual(rows['NDI Program']['status'], 'PASS', rows['NDI Program'])   # identities need no clock fit
        self.assertEqual(rows['FTB Program recording']['status'], 'PASS')

    def test_frames_sent_late_after_a_stall_leave_every_ndi_row_judged(self):
        # #1689: the forced-stall drill's 4K switch, inside the span: frames SENT up to 66.5 ms
        # late, stamped with their own frame time. Placed by timecode, every NDI row is judged.
        verdict, rows = self.run_ftb(ndi_identities=range(100, 100 + 60 * 120), sent_late={125: 66.5, 126: 50, 127: 33})
        for name in ('FTB NDI Program', 'FTB NDI key', 'NDI Program'):
            self.assertEqual(rows[name]['status'], 'PASS', (name, rows[name]))

    def test_a_key_not_stamped_with_its_fill_frames_is_not_judged(self):
        verdict, rows = self.run_ftb(key_timecode_shift_ms=3)
        self.assertEqual(rows['FTB NDI key']['status'], 'NOT JUDGED', rows['FTB NDI key'])
        self.assertIn('not NDI Program frame times', rows['FTB NDI key']['reason'])
        self.assertEqual(rows['FTB NDI Program']['status'], 'PASS', rows['FTB NDI Program'])

    def test_a_drifting_sender_clock_leaves_the_ftb_rows_judged(self):
        # 5 ppm over a 2000 s capture: 10 ms end to end, 0.04 ms across the fitted span.
        verdict, rows = self.run_ftb(ndi_identities=range(100, 100 + 60 * 2000), drift_ppm=5.0)
        for name in ('FTB NDI Program', 'FTB NDI key', 'NDI Program'):
            self.assertEqual(rows[name]['status'], 'PASS', (name, rows[name]))

    def test_an_exit_over_the_drill_cap_holds_only_the_key_and_a_real_defect_still_fails(self):
        # Review of #1703: a 3000 ms published exit is a Hide plan problem (the drill never passes it
        # on): the key row is NOT JUDGED, and every other FTB row is still judged, so a real defect
        # elsewhere (a graphic over black in the recording) still FAILS the run.
        doc = ftb_intervals()
        doc['planProblems'] = ['Hide: published exit 3000 ms exceeds the 2 s drill cap']
        picture = lambda identity: 16 if identity in FTB_BLACK and identity != 130 else 128
        verdict, rows = self.run_ftb(intervals=doc, recording_picture=picture)
        self.assertEqual(rows['FTB NDI key']['status'], 'NOT JUDGED', rows['FTB NDI key'])
        self.assertIn('published exit 3000 ms', rows['FTB NDI key']['reason'])
        self.assertEqual(rows['FTB Program recording']['status'], 'FAIL', rows['FTB Program recording'])
        self.assertEqual(rows['FTB NDI Program']['status'], 'PASS', rows['FTB NDI Program'])
        self.assertEqual(verdict['overall'], 'FAIL')

    def test_a_key_left_on_after_hide_fails_the_key(self):
        verdict, rows = self.run_ftb(key_on=FTB_ON | {117})
        self.assertEqual(rows['FTB NDI key']['status'], 'FAIL', rows['FTB NDI key'])

    def test_missing_intervals_mean_every_ftb_row_is_not_judged(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            EndToEndOffline.evidence(self, root, range(100, 166), camera=False)
            drill = json.loads((root / 'drill.json').read_text(encoding='utf-8'))
            drill['graphicsFtb'] = {'enabled': True}
            (root / 'drill.json').write_text(json.dumps(drill), encoding='utf-8')
            rows = {row['output']: row for row in judge.run(root)['outputs']}
            for name in ('NDI Program', 'FTB Program recording', 'FTB Stream', 'FTB NDI Program', 'FTB NDI key'):
                self.assertEqual(rows[name]['status'], 'NOT JUDGED', (name, rows[name]))


class CountedSwitchRepeats(unittest.TestCase):
    """#1674: a missed Program slot reaches every buffered output as a counted held repeat
    (programBuffer.heldDeliveries). A repeat passes only inside a switch window and only
    as many as were counted there."""

    @staticmethod
    def switch(lo, hi, held_before, held_after):
        return {'before': {'programFrame': {'number': lo}, 'programBuffer': {'heldDeliveries': held_before}},
                'after': {'programFrame': {'number': hi}, 'programBuffer': {'heldDeliveries': held_after}}}

    @staticmethod
    def verdict(identities, **extra):
        repeated = sum(1 for a, b in zip(identities, identities[1:]) if a == b)
        missing = sum(b - a - 1 for a, b in zip(identities, identities[1:]) if b > a + 1)
        base = {'schema': 'recording-pixel-verdict-v1', 'samples': len(identities), 'firstIdentity': identities[0],
                'lastIdentity': identities[-1], 'identityRangeComplete': True, 'invalid': 0, 'repeated': repeated,
                'missing': missing, 'reordered': 0, 'rangeViolations': 0, 'layoutFlips': 0, 'decoderComplete': True,
                'decoderErrors': '', 'minimumSeconds': 0, 'recordedPixelContinuityPassed': repeated == 0 and missing == 0}
        base.update(extra)
        return base

    def windows(self, *switches):
        return judge.switch_held_deliveries(list(switches))

    # A held repeat stands in for its slot's own identity: 200 held twice replaces 201, 202.
    HELD_TWICE = list(range(100, 201)) + [200, 200] + list(range(203, 300))

    def test_counted_repeats_inside_the_window_pass(self):
        ids = self.HELD_TWICE
        verdict = judge.apply_counted_repeats(self.verdict(ids), ids, self.windows(self.switch(190, 250, 0, 2)))
        self.assertEqual(verdict['repeated'], 0)
        self.assertEqual(verdict['missing'], 0)
        self.assertEqual(verdict['heldExcused'], 2)
        self.assertEqual(verdict['heldReplacedMissing'], 2)
        self.assertTrue(verdict['recordedPixelContinuityPassed'])
        row = judge.recording_row('Program recording', 'program', verdict, 'program.json', True)
        self.assertEqual(row['status'], 'PASS')
        self.assertIn('held=2', row['reason'])

    def test_an_uncounted_or_outside_repeat_fails(self):
        ids = self.HELD_TWICE
        for windows in (self.windows(self.switch(190, 250, 0, 1)), self.windows(self.switch(250, 290, 0, 2))):
            verdict = judge.apply_counted_repeats(self.verdict(ids), ids, windows)
            self.assertEqual(verdict['repeated'], 2)
            self.assertEqual(judge.recording_row('Program recording', 'program', verdict, 'p.json', True)['status'], 'FAIL')

    def test_a_hole_beside_a_counted_repeat_is_never_excused(self):
        # The drill-2 seam defect: one repeat, two missing identities.
        ids = list(range(100, 201)) + [200] + list(range(203, 300))
        verdict = judge.apply_counted_repeats(self.verdict(ids), ids, self.windows(self.switch(190, 250, 0, 1)))
        self.assertEqual((verdict['repeated'], verdict['missing']), (1, 2))
        self.assertEqual(judge.recording_row('Program recording', 'program', verdict, 'p.json', True)['status'], 'FAIL')

    def test_a_hole_elsewhere_is_never_excused(self):
        ids = list(range(100, 201)) + [200, 200] + list(range(203, 280)) + list(range(281, 300))
        verdict = judge.apply_counted_repeats(self.verdict(ids), ids, self.windows(self.switch(190, 250, 0, 2)))
        self.assertEqual((verdict['repeated'], verdict['missing']), (2, 3))

    def test_a_repeat_that_replaced_no_identity_is_not_a_held_repeat(self):
        ids = list(range(100, 201)) + [200] + list(range(201, 300))
        verdict = judge.apply_counted_repeats(self.verdict(ids), ids, self.windows(self.switch(190, 250, 0, 1)))
        self.assertEqual(verdict['repeated'], 1)

    def test_a_refused_excuse_names_the_anomaly(self):
        # A repeat outside every window: refused, the frame and identity named in the row.
        ids = self.HELD_TWICE
        verdict = judge.apply_counted_repeats(self.verdict(ids), ids, self.windows(self.switch(250, 290, 0, 2)))
        refused = verdict['holdExcuseRefused']
        self.assertEqual((refused['frame'], refused['identity']), (101, 200))
        self.assertIn('outside every live canvas switch window', refused['reason'])
        row = judge.recording_row('Program recording', 'program', verdict, 'p.json', True)
        self.assertEqual(row['status'], 'FAIL')
        self.assertIn('hold excuse refused: a repeat outside every live canvas switch window (frame=101, identity=200)', row['reason'])
        # More repeats than counted: the window and both counts are named.
        verdict = judge.apply_counted_repeats(self.verdict(ids), ids, self.windows(self.switch(190, 250, 0, 1)))
        self.assertEqual(verdict['holdExcuseRefused']['window'], '190..250')
        self.assertIn('window repeats 2 vs counted held deliveries 1', verdict['holdExcuseRefused']['reason'])
        # An invalid frame blocks the excuse; its decoded frame is named.
        ids = list(range(100, 201)) + [200, 200, None] + list(range(204, 300))
        verdict = judge.apply_counted_repeats(self.verdict([i for i in ids if i is not None], invalid=1), ids,
                                               self.windows(self.switch(190, 250, 0, 2)))
        self.assertEqual(verdict['holdExcuseRefused']['frame'], 103)
        self.assertIn('invalid=1', verdict['holdExcuseRefused']['reason'])
        # Nothing to excuse: no refusal recorded.
        clean = list(range(100, 300))
        self.assertNotIn('holdExcuseRefused', judge.apply_counted_repeats(self.verdict(clean), clean,
                                                                          self.windows(self.switch(190, 250, 0, 0))))

    def test_an_older_build_without_the_counter_is_not_excused(self):
        old = {'before': {'programFrame': {'number': 190}, 'programBuffer': {}},
               'after': {'programFrame': {'number': 250}, 'programBuffer': {}}}
        self.assertIsNone(judge.switch_held_deliveries([old]))
        ids = list(range(100, 201)) + [200] + list(range(202, 300))
        self.assertEqual(judge.apply_counted_repeats(self.verdict(ids), ids, None)['repeated'], 1)


class FormatChangeLoss(unittest.TestCase):
    """Owner ruling 2026-12-29 23:05: loss inside a live canvas change is accepted and named
    ("format change: N lost (accepted)"); it does not fail the row. Outside every window, or
    anything that is not loss (a black frame, a reorder), still fails."""

    switch = staticmethod(CountedSwitchRepeats.switch)
    verdict = staticmethod(CountedSwitchRepeats.verdict)

    def batch_shape(self):
        # 20261229-222020-v160batch at the 4K -> 1080 change: 12986 held 6 times, then 12989
        # (12987 and 12988 lost): more repeats than the identities they replace, refused as a hold.
        return list(range(12900, 12987)) + [12986] * 6 + list(range(12989, 13100))

    def test_the_batch_drills_canvas_change_loss_is_accepted_and_named(self):
        ids = self.batch_shape()
        switches = [self.switch(12948, 13124, 5, 11)]
        refused = judge.apply_counted_repeats(self.verdict(ids), ids, judge.switch_held_deliveries(switches))
        self.assertIn('holdExcuseRefused', refused)
        accepted = judge.accept_format_change_loss(refused, ids, switches)
        self.assertEqual((accepted['missing'], accepted['repeated']), (0, 0))
        self.assertEqual((accepted['formatChangeLost'], accepted['formatChangeRepeats']), (2, 6))
        self.assertIn('formatChangeExcuseRefused', accepted)
        row = judge.recording_row('Program recording', 'program', accepted, 'program.json', True)
        self.assertEqual(row['status'], 'PASS')
        self.assertIn('format change: 2 lost (accepted), 6 held', row['reason'])

    def test_loss_outside_every_canvas_change_still_fails(self):
        ids = self.batch_shape()
        switches = [self.switch(13050, 13090, 5, 11)]  # the window misses the loss
        verdict = judge.accept_format_change_loss(self.verdict(ids), ids, switches)
        self.assertEqual(verdict['missing'], 2)
        self.assertEqual(judge.recording_row('Program recording', 'program', verdict, 'program.json', True)['status'], 'FAIL')

    def test_a_black_frame_or_a_reorder_is_never_format_change_loss(self):
        ids = self.batch_shape()
        switches = [self.switch(12948, 13124, 5, 11)]
        for extra in ({'invalid': 1}, {'reordered': 1}):
            verdict = judge.accept_format_change_loss(self.verdict(ids, **extra), ids, switches)
            self.assertEqual(verdict['missing'], 2, extra)
            self.assertEqual(judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)['status'], 'FAIL')

    def test_a_clean_or_counted_verdict_is_left_alone(self):
        ids = list(range(100, 300))
        clean = self.verdict(ids)
        self.assertIs(judge.accept_format_change_loss(clean, ids, [self.switch(150, 250, 0, 0)]), clean)


class CountedCameraRepeats(unittest.TestCase):
    def test_a_counted_camera_repeat_passes_and_an_uncounted_one_fails(self):
        samples = [{'sample': i + 1, 'arrivalHostUs': 1000 + i, 'identity': ident}
                   for i, ident in enumerate(list(range(100, 201)) + [200] + list(range(202, 300)))]
        camera = {'samples': len(samples), 'repeated': 1, 'missing': 1, 'reordered': 0, 'invalid': 0,
                  'osCameraContinuityVerified': False, 'errors': ['Continuity failed: repeated=1, missing=1, reordered=0.']}
        windows = CountedSwitchRepeats.windows(None, CountedSwitchRepeats.switch(190, 250, 0, 1))
        passed = judge.apply_counted_camera_repeats(dict(camera), samples, 0, 10**9, windows)
        self.assertTrue(passed['osCameraContinuityVerified'])
        self.assertEqual(passed['repeated'], 0)
        uncounted = judge.switch_held_deliveries([CountedSwitchRepeats.switch(190, 250, 0, 0)])
        failed = judge.apply_counted_camera_repeats(dict(camera), samples, 0, 10**9, uncounted)
        self.assertFalse(failed['osCameraContinuityVerified'])


class NdiSenderJudge(unittest.TestCase):
    @staticmethod
    def row(qpc, sent, held, delivered, buffer_held, in_flight=0):
        # The delivered Program frame number is the delivery count; the sender has sent up to
        # `in_flight` frames fewer (0 = quiescent at this snapshot).
        return {'qpc': str(qpc), 'senders': [{'destination': 'ndi', 'framesSent': sent, 'programHeldFrames': held,
                                              'lastFrameNumber': delivered - in_flight}],
                'programBuffer': {'delivered': delivered, 'deliveredTotal': delivered, 'heldDeliveries': buffer_held},
                'snapshot': {'programFrame': {'frameNumber': delivered}}}

    def framed(self, rows, lead=(0, 0), tail=(0, 0)):
        """rows inside [10, 1000]; a lead-in snapshot before it and a tail snapshot after it,
        each with the given (sent gap, held gap) relative to the first / last row."""
        first, last = rows[0], rows[-1]
        base_sent = first['programBuffer']['deliveredTotal'] - first['senders'][0]['framesSent']
        base_held = first['programBuffer']['heldDeliveries'] - first['senders'][0]['programHeldFrames']
        def at(qpc, at_row, gaps):  # a settled snapshot: the first row's gaps plus `gaps`
            pb = at_row['programBuffer']
            return self.row(qpc, pb['deliveredTotal'] - base_sent - gaps[0], pb['heldDeliveries'] - base_held - gaps[1],
                            pb['deliveredTotal'], pb['heldDeliveries'])
        return [at(5, first, lead)] + rows + [at(1005, last, tail)]

    def test_one_send_per_delivery_and_every_held_counted_passes(self):
        v = judge.ndi_sender_verdict(self.framed([self.row(10, 100, 0, 500, 0), self.row(20, 700, 6, 1100, 6)]), 10, 1000)
        self.assertTrue(v['passed'])
        self.assertEqual(judge.ndi_sender_row(v, 'p')['status'], 'PASS')

    def test_a_missing_send_or_an_uncounted_hold_fails(self):
        for last, tail in ((self.row(20, 699, 6, 1100, 6), (1, 0)), (self.row(20, 700, 5, 1100, 6), (0, 1))):
            v = judge.ndi_sender_verdict(self.framed([self.row(10, 100, 0, 500, 0), last], tail=tail), 10, 1000)
            self.assertEqual(judge.ndi_sender_row(v, 'p')['status'], 'FAIL')

    def test_without_a_lead_in_or_a_tail_it_is_not_judged(self):
        rows = [self.row(10, 100, 0, 500, 0), self.row(20, 700, 6, 1100, 6)]
        for samples, words in ((rows + self.framed(rows)[-1:], 'before the measured start'),
                               (self.framed(rows)[:1] + rows, 'after the measured end')):
            v = judge.ndi_sender_verdict(samples, 10, 1000)
            self.assertIn(words, v['error'])
            self.assertEqual(judge.ndi_sender_row(v, 'p')['status'], 'NOT JUDGED')

    def window(self, first_qpc, first_delivered, floor, in_flight):
        """10 jittery snapshots: gap = floor + in_flight[i], quiescent where in_flight[i] == 0."""
        return [self.row(first_qpc + i, first_delivered + 30 * i - floor - f, 2 * i, first_delivered + 30 * i, 2 * i, f)
                for i, f in enumerate(in_flight)]

    def test_jittery_edge_windows_that_touch_their_floor_pass(self):
        # Re-review (a): real 10-sample lead-in and tail, jittering 0..2 in flight, each touching its floor.
        lead = self.window(0, 100, 0, [1, 2, 1, 0, 1, 2, 1, 1, 0, 2])
        rows = self.window(10, 400, 0, [1, 0, 2, 1, 1, 0, 1, 2, 0, 1])
        tail = self.window(1001, 1000, 0, [2, 1, 0, 1, 2, 1, 1, 0, 1, 2])
        v = judge.ndi_sender_verdict(lead + rows + tail, 10, 1000)
        self.assertEqual((v['missing'], v['uncountedHeld'], v['passed'], v['leadQuiescent'], v['tailQuiescent']), (0, 0, True, 2, 2))

    def test_a_snapshot_that_read_the_sender_a_frame_ahead_is_not_quiescent(self):
        # #1703 drill: the first tail snapshot read the sender one frame after programFrame
        # (lastFrameNumber 16636, programFrame 16635): its gap read 138 against a true 139. As a
        # floor that was "-1 missing"; it is not quiescent, so the floor is the true 139.
        lead = self.window(0, 5100, 139, [0, 1, 0, 0, 1, 0, 0, 1, 0, 0])
        rows = self.window(10, 9000, 139, [0, 1, 0, 1, 0, 0, 1, 0, 0, 1])
        tail = self.window(1001, 16636, 139, [0, 0, 0, 0, 0, 0, 0, 0, 0, 0])
        ahead = tail[0]
        ahead['senders'][0]['framesSent'] += 1                      # counted the frame programFrame had not reached
        ahead['senders'][0]['lastFrameNumber'] = ahead['snapshot']['programFrame']['frameNumber'] + 1
        v = judge.ndi_sender_verdict(lead + rows + tail, 10, 1000)
        self.assertEqual((v['missing'], v['passed'], v['tailQuiescent']), (0, True, 9), v)
        # With only the ahead snapshot in the tail there is no quiescent one: NOT JUDGED, never "-1 missing".
        v = judge.ndi_sender_verdict(lead + rows + [ahead], 10, 1000)
        self.assertIn('no quiescent ndi snapshot', v['error'])

    def test_a_lead_in_that_never_touches_its_floor_cannot_hide_a_loss(self):
        # Re-review (b): the lead-in sits at 1 in flight on all 10 samples (true floor 0) and one frame
        # is lost: the old floors read 1 -> 1, missing 0, PASS. No quiescent lead-in sample: NOT JUDGED.
        lead = self.window(0, 100, 0, [1] * 10)
        rows = self.window(10, 400, 0, [1, 0, 2, 1, 1, 0, 1, 2, 0, 1])
        tail = self.window(1001, 1000, 1, [0, 1, 0, 2, 1, 0, 1, 1, 0, 2])  # one frame lost: floor 1
        v = judge.ndi_sender_verdict(lead + rows + tail, 10, 1000)
        self.assertFalse(v.get('passed'), v)
        self.assertIn('no quiescent ndi snapshot', v['error'])
        self.assertIn('lead-in', v['error'])
        self.assertEqual(judge.ndi_sender_row(v, 'p')['status'], 'NOT JUDGED')
        # With one quiescent lead-in sample the true floor is read, and the loss FAILS.
        lead = self.window(0, 100, 0, [1, 1, 1, 1, 0, 1, 1, 1, 1, 1])
        v = judge.ndi_sender_verdict(lead + rows + tail, 10, 1000)
        self.assertEqual((v['missing'], v['passed']), (1, False))
        self.assertEqual(judge.ndi_sender_row(v, 'p')['status'], 'FAIL')

    def test_a_loss_late_in_the_interval_is_caught_for_sends_and_holds(self):
        # Review of #1693: the in-flight jitter's minimum in the last 10 snapshots falls at i=12;
        # a loss from i=13 on was invisible to a floor taken inside the interval. The tail floor sees it.
        jitter = [0, 1, 0, 2, 1, 0, 1, 0, 0, 1, 2, 1, 0, 1, 1, 0, 1, 0, 2, 1]
        for field in ('sent', 'held'):
            rows = []
            for i, j in enumerate(jitter):
                lost = 1 if i >= 13 else 0
                sent = 100 + 30 * i - j - (lost if field == 'sent' else 0)
                held = 2 * i - (lost if field == 'held' else 0)
                rows.append(self.row(10 + i, sent, held, 100 + 30 * i, 2 * i))
            tail = (1, 0) if field == 'sent' else (0, 1)
            v = judge.ndi_sender_verdict(self.framed(rows, lead=(0, 0), tail=tail), 10, 1000)
            key = 'missing' if field == 'sent' else 'uncountedHeld'
            self.assertEqual((v[key], v['passed']), (1, False), field)

    def test_a_frame_in_flight_at_a_snapshot_is_not_missing_but_a_lost_one_is(self):
        # #1689: up to 3 frames pending on the NDI worker; the gap jitters 0..2 at snapshots.
        jitter = [0, 1, 0, 2, 1, 0, 1, 0, 0, 1, 2, 1, 0, 1, 1, 0, 1, 0, 2, 1]
        rows = [self.row(10 + i, 100 + 30 * i - j, 0, 100 + 30 * i, 0) for i, j in enumerate(jitter)]
        v = judge.ndi_sender_verdict(self.framed(rows, lead=(0, 0), tail=(0, 0)), 10, 1000)
        self.assertNotEqual(v['framesSent'], v['delivered'])     # the old two-snapshot delta read "missing 1"
        self.assertEqual((v['missing'], v['passed'], v['inFlightMax']), (0, True, 2))
        self.assertEqual(judge.ndi_sender_row(v, 'p')['status'], 'PASS')
        lost = [self.row(10 + i, 100 + 30 * i - j - (1 if i >= 10 else 0), 0, 100 + 30 * i, 0) for i, j in enumerate(jitter)]
        v = judge.ndi_sender_verdict(self.framed(lost, lead=(0, 0), tail=(1, 0)), 10, 1000)
        self.assertEqual((v['missing'], v['passed']), (1, False))
        self.assertIn('1 missing', judge.ndi_sender_row(v, 'p')['reason'])

    def test_an_older_build_is_not_judged(self):
        old = [{'qpc': '10', 'senders': [{'destination': 'ndi', 'framesSent': 1}], 'programBuffer': {'delivered': 1}},
               {'qpc': '20', 'senders': [{'destination': 'ndi', 'framesSent': 2}], 'programBuffer': {'delivered': 2}}]
        self.assertEqual(judge.ndi_sender_row(judge.ndi_sender_verdict(old, 0, 100), 'p')['status'], 'NOT JUDGED')


class StreamStopNotes(unittest.TestCase):
    def test_a_clean_graceful_srt_stop_says_nothing(self):
        stop = {'stopped': True, 'senders': [{'destination': 'srt', 'lastStop': {
            'holdMs': 750, 'stopMs': 1310, 'drainTimedOut': False, 'queuedChunksDiscarded': 0, 'ffmpegTerminated': False}}]}
        self.assertEqual(judge.stream_stop_notes(stop, {'exitedAtEof': True, 'killed': False}), [])

    def test_a_cut_short_stop_is_said(self):
        # 20261229-170033-1718-repro1: holdMs=0 stopMs=4 at the core, invalid=1 at the sink.
        stop = {'stopped': True, 'senders': [{'destination': 'srt', 'lastStop': {
            'holdMs': 0, 'stopMs': 4, 'drainTimedOut': False, 'queuedChunksDiscarded': 0, 'ffmpegTerminated': False}}]}
        notes = judge.stream_stop_notes(stop, {'killed': True})
        self.assertEqual(len(notes), 2, notes)
        self.assertIn('held 0 ms', notes[0])
        self.assertIn('did not reach EOF', notes[1])
        self.assertIn('no stop record', judge.stream_stop_notes({'stopped': False, 'senders': []}, None)[0])
        self.assertEqual(judge.stream_stop_notes(None, None), [])  # an older drill recorded neither


class CountedSwitchHolds(unittest.TestCase):
    """#1612 + owner ruling #1038: at a live canvas switch the stream may hold the previous
    picture over Program frames the sender COUNTED; nothing else is excused."""

    @staticmethod
    def switch(lo, hi, held_before, held_after, absorbed_before=0, absorbed_after=0):
        return {'before': {'programFrame': {'number': lo}, 'senders': {'srt': {
                    'encoderHeldFrames': held_before, 'encoderAbsorbedFrames': absorbed_before}}},
                'after': {'programFrame': {'number': hi}, 'senders': {'srt': {
                    'encoderHeldFrames': held_after, 'encoderAbsorbedFrames': absorbed_after}}}}

    @staticmethod
    def verdict(identities, **extra):
        values = [i for i in identities if i is not None]
        missing = sum(b - a - 1 for a, b in zip(values, values[1:]) if b - a > 1)
        base = {'schema': 'recording-pixel-verdict-v1', 'samples': len(identities), 'firstIdentity': values[0],
                'lastIdentity': values[-1], 'requestedFirstIdentity': None, 'requestedLastIdentity': None,
                'identityRangeComplete': True, 'invalid': 0, 'repeated': 0, 'missing': missing, 'reordered': 0,
                'rangeViolations': 0, 'layoutFlips': 0, 'decoderComplete': True, 'decoderErrors': '',
                'minimumSeconds': 0, 'recordedPixelContinuityPassed': missing == 0}
        base.update(extra)
        return base

    def test_a_truncated_last_packet_refuses_the_excuse_and_says_so(self):
        # 20261229-170033-1718-repro1: counted holds, plus one invalid picture from the sink's
        # truncated last packet. All-or-nothing: refused, and the row names the frame.
        ids = list(range(100, 200)) + list(range(203, 300)) + [None]
        verdict = judge.apply_counted_switch_holds(self.verdict(ids, invalid=1), ids, [self.switch(190, 250, 0, 3)])
        self.assertEqual(verdict['missing'], 3)
        self.assertEqual(verdict['holdExcuseRefused']['frame'], len(ids) - 1)
        row = judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)
        self.assertEqual(row['status'], 'FAIL')
        self.assertIn(f'hold excuse refused: invalid=1: only counted repeats and misses are excused (frame={len(ids) - 1})',
                      row['reason'])
        # A miss outside the window: refused with the frame, identity and the one before it.
        ids = list(range(100, 200)) + list(range(203, 300))
        verdict = judge.apply_counted_switch_holds(self.verdict(ids), ids, [self.switch(250, 290, 0, 3)])
        self.assertEqual({k: verdict['holdExcuseRefused'][k] for k in ('frame', 'identity', 'after')},
                         {'frame': 100, 'identity': 203, 'after': 199})

    def test_a_counted_hold_inside_the_switch_window_passes(self):
        ids = list(range(100, 200)) + list(range(203, 300))  # 3 missing: 200, 201, 202
        verdict = judge.apply_counted_switch_holds(self.verdict(ids), ids, [self.switch(190, 250, 0, 3)])
        self.assertEqual(verdict['missing'], 0)
        self.assertEqual(verdict['heldExcused'], 3)
        row = judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)
        self.assertEqual(row['status'], 'PASS')
        self.assertIn('held=3', row['reason'])

    def test_the_same_count_outside_the_switch_window_fails(self):
        ids = list(range(100, 200)) + list(range(203, 300))
        verdict = judge.apply_counted_switch_holds(self.verdict(ids), ids, [self.switch(250, 290, 0, 3)])
        self.assertEqual(verdict['missing'], 3)
        self.assertEqual(judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)['status'], 'FAIL')

    def test_one_more_miss_than_counted_fails(self):
        ids = list(range(100, 200)) + list(range(204, 300))  # 4 missing, 3 counted
        verdict = judge.apply_counted_switch_holds(self.verdict(ids), ids, [self.switch(190, 250, 0, 3)])
        self.assertEqual(verdict['missing'], 4)
        self.assertEqual(judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)['status'], 'FAIL')

    def test_a_repeat_or_a_black_frame_is_never_excused(self):
        ids = list(range(100, 200)) + list(range(203, 300))
        for extra in ({'repeated': 1}, {'invalid': 1}):
            verdict = judge.apply_counted_switch_holds(self.verdict(ids, **extra), ids, [self.switch(190, 250, 0, 3)])
            self.assertEqual(verdict['missing'], 3, extra)
            self.assertEqual(judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)['status'], 'FAIL')

    def test_counted_holds_encoded_as_explicit_repeats_pass(self):
        # #1684: the encoder repeats 199 over the 3 held slots, then 203 follows.
        ids = list(range(100, 200)) + [199, 199, 199] + list(range(203, 300))
        verdict = judge.apply_counted_switch_holds(self.verdict(ids, repeated=3), ids, [self.switch(190, 250, 0, 3)])
        self.assertEqual(verdict['missing'], 0)
        self.assertEqual(verdict['repeated'], 0)
        self.assertEqual(verdict['heldRepeatsExcused'], 3)
        self.assertEqual(judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)['status'], 'PASS')

    def test_a_repeat_outside_the_window_or_not_matching_the_holds_fails(self):
        outside = list(range(100, 120)) + [119] + list(range(120, 200)) + list(range(203, 300))
        verdict = judge.apply_counted_switch_holds(self.verdict(outside, repeated=1), outside, [self.switch(190, 250, 0, 3)])
        self.assertEqual(verdict['repeated'], 1)
        short = list(range(100, 200)) + [199, 199] + list(range(203, 300))  # 2 repeats for 3 holds
        verdict = judge.apply_counted_switch_holds(self.verdict(short, repeated=2), short, [self.switch(190, 250, 0, 3)])
        self.assertEqual(verdict['missing'], 3)
        self.assertEqual(judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)['status'], 'FAIL')

    def test_a_duplicate_and_a_separate_drop_are_not_both_excused(self):
        # Review of #1690: a stray duplicate (195 twice) and a separate drop (211) in one window.
        # Counted as one hold and nothing absorbed, they must not pass as a hold.
        ids = list(range(100, 196)) + [195] + list(range(196, 211)) + list(range(212, 300))
        verdict = judge.apply_counted_switch_holds(self.verdict(ids, repeated=1), ids, [self.switch(190, 250, 0, 1)])
        self.assertEqual(verdict['missing'], 1)
        self.assertEqual(verdict['repeated'], 1)
        self.assertEqual(judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)['status'], 'FAIL')

    def test_a_counted_grid_move_forward_and_back_passes(self):
        # #1684 / #538: the grid moves forward one slot (195 repeated, nothing missing) and back
        # (211 absorbed): the sender counted 1 hold and 1 absorbed picture in the window.
        ids = list(range(100, 196)) + [195] + list(range(196, 211)) + list(range(212, 300))
        verdict = judge.apply_counted_switch_holds(self.verdict(ids, repeated=1), ids,
                                                   [self.switch(190, 250, 0, 1, absorbed_after=1)])
        self.assertEqual(verdict['missing'], 0)
        self.assertEqual(verdict['repeated'], 0)
        self.assertEqual(verdict['absorbedExcused'], 1)
        self.assertEqual(judge.recording_row('Stream', 'stream', verdict, 'stream.json', True)['status'], 'PASS')

    def test_two_switches_each_need_their_own_count(self):
        ids = list(range(100, 150)) + list(range(153, 250)) + list(range(253, 300))
        both = [self.switch(140, 170, 0, 3), self.switch(240, 270, 3, 6)]
        self.assertEqual(judge.apply_counted_switch_holds(self.verdict(ids), ids, both)['heldExcused'], 6)
        lopsided = [self.switch(140, 170, 0, 6), self.switch(240, 270, 6, 6)]
        self.assertEqual(judge.apply_counted_switch_holds(self.verdict(ids), ids, lopsided)['missing'], 6)


class RenderSizeRows(unittest.TestCase):
    """#1612: the mismatch configurations' render-size verdict."""

    def test_parse_size(self):
        self.assertEqual(judge.parse_size('3840x2160'), (3840, 2160))
        self.assertEqual(judge.parse_size(None), (1920, 1080))
        self.assertEqual(judge.parse_size('bad'), (1920, 1080))

    def test_render_size_row_passes_clean_evidence_and_fails_any_problem(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / 'render-sizes.json'
            self.assertEqual(judge.render_size_row(path)['status'], 'NOT JUDGED')
            path.write_text(json.dumps({'problems': []}), encoding='utf-8')
            self.assertEqual(judge.render_size_row(path)['status'], 'PASS')
            path.write_text(json.dumps({'problems': ['stream rtmp encoded no Program picture']}), encoding='utf-8')
            row = judge.render_size_row(path)
            self.assertEqual(row['status'], 'FAIL')
            self.assertIn('no Program picture', row['reason'])

if __name__ == '__main__':
    unittest.main()
