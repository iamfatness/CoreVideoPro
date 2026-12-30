"""Offline per-output, per-frame verdict for scripts/qa/outputs-drill.ps1 (#443).

Run after the live collection has stopped every output and the app has closed,
so decoding never competes with the workload. Adapted from the 2026-10-22
qualification harness (artifacts/qualification-1008-25/Finalize-DeclaredInterval.py),
which passed a 30-minute soak. The judging is NOT redesigned here: every output
is judged by the existing modules in scripts/qa/:

  Program recording, stream  -> recording-pixel-verdict.py  (Program QA counter)
  each ISO                   -> iso-pixel-verdict.py        (trace stage 11 arrivals)
  registered OS camera       -> camera-pixel-receiver.mjs   (independent receiver)
  NDI Program (-GraphicsFtb) -> the QA counter in each frame of the ndi-receive.py capture
  Fade to black (-GraphicsFtb) -> graphics-ftb-verdict.py on every output it can place on
                                the frame clock; the vcam from the OS receiver's sampled
                                points (SAMPLED, not full-frame; vcam_sampled_verdict)
  Program source admissions  -> program-source-admission-capture.mjs (gates Program)
  Program GPU deadlines      -> delivery-trace.py           (supplementary only)

The live collector's throughout-assertions (Program on the hardware encoder,
remotes at 1080p, source progress, Program admissions, stream health) arrive in
measurement.json; any false one fails the drill, as in Collect-Identity.ps1.

#935, owner ruling D8: ENCODER PLACEMENT OF AN ISO IS REPORTED, NEVER GATED. An
ISO on the software encoder is a note; its row PASSes or FAILs on frame identity
alone. Program on the software encoder stays a FAIL for RC
(programEncoderHardwareThroughout). hardwareEncodersThroughout (Program and every
ISO on hardware) is still recorded in measurement.json as a fact, and the
measured cost of each software ISO (encoderCost) becomes a note.

This file only orchestrates them and aggregates their results into
verdict.json and summary.txt. An output whose judge could not run is NOT JUDGED
with the reason; it is never PASS. Overall PASS requires every enabled output to
PASS (zero missing, repeated, reordered or invalid identities) inside an
interval bounded by the OS camera; without that bound Program and stream are
UNBOUNDED, never PASS.
"""
import argparse
import importlib.util
import json
import math
import pathlib
import statistics
import subprocess
import sys
import traceback
from fractions import Fraction

HERE = pathlib.Path(__file__).resolve().parent
PASS, FAIL, NOT_JUDGED = 'PASS', 'FAIL', 'NOT JUDGED'
# Clean identities over the whole file, but no declared interval bounded them
# (no OS camera). The reference refused to judge without bounds; this status
# reports the counts and can never make the overall verdict PASS.
UNBOUNDED = 'UNBOUNDED'
# Any of these false fails the run. hardwareEncodersThroughout is NOT here (#935, D8).
GATING_FLAGS = ('programEncoderHardwareThroughout', 'remotes1080Throughout', 'sourceProgressThroughout',
                'programSourcesAdmittedThroughout', 'streamHealthyThroughout', 'ndiHealthyThroughout')
# Absent from measurement.json = not recorded = FAIL. Named explicitly so that
# adding or removing a gating flag can never shift this list. The stream flag is
# only written when a stream was enabled; the NDI flag only with -GraphicsFtb,
# where it is required (GRAPHICS_FTB_REQUIRED_FLAGS).
REQUIRED_FLAGS = ('programEncoderHardwareThroughout', 'remotes1080Throughout', 'sourceProgressThroughout',
                  'programSourcesAdmittedThroughout')
GRAPHICS_FTB_REQUIRED_FLAGS = ('ndiHealthyThroughout',)
SCHEMA = 'outputs-drill-verdict-v3'
NDI_TICKS_PER_SECOND = 10_000_000
# #1689: NDI frames are placed by the timecode the sender stamps (the Program frame's
# media-clock time in UTC since #1688; the key carries its fill frame's), never by
# libNDI's send-time `timestamp`: a frame sent late after a stall sat 66-70 ms off the
# frame clock and the FTB NDI rows could not be judged.
NDI_FRAME_TIME = 'timecode'
# The vcam has no full-frame capture. Coordinator ruling (Task 6.5 fix round 0):
# its FTB row is judged from the receiver's --picture-points luma samples,
# labelled SAMPLED, and a SAMPLED PASS counts toward the overall PASS.
VCAM_FTB_REASON = ('no full-frame capture of the virtual camera exists: corevideo-shared-camera-receiver keeps only the '
                   'QA counter and its --picture-points samples, and this run has no sample set (graphics/vcam-sampling.json)')
VCAM_MIN_IN_BOX = 64
# Frames read to place a video file on the frame timeline from its QA counter.
OFFSET_PROBE_FRAMES = 120
OFFSET_MINIMUM_FRAMES = 30


def load_module(name, file):
    spec = importlib.util.spec_from_file_location(name, HERE / file)
    loaded = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(loaded)
    return loaded


# ---------------------------------------------------------------- pure rows

def not_judged(output, kind, reason, source_id=None):
    return {'output': output, 'kind': kind, 'sourceId': source_id, 'status': NOT_JUDGED,
            'expected': None, 'decoded': None, 'missing': None, 'repeated': None,
            'reordered': None, 'invalid': None, 'reason': reason, 'proof': None}


def parse_size(text, default=(1920, 1080)):
    """'3840x2160' -> (3840, 2160); anything else -> default."""
    try:
        width, height = (int(part) for part in str(text).lower().split('x'))
        return (width, height) if width > 0 and height > 0 else default
    except (TypeError, ValueError):
        return default


def render_size_row(evidence_path):
    """#1612: the drill's render-size evidence (render-sizes.json, written by outputs-drill.ps1 from
    the snapshots of the run): Program composed at the canvas, the stream encoded at its own render
    size, and no output reported a picture without Program. Any failure fails the run."""
    if not evidence_path.exists():
        return not_judged('Render sizes', 'render-sizes', 'render-sizes.json missing')
    facts = read_json(evidence_path)
    problems = list(facts.get('problems') or [])
    row = not_judged('Render sizes', 'render-sizes', None)
    row.update({'status': FAIL if problems else PASS, 'reason': '; '.join(problems) or None,
                'proof': str(evidence_path)})
    return row


STREAM_DESTINATIONS = ('rtmp', 'srt', 'hls')


def refuse_hold_excuse(verdict, reason, **where):
    """The all-or-nothing hold excuse was tried and refused: a copy of the verdict (counts
    unchanged, so the row still fails) that names the anomaly that blocked it. `where`
    locates it: frame (index of the decoded picture), identity, window."""
    refused = dict(verdict)
    refused['holdExcuseRefused'] = dict({'reason': reason}, **where)
    return refused


def hold_excuse_refusal_text(verdict):
    """One line for the row's reason, or None when no excuse was refused."""
    refused = verdict.get('holdExcuseRefused') if isinstance(verdict, dict) else None
    if not refused:
        return None
    where = ', '.join(f'{key}={value}' for key, value in refused.items() if key != 'reason')
    return 'hold excuse refused: ' + str(refused.get('reason')) + (f' ({where})' if where else '')


def first_invalid_frame(identities):
    return next((index for index, identity in enumerate(identities or []) if identity is None), None)


def apply_counted_switch_holds(verdict, identities, switches):
    """#1612 + owner ruling #1038 ("held frames pass when COUNTED"), applied to the stream
    at a live canvas switch (windows: Program frame numbers from just before the switch to
    3 s after it, canvas-switches.json). Two counted shapes, and only these, are excused:

    - #1684 encoder holds: the GPU encoder encodes each slot it got no new picture for as
      an explicit repeat of the previous picture, so a run of r repeats of p is followed by
      p + r + 1 (it stands in for exactly r missing identities; the run-shape check of
      apply_counted_repeats). Before #1684 the same hold was a jump of r with no repeat.
    - #1684 / #538 delivery-grid moves (coordinator decision 2026-12-28): a grid move
      forward is a repeat with NO missing identity after it (the slot had no new frame),
      and its move back is a missing identity with NO repeat before it (an absorbed
      picture, so the A/V offset returns to 0).

    Per window: every repeat (both shapes) must add up to exactly the holds the sender
    counted there (videoPicture.heldFrames, before/after), and every unpaired miss to
    exactly the pictures it counted as absorbed (videoPicture.absorbedFrames); a pre-#1684
    gap with no repeat counts as a hold when no repeats were seen. A duplicate and a
    separate drop that the sender did not count stay failures, as does any other repeat or
    miss, a reorder or an invalid (black) frame. Returns the verdict unchanged (nothing to
    excuse), a copy with missing and repeated reduced to 0 and heldExcused /
    heldRepeatsExcused / absorbedExcused / heldWindows recorded, or a refused copy
    (refuse_hold_excuse: counts unchanged, holdExcuseRefused names the anomaly). Pure."""
    if not isinstance(verdict, dict) or _judge_error(verdict) or not switches:
        return verdict
    if not verdict.get('missing') and not verdict.get('repeated'):
        return verdict
    for key in ('invalid', 'reordered', 'rangeViolations', 'layoutFlips'):
        if verdict.get(key):
            where = {'frame': first_invalid_frame(identities)} if key == 'invalid' else {}
            return refuse_hold_excuse(verdict, f'{key}={verdict.get(key)}: only counted repeats and misses are excused', **where)
    if verdict.get('decoderComplete') is False or verdict.get('decoderErrors'):
        return refuse_hold_excuse(verdict, 'the decoder did not complete cleanly: ' + str(verdict.get('decoderErrors') or 'incomplete'))
    windows = []
    for switch in switches:
        before, after = switch.get('before') or {}, switch.get('after') or {}
        lo = (before.get('programFrame') or {}).get('number')
        hi = (after.get('programFrame') or {}).get('number')
        if not isinstance(lo, int) or not isinstance(hi, int) or hi < lo:
            return refuse_hold_excuse(verdict, 'a live canvas switch has no Program frame range', window=f'{lo}..{hi}')
        counted, absorbed = 0, 0
        for destination in STREAM_DESTINATIONS:
            b = ((before.get('senders') or {}).get(destination) or {})
            a = ((after.get('senders') or {}).get(destination) or {})
            if isinstance(a.get('encoderHeldFrames'), int) and isinstance(b.get('encoderHeldFrames'), int):
                counted = a['encoderHeldFrames'] - b['encoderHeldFrames']
                if isinstance(a.get('encoderAbsorbedFrames'), int) and isinstance(b.get('encoderAbsorbedFrames'), int):
                    absorbed = a['encoderAbsorbedFrames'] - b['encoderAbsorbedFrames']
                break
        windows.append({'from': lo, 'to': hi, 'counted': counted, 'absorbed': absorbed,
                        'holdRepeats': 0, 'gridRepeats': 0, 'replacedMissing': 0, 'unpairedMissing': 0})

    def window_of(first, last):
        return next((w for w in windows if w['from'] <= first and last <= w['to']), None)

    previous, run, run_start = None, 0, None
    for index, identity in enumerate(identities):
        if identity is None:
            continue
        if previous is not None and identity == previous:
            run_start = index if not run else run_start
            run += 1
            continue
        if previous is not None:
            jump = identity - previous - 1
            if run:
                home = window_of(previous, identity)
                if home is None:
                    return refuse_hold_excuse(verdict, 'a repeat outside every live canvas switch window',
                                              frame=run_start, identity=previous, repeats=run)
                if jump == run:
                    home['holdRepeats'] += run      # stands in for exactly its missed slots
                    home['replacedMissing'] += run
                elif jump == 0:
                    home['gridRepeats'] += run      # a grid move forward: a slot with no new frame
                else:
                    return refuse_hold_excuse(verdict, f'{run} repeat(s) followed by a jump of {jump}: not a counted hold',
                                              frame=run_start, identity=previous)
                run = 0
            elif jump > 0:
                home = window_of(previous, identity)
                if home is None:
                    return refuse_hold_excuse(verdict, f'{jump} missing identities outside every live canvas switch window',
                                              frame=index, identity=identity, after=previous)
                home['unpairedMissing'] += jump
        previous = identity
    if run:
        return refuse_hold_excuse(verdict, 'repeats at the very end: no following identity proves what they replaced',
                                  frame=run_start, identity=previous, repeats=run)
    for w in windows:
        repeats = w['holdRepeats'] + w['gridRepeats']
        window = f"{w['from']}..{w['to']}"
        if repeats:
            # #1684: every repeat counted as a hold, every unpaired miss counted as absorbed.
            if repeats != w['counted'] or w['unpairedMissing'] != w['absorbed']:
                return refuse_hold_excuse(
                    verdict, f"window repeats {repeats} vs counted holds {w['counted']}, unpaired misses "
                             f"{w['unpairedMissing']} vs counted absorbed {w['absorbed']}", window=window)
        elif w['unpairedMissing'] != w['counted'] + w['absorbed']:
            # pre-#1684: a counted hold was a gap with no repeat
            return refuse_hold_excuse(
                verdict, f"window misses {w['unpairedMissing']} vs counted {w['counted']} + absorbed {w['absorbed']}",
                window=window)
    excusedMissing = sum(w['replacedMissing'] + w['unpairedMissing'] for w in windows)
    excusedRepeats = sum(w['holdRepeats'] + w['gridRepeats'] for w in windows)
    if excusedMissing != (verdict.get('missing') or 0) or excusedRepeats != (verdict.get('repeated') or 0):
        return refuse_hold_excuse(
            verdict, f"excused {excusedMissing} missing / {excusedRepeats} repeated, the output has "
                     f"{verdict.get('missing') or 0} / {verdict.get('repeated') or 0}")
    excusedVerdict = dict(verdict)
    excusedVerdict['missing'] = 0
    excusedVerdict['repeated'] = 0
    excusedVerdict['heldExcused'] = sum(w['replacedMissing'] + w['gridRepeats'] for w in windows) + sum(
        w['unpairedMissing'] for w in windows if not (w['holdRepeats'] + w['gridRepeats']))
    excusedVerdict['heldRepeatsExcused'] = excusedRepeats
    excusedVerdict['absorbedExcused'] = sum(w['absorbed'] for w in windows if (w['holdRepeats'] + w['gridRepeats']))
    excusedVerdict['heldWindows'] = windows
    first, last = verdict.get('requestedFirstIdentity'), verdict.get('requestedLastIdentity')
    rangeComplete = verdict.get('identityRangeComplete') is not False or (
        isinstance(first, int) and isinstance(last, int) and verdict.get('samples', 0) + excusedMissing == last - first + 1)
    excusedVerdict['identityRangeComplete'] = rangeComplete
    minimum = (verdict.get('minimumSeconds') or 0) * 60
    excusedVerdict['recordedPixelContinuityPassed'] = bool(
        rangeComplete and verdict.get('decoderComplete') is not False and (verdict.get('samples') or 0) >= minimum)
    return excusedVerdict

def accept_format_change_loss(verdict, identities, switches):
    """Owner ruling 2026-12-29 23:05: "We can accept loss while we change formats that would
    be normal." Frame loss inside a live canvas-change window (Program frame numbers from the
    change request to the snapshot after Program reached the new size, about 3 s later:
    canvas-switches.json before/after) is reported as "format change: N lost (accepted)" and
    does not fail the row. Applied after the counted-hold excuses: it accepts what they
    refused or left, but only LOSS (repeats and missing identities), and only when every one
    of them lies inside a window. An invalid (black) frame, a reorder, a range violation, a
    layout flip or a decoder error is never loss and still fails, as does any repeat or miss
    outside every window. Returns the verdict unchanged, or a copy with missing and repeated
    reduced to 0 and formatChangeLost / formatChangeRepeats / formatChangeWindows recorded
    (holdExcuseRefused, if any, moves to formatChangeExcuseRefused). Pure."""
    if not isinstance(verdict, dict) or _judge_error(verdict) or not switches:
        return verdict
    if not verdict.get('missing') and not verdict.get('repeated'):
        return verdict
    for key in ('invalid', 'reordered', 'rangeViolations', 'layoutFlips'):
        if verdict.get(key):
            return verdict
    if verdict.get('decoderComplete') is False or verdict.get('decoderErrors'):
        return verdict
    windows = []
    for switch in switches:
        lo = ((switch.get('before') or {}).get('programFrame') or {}).get('number')
        hi = ((switch.get('after') or {}).get('programFrame') or {}).get('number')
        if not isinstance(lo, int) or not isinstance(hi, int) or hi < lo:
            return verdict
        windows.append({'from': lo, 'to': hi, 'lost': 0, 'repeats': 0})

    def window_of(first, last):
        return next((w for w in windows if w['from'] <= first and last <= w['to']), None)

    previous = None
    for identity in identities:
        if identity is None:
            continue
        if previous is not None:
            if identity == previous:
                home = window_of(identity, identity)
                if home is None:
                    return verdict
                home['repeats'] += 1
            elif identity > previous + 1:
                home = window_of(previous, identity)
                if home is None:
                    return verdict
                home['lost'] += identity - previous - 1
            elif identity < previous:
                return verdict
        previous = identity
    lost = sum(w['lost'] for w in windows)
    repeats = sum(w['repeats'] for w in windows)
    if lost != (verdict.get('missing') or 0) or repeats != (verdict.get('repeated') or 0):
        return verdict  # something the identity walk did not see: never accepted blind
    accepted = dict(verdict)
    if 'holdExcuseRefused' in accepted:
        accepted['formatChangeExcuseRefused'] = accepted.pop('holdExcuseRefused')
    accepted['missing'] = 0
    accepted['repeated'] = 0
    accepted['formatChangeLost'] = lost
    accepted['formatChangeRepeats'] = repeats
    accepted['formatChangeWindows'] = [w for w in windows if w['lost'] or w['repeats']]
    first, last = verdict.get('requestedFirstIdentity'), verdict.get('requestedLastIdentity')
    rangeComplete = verdict.get('identityRangeComplete') is not False or (
        isinstance(first, int) and isinstance(last, int) and verdict.get('samples', 0) + lost == last - first + 1)
    accepted['identityRangeComplete'] = rangeComplete
    minimum = (verdict.get('minimumSeconds') or 0) * 60
    accepted['recordedPixelContinuityPassed'] = bool(
        rangeComplete and verdict.get('decoderComplete') is not False and (verdict.get('samples') or 0) >= minimum)
    return accepted


def format_change_text(verdict):
    """One line for a row whose loss was accepted inside a live canvas change, else None."""
    if not isinstance(verdict, dict) or verdict.get('formatChangeLost') is None:
        return None
    lost, repeats = verdict.get('formatChangeLost') or 0, verdict.get('formatChangeRepeats') or 0
    return f'format change: {lost} lost (accepted)' + (f', {repeats} held' if repeats else '')


def switch_held_deliveries(switches):
    """#1674: per live canvas switch, the Program buffer's held repeats delivered in
    its window (programBuffer.heldDeliveries after minus before), with the window's
    Program frame range. None when any switch lacks the counter (an older build)."""
    windows = []
    for switch in switches or []:
        before, after = switch.get('before') or {}, switch.get('after') or {}
        lo = (before.get('programFrame') or {}).get('number')
        hi = (after.get('programFrame') or {}).get('number')
        b = (before.get('programBuffer') or {}).get('heldDeliveries')
        a = (after.get('programBuffer') or {}).get('heldDeliveries')
        if not all(isinstance(v, int) for v in (lo, hi, a, b)) or hi < lo or a < b:
            return None
        windows.append({'from': lo, 'to': hi, 'counted': a - b, 'judgedRepeated': 0})
    return windows


def apply_counted_repeats(verdict, identities, windows):
    """#1674 (coordinator ruling, under #1038): a Program slot the buffer missed is
    delivered to every buffered output as an explicit repeat of the previous picture
    and counted (programBuffer.heldDeliveries; per output: the recording's heldFrames,
    the senders' programHeldFrames). The QA counter is the slot's identity, so a held
    repeat STANDS IN for its slot's own identity, which never reached any output: a
    run of r repeats of p is followed by p + r + 1, and identities p + 1 .. p + r are
    missing. A run is excused only when it repeats the immediately preceding picture,
    lies inside a live canvas switch window, replaces exactly r missing identities,
    and the repeats in each window equal exactly the held repeats counted there; the
    missing identities it replaced are excused with it.
    Anything else stays: a repeat outside a window, one more than counted, a missing
    identity no counted repeat replaced (a hole), a reorder or an invalid frame.
    Returns the verdict unchanged (nothing to excuse), a copy with repeated and the replaced
    missing reduced to 0 and heldExcused / heldReplacedMissing / heldWindows recorded, or a
    refused copy (refuse_hold_excuse: counts unchanged, holdExcuseRefused names the anomaly). Pure."""
    if not isinstance(verdict, dict) or _judge_error(verdict) or not windows:
        return verdict
    if not verdict.get('repeated'):
        return verdict
    for key in ('invalid', 'reordered', 'rangeViolations', 'layoutFlips'):
        if verdict.get(key):
            where = {'frame': first_invalid_frame(identities)} if key == 'invalid' else {}
            return refuse_hold_excuse(verdict, f'{key}={verdict.get(key)}: only counted repeats are excused', **where)
    windows = [dict(w, judgedRepeated=0) for w in windows]
    previous, run, replaced, run_start = None, 0, 0, None
    for index, identity in enumerate(identities):
        if identity is None:
            continue
        if previous is not None and identity == previous:
            home = next((w for w in windows if w['from'] <= identity <= w['to']), None)
            if home is None:
                return refuse_hold_excuse(verdict, 'a repeat outside every live canvas switch window',
                                          frame=index, identity=identity)
            home['judgedRepeated'] += 1
            run_start = index if not run else run_start
            run += 1
            continue
        if run:
            if identity - previous - 1 != run:
                return refuse_hold_excuse(
                    verdict, f'{run} repeat(s) followed by a jump of {identity - previous - 1}: '
                             'a held repeat must stand in for exactly its missed slots', frame=run_start, identity=previous)
            replaced += run
            run = 0
        previous = identity
    if run:
        return refuse_hold_excuse(verdict, 'repeats at the very end: no following identity proves what they replaced',
                                  frame=run_start, identity=previous, repeats=run)
    for w in windows:
        if w['judgedRepeated'] != w['counted']:
            return refuse_hold_excuse(verdict, f"window repeats {w['judgedRepeated']} vs counted held deliveries {w['counted']}",
                                      window=f"{w['from']}..{w['to']}")
    excused = sum(w['judgedRepeated'] for w in windows)
    if excused != verdict.get('repeated') or replaced != (verdict.get('missing') or 0):
        # some other repeat, or a hole no counted repeat replaced
        return refuse_hold_excuse(
            verdict, f"excused {excused} repeated / {replaced} missing, the output has "
                     f"{verdict.get('repeated') or 0} / {verdict.get('missing') or 0}")
    excusedVerdict = dict(verdict)
    excusedVerdict['repeated'] = 0
    excusedVerdict['missing'] = 0
    excusedVerdict['heldExcused'] = (verdict.get('heldExcused') or 0) + excused
    excusedVerdict['heldReplacedMissing'] = replaced
    excusedVerdict['heldWindows'] = windows
    if 'recordedPixelContinuityPassed' in verdict:
        minimum = (verdict.get('minimumSeconds') or 0) * 60
        excusedVerdict['recordedPixelContinuityPassed'] = bool(
            verdict.get('identityRangeComplete') is not False and verdict.get('decoderComplete') is not False
            and (verdict.get('samples') or 0) >= minimum)
    return excusedVerdict


def apply_counted_camera_repeats(camera, samples, start_us, end_us, windows):
    """#1674: the OS virtual camera receives the Program buffer's held repeats too.
    Excuse exactly the counted ones (apply_counted_repeats) and, when that leaves no
    other receiver error, the continuity verdict follows."""
    if not isinstance(camera, dict) or not windows:
        return camera
    identities = [row.get('identity') if isinstance(row.get('identity'), int) and row.get('identity') >= 0 else None
                  for row in samples if 'sample' in row and start_us <= row.get('arrivalHostUs', -1) <= end_us]
    excused = apply_counted_repeats(camera, identities, windows)
    if excused is camera or 'holdExcuseRefused' in excused:
        return excused
    errors = [e for e in (camera.get('errors') or []) if not e.startswith('Continuity failed')]
    excused['errors'] = errors
    if not errors and excused.get('repeated') == 0 and not excused.get('missing') and not excused.get('reordered'):
        excused['osCameraContinuityVerified'] = True
        excused['receiverPixelContinuityPassed'] = True
    return excused


EDGE_SAMPLES = 10  # snapshots at each end of the window whose smallest gap is the floor


def ndi_sender_verdict(samples, start_qpc, end_qpc, destination='ndi'):
    """#1674 (coordinator call): NDI is judged at the sender, not by a capture tool
    that cannot keep up at 4K. Over the measured interval the sender must send one
    frame per Program delivery (framesSent delta == programBuffer.deliveredTotal delta, which spans live resizes)
    and count every held repeat it sent (programHeldFrames delta ==
    programBuffer.heldDeliveries delta). Both come from the same snapshots.

    #1689: the NDI worker keeps up to 3 pending frames (#1688), so at any one snapshot
    a delivery may still be in flight: delivered - framesSent jitters by a frame or
    two and a delta between two single snapshots can read "missing 1" with nothing
    lost. A lost frame raises that gap for good. So each gap is taken as its FLOOR
    (its smallest value, where nothing was in flight) over EDGE_SAMPLES snapshots
    OUTSIDE the measured interval: the lead-in just before its start and the
    sampling tail just after its end. Every loss inside the interval then lies
    between the two floors, wherever it falls (a floor taken inside the interval
    misses a loss after that floor's minimum). The sender passes when the floor did
    not move. A loss within the lead-in or the tail reads as missing too: loud, never
    a silent pass. With no lead-in or no tail the row is NOT JUDGED.

    Re-review of #1693: a window whose smallest gap still had a frame in flight would
    read its floor too high (a lead-in sitting at 1 over a true 0 hides one loss). So a
    floor is taken only from QUIESCENT snapshots, where the sender had sent exactly
    the delivered Program frame (lastFrameNumber == programFrame.frameNumber, both in
    the same snapshot): nothing was in flight, so that gap is the true floor. A window
    without one is NOT JUDGED. #1703 drill: a snapshot that read the sender a frame
    after programFrame (lastFrameNumber 16636 > 16635) had counted that frame too, so
    its gap read 138 against a true 139 and "-1 missing": ahead is not quiescent."""
    def sender(row):
        return next((x for x in (row.get('senders') or []) if x.get('destination') == destination), None)

    usable = [r for r in samples if isinstance(r.get('qpc'), str) and sender(r) and isinstance(r.get('programBuffer'), dict)]
    usable.sort(key=lambda r: int(r['qpc']))
    rows = [r for r in usable if start_qpc <= int(r['qpc']) <= end_qpc]
    lead = [r for r in usable if int(r['qpc']) < start_qpc][-EDGE_SAMPLES:]
    tail = [r for r in usable if int(r['qpc']) > end_qpc][:EDGE_SAMPLES]
    if len(rows) < 2:
        return {'error': f'no {destination} sender in the measured samples'}
    a, b = rows[0], rows[-1]
    sa, sb = sender(a), sender(b)
    out = {'samples': len(rows),
           'framesSent': (sb.get('framesSent') or 0) - (sa.get('framesSent') or 0),
           'delivered': None}
    if not all(isinstance(r['programBuffer'].get('deliveredTotal'), int) for r in rows):
        out['error'] = 'the build does not report deliveredTotal (deliveries across live resizes)'
        return out
    out['delivered'] = b['programBuffer']['deliveredTotal'] - a['programBuffer']['deliveredTotal']
    if not all(isinstance(sender(r).get('programHeldFrames'), int) and
               isinstance(r['programBuffer'].get('heldDeliveries'), int) for r in rows):
        out['error'] = 'the build does not report programHeldFrames / heldDeliveries'
        return out
    out['senderHeld'] = sb['programHeldFrames'] - sa['programHeldFrames']
    out['bufferHeld'] = b['programBuffer']['heldDeliveries'] - a['programBuffer']['heldDeliveries']
    if not lead or not tail:
        out['error'] = (f"no {destination} snapshots {'before the measured start' if not lead else 'after the measured end'} "
                        'to settle the in-flight gap')
        return out
    def quiescent(r):
        sent_to, delivered = sender(r).get('lastFrameNumber'), ((r.get('snapshot') or {}).get('programFrame') or {}).get('frameNumber')
        return isinstance(sent_to, (int, float)) and isinstance(delivered, (int, float)) and sent_to == delivered

    quiet_lead, quiet_tail = [r for r in lead if quiescent(r)], [r for r in tail if quiescent(r)]
    if not quiet_lead or not quiet_tail:
        out['error'] = (f"no quiescent {destination} snapshot (the delivered Program frame already sent) in the "
                        f"{'lead-in' if not quiet_lead else 'tail'}, so its floor is not proven")
        return out
    edges = quiet_lead + quiet_tail
    if not all(isinstance(r['programBuffer'].get('deliveredTotal'), int) and
               isinstance(r['programBuffer'].get('heldDeliveries'), int) and
               isinstance(sender(r).get('programHeldFrames'), int) for r in edges):
        out['error'] = 'the lead-in or tail snapshots do not report deliveredTotal / heldDeliveries / programHeldFrames'
        return out

    def sent_gap(r):
        return r['programBuffer']['deliveredTotal'] - (sender(r).get('framesSent') or 0)

    def held_gap(r):
        return r['programBuffer']['heldDeliveries'] - sender(r)['programHeldFrames']

    out['leadSamples'], out['tailSamples'] = len(lead), len(tail)
    out['leadQuiescent'], out['tailQuiescent'] = len(quiet_lead), len(quiet_tail)
    out['missing'] = min(map(sent_gap, quiet_tail)) - min(map(sent_gap, quiet_lead))
    out['uncountedHeld'] = min(map(held_gap, quiet_tail)) - min(map(held_gap, quiet_lead))
    floor = min(map(sent_gap, quiet_lead))
    out['inFlightMax'] = max(0, max(sent_gap(r) - floor for r in rows))
    out['passed'] = out['missing'] == 0 and out['uncountedHeld'] == 0
    return out


def ndi_sender_row(verdict, proof):
    output = 'NDI Program (sender)'
    if not isinstance(verdict, dict) or 'passed' not in verdict:
        return not_judged(output, 'ndi-sender', (verdict or {}).get('error') or 'no sender evidence')
    missing = verdict.get('missing', verdict['delivered'] - verdict['framesSent'])
    reason = (f"{verdict['delivered'] - missing} of {verdict['delivered']} deliveries sent ({missing} missing; "
              f"up to {verdict.get('inFlightMax', 0)} in flight at a snapshot); held {verdict['senderHeld']} "
              f"counted by the sender, {verdict['bufferHeld']} delivered as held")
    row = {'output': output, 'kind': 'ndi-sender', 'sourceId': None, 'status': PASS if verdict['passed'] else FAIL,
           'expected': verdict['delivered'], 'decoded': verdict['delivered'] - missing,
           'missing': missing, 'repeated': None, 'reordered': None,
           'invalid': None, 'reason': reason, 'proof': proof}
    if verdict['senderHeld']:
        row['held'] = verdict['senderHeld']
    return row


def _judge_error(verdict):
    """A judge that raised is recorded as {'error': ...}; it proved nothing."""
    return isinstance(verdict, dict) and 'error' in verdict and len(verdict) <= 2


def recording_row(output, kind, verdict, proof, bounded):
    """Program recording or stream, judged by recording-pixel-verdict.py."""
    if verdict is None:
        return not_judged(output, kind, 'no judge output')
    if _judge_error(verdict):
        return not_judged(output, kind, 'judge could not run: ' + str(verdict['error']))
    first, last = verdict.get('requestedFirstIdentity'), verdict.get('requestedLastIdentity')
    if first is None or last is None:
        first, last = verdict.get('firstIdentity'), verdict.get('lastIdentity')
    expected = (last - first + 1) if isinstance(first, int) and isinstance(last, int) else None
    passed = verdict.get('recordedPixelContinuityPassed') is True and verdict.get('missing') == 0
    reason = None
    if not passed:
        problems = [f'{key}={verdict.get(key)}' for key in ('missing', 'repeated', 'reordered', 'invalid', 'rangeViolations')
                    if verdict.get(key)]
        if verdict.get('identityRangeComplete') is False:
            problems.append('identity range incomplete')
        if verdict.get('decoderComplete') is False or verdict.get('decoderErrors'):
            problems.append('decoder did not complete cleanly')
        if not problems:
            problems.append(f"samples={verdict.get('samples')} below the {verdict.get('minimumSeconds')} s minimum")
        refusal = hold_excuse_refusal_text(verdict)
        if refusal:
            problems.append(refusal)
        reason = '; '.join(problems)
    elif not bounded:
        reason = 'whole-file identity range only: no OS camera interval bounded it, so it cannot PASS'
    held = verdict.get('heldExcused') or 0
    if passed and held:
        note = f'held={held} at live canvas switches, counted by the output (#1038)'
        reason = note if reason is None else note + '; ' + reason
    accepted = format_change_text(verdict)
    if passed and accepted:
        reason = accepted if reason is None else accepted + '; ' + reason
    status = (PASS if bounded else UNBOUNDED) if passed else FAIL
    row = {'output': output, 'kind': kind, 'sourceId': None, 'status': status,
           'expected': expected, 'decoded': verdict.get('samples'), 'missing': verdict.get('missing'),
           'repeated': verdict.get('repeated'), 'reordered': verdict.get('reordered'),
           'invalid': verdict.get('invalid'), 'reason': reason, 'proof': proof}
    if held:
        row['held'] = held
    return row


def iso_row(source_id, verdict, proof):
    output = 'ISO ' + source_id
    if verdict is None:
        return not_judged(output, 'iso', 'no judge output', source_id)
    if _judge_error(verdict) or 'expectedSamples' not in verdict:
        return not_judged(output, 'iso', 'judge could not run: ' + str(verdict.get('error')), source_id)
    passed = verdict.get('isoPixelArrivalFidelityPassed') is True and verdict.get('missing', 1) == 0
    held = verdict.get('heldExcused') or 0
    reason = None
    if not passed:
        bits = [f"{key}={verdict.get(key)}" for key in ('missing', 'repeated', 'invalid', 'rangeViolations') if verdict.get(key)]
        if verdict.get('holdsMatched') is False:
            bits.append(f"held frames: writer reported {verdict.get('heldFrames')}, file shows {verdict.get('heldExcused')}")
        if verdict.get('firstMismatchIndex') is not None:
            bits.append(f"first mismatch at index {verdict['firstMismatchIndex']}")
        if verdict.get('decoderComplete') is False or verdict.get('decoderErrors'):
            bits.append('decoder did not complete cleanly')
        reason = '; '.join(bits) or 'decoded identities differ from offered arrivals'
    elif held:
        # #1030: a PASS, but never a silent one: the source's video stalled and
        # the writer held its last picture. The stall length is in the ISO
        # judge's coverage.maximumSourceArrivalGapMs.
        gap = (verdict.get('coverage') or {}).get('maximumSourceArrivalGapMs')
        reason = f"held={held}, source stalled" + (f" (longest arrival gap {gap:.0f} ms)" if gap else '')
    return {'output': output, 'kind': 'iso', 'sourceId': source_id, 'status': PASS if passed else FAIL,
            'held': held,
            'expected': verdict.get('expectedSamples'), 'decoded': verdict.get('recordedSamples'),
            'missing': verdict.get('missing'), 'repeated': verdict.get('repeated'), 'reordered': None,
            'invalid': verdict.get('invalid'), 'reason': reason, 'proof': proof}


def camera_row(verdict, proof, covers_interval, serving_proven):
    output = 'OS virtual camera'
    if verdict is None:
        return not_judged(output, 'os-camera', 'no judge output')
    if _judge_error(verdict):
        return not_judged(output, 'os-camera', 'judge could not run: ' + str(verdict['error']))
    if not serving_proven:
        return not_judged(output, 'os-camera', 'registered camera was not proven to serve the installed DLL '
                          '(camera-serving-identity.json missing)')
    first, last = verdict.get('firstIdentity'), verdict.get('lastIdentity')
    expected = (last - first + 1) if isinstance(first, int) and isinstance(last, int) else None
    passed = verdict.get('osCameraContinuityVerified') is True and verdict.get('missing') == 0 and covers_interval
    reason = None
    if not passed:
        reason = '; '.join(verdict.get('errors') or []) or ('receiver did not cover the measured interval'
                                                           if not covers_interval else 'continuity not verified')
    return {'output': output, 'kind': 'os-camera', 'sourceId': None, 'status': PASS if passed else FAIL,
            'expected': expected, 'decoded': verdict.get('samples'), 'missing': verdict.get('missing'),
            'repeated': verdict.get('repeated'), 'reordered': verdict.get('reordered'),
            'invalid': verdict.get('invalid'), 'reason': reason, 'proof': proof}


def gate_program_admissions(row, admissions):
    """Finalize-DeclaredInterval.py: Program pixels count only when the Program
    source images were admitted throughout (program-source-admission-capture.mjs)."""
    if row['status'] not in (PASS, UNBOUNDED):
        return row
    if admissions is None or _judge_error(admissions) or 'sourceAdmissionsVerified' not in admissions:
        error = (admissions or {}).get('error', 'no admission evidence')
        return {**row, 'status': NOT_JUDGED, 'reason': 'Program source admission capture could not run: ' + str(error)}
    if admissions.get('sourceAdmissionsVerified') is not True:
        return {**row, 'status': FAIL, 'reason': (f"Program source admissions not verified throughout: samples={admissions.get('samples')} "
                                                   f"failed={admissions.get('failedSamples')} missingEvidence={admissions.get('missingEvidenceSamples')}")}
    return row


def throughout_failures(measurement):
    """Collect-Identity.ps1 throughout-assertions recorded in measurement.json."""
    return [flag for flag in GATING_FLAGS if flag in measurement and measurement[flag] is not True]


def software_iso_sources(measurement):
    """ISOs the collector saw on the software encoder (placement or cost record)."""
    placement = measurement.get('encoderPlacement') or {}
    cost = (measurement.get('encoderCost') or {}).get('software') or {}
    found = [source for source, entry in placement.items() if 'software' in (entry or {}).get('paths', [])]
    found += [source for source in cost if source not in found]
    return found


def _ms(us):
    return None if not isinstance(us, (int, float)) or isinstance(us, bool) or us <= 0 else us / 1000.0


def software_iso_notes(measurement):
    """One note per software ISO with its measured cost; anything absent says so."""
    placement = measurement.get('encoderPlacement') or {}
    cost = measurement.get('encoderCost') or {}
    cpu = cost.get('coreCpuPercent') or {}
    software = cost.get('software') or {}
    notes = []
    for source in software_iso_sources(measurement):
        entry = software.get(source) or {}
        index = entry.get('isoIndex')
        label = (f'ISO-{int(index)} {source}' if isinstance(index, (int, float)) and not isinstance(index, bool) and index > 0
                 else f'ISO {source}')
        mean, peak, fps = _ms(entry.get('meanVideoWorkUs')), _ms(entry.get('peakIntervalVideoWorkUs')), entry.get('frameRate')
        if mean is None:
            mean_text = 'mean not measured'
        elif isinstance(fps, (int, float)) and not isinstance(fps, bool) and fps > 0:
            mean_text = f'mean {mean:.1f} ms of {1000.0 / fps:.1f} ms per frame'
        else:
            mean_text = f'mean {mean:.1f} ms per frame (frame budget not reported)'
        peak_text = 'peak interval not measured' if peak is None else f'peak interval {peak:.1f} ms'
        start, end = entry.get('droppedFramesStart'), entry.get('droppedFramesEnd')
        drops = ('dropped frames not measured' if start is None or end is None
                 else f'dropped frames {int(start)} -> {int(end)}')
        cpu_text = ('core CPU not measured' if cpu.get('mean') is None or cpu.get('peak') is None
                    else f"core CPU mean {cpu['mean']} % / peak {cpu['peak']} %")
        note = f'{label} on software encoder: {mean_text}, {peak_text}, {drops}, {cpu_text}'
        if (placement.get(source) or {}).get('changed'):
            note += ' (changed encoder during the run: ' + ' -> '.join(placement[source].get('paths', [])) + ')'
        notes.append(note)
    return notes


def with_encoder(row, encoder):
    """Placement is reported on the row; it never changes the row's status."""
    return {**row, 'encoder': encoder} if encoder else row


def aggregate(rows, context):
    """Overall verdict. PASS only when every enabled output PASSes."""
    failure = context.get('collectionFailure')
    broken = context.get('throughoutFailures') or []
    if failure or broken:
        overall = FAIL
    elif not rows:
        overall = NOT_JUDGED
    elif all(row['status'] == PASS for row in rows):
        overall = PASS
    elif any(row['status'] == FAIL for row in rows):
        overall = FAIL
    else:
        overall = NOT_JUDGED
    notes = list(context.get('notes', []))
    if broken:
        notes.insert(0, 'Workload assertions failed during the interval: ' + ', '.join(broken))
    if failure:
        notes.insert(0, 'Live collection aborted: ' + failure)
    return {'schema': SCHEMA, 'overall': overall,
            'rule': 'PASS only if every enabled output PASSes with zero missing, repeated, reordered or invalid identities '
                    'inside an OS-camera-bounded interval, and every workload assertion held throughout; '
                    'an ISO\'s writer-reported held frames (and its one close-time tail hold) are excused repeats that '
                    'pass and are reported as held=N, and the repeated column excludes them by design; '
                    'NOT JUDGED and UNBOUNDED never count as PASS. ISO encoder placement is reported, never gated; '
                    'Program on the software encoder fails (programEncoderHardwareThroughout). '
                    'With -GraphicsFtb, NDI Program\'s per-frame identity and every output\'s Fade-to-black row '
                    '(graphics-ftb-verdict.py) are outputs too and must PASS.',
            'throughoutFailures': broken,
            'seconds': context.get('seconds'), 'workload': context.get('workload'),
            'outputs': rows, 'skipped': context.get('skipped', []), 'notExercised': context.get('notExercised', []),
            'supplementary': context.get('supplementary', {}), 'notes': notes,
            'scope': 'Output pixel identity only. On-screen Studio cells, audio and physical display are not judged here.'}


def summary_text(verdict):
    def number(value):
        return '-' if value is None else str(value)
    lines = [f"Outputs drill: {verdict['overall']}  ({verdict.get('seconds')} s, {verdict.get('workload')})", '']
    width = max([len(row['output']) for row in verdict['outputs']] + [16])
    for row in verdict['outputs']:
        line = (f"{row['output']:<{width}}  {row['status']:<10}  expected={number(row['expected'])} "
                f"decoded={number(row['decoded'])} missing={number(row['missing'])} repeated={number(row['repeated'])}")
        if row.get('encoder'):
            line += f" encoder={row['encoder']}"
        if row.get('reason'):
            line += f"  ({row['reason']})"
        lines.append(line)
    for skipped in verdict.get('skipped', []):
        lines.append(f"{skipped:<{width}}  SKIPPED")
    for name in verdict.get('notExercised', []):
        lines.append(f"{name:<{width}}  NOT EXERCISED")
    deadlines = verdict.get('supplementary', {}).get('programGpuDeadlines')
    if deadlines:
        lines.append(f"{'Program GPU deadlines':<{width}}  {deadlines}  (supplementary; not part of the overall verdict)")
    graphics = verdict.get('supplementary', {}).get('graphicsFtb') or {}
    for name, facts in (graphics.get('captures') or {}).items():
        label = f'{name} capture'
        if facts.get('error'):
            lines.append(f"{label:<{width}}  {facts['error']}")
        else:
            lines.append(f"{label:<{width}}  frames={number(facts.get('frames'))} dropped={number(facts.get('droppedVideoFrames'))} "
                         f"maxStepMs={number(facts.get('maxStepMs'))} minStepMs={number(facts.get('minStepMs'))}  "
                         f"(timestamp jitter: read it on the first real capture)")
    for name, offset in (graphics.get('clockOffsets') or {}).items():
        label = f'{name} frame clock'
        span = offset.get('span')
        fitted = (f"fitted over {span[0]:.3f}..{span[1]:.3f} s" if span else offset.get('fitted') or 'fitted over the whole capture')
        worst = f" worst at frame {offset['worstFrame']}" if offset.get('worstFrame') is not None else ''
        lines.append(f"{label:<{width}}  {fitted} ({number(offset.get('frames'))} frames) "
                     f"maxDeviationMs={number(offset.get('maxDeviationMs'))}{worst}")
    if verdict.get('notes'):
        lines.append('')
        lines.extend('Note: ' + note for note in verdict['notes'])
    return '\n'.join(lines) + '\n'


def bounded_camera_identities(rows, start_us, end_us):
    """Receiver samples whose host arrival lies inside the declared interval."""
    bounded = [row for row in rows if 'sample' in row and start_us <= row.get('arrivalHostUs', -1) <= end_us]
    return (bounded[0]['identity'], bounded[-1]['identity'], len(bounded)) if bounded else None


# ---------------------------------------------------------------- -GraphicsFtb (graphics 1.3.0 Task 6.5)
# The drill writes graphics/intervals.json on the compositor's frame clock
# (timeline second = frame number / fps, the clock of programFrame.timestampMs).
# Every Program output carries the frame number in its QA counter bands, so each
# output is placed on that clock from its own pixels: offset = identity / fps -
# native time (NDI timestamp / 1e7, or a video frame's presentation time).

def stream_stop_notes(stop, sink):
    """Notes on how the stream ended (stream-stop.json, srt-sink-stopped.json; either may be
    None for an older drill). An SRT stop that held 0 ms or terminated FFmpeg, or a sink that
    had to be ended, can cut the receiver's last picture short: said, never excused. Pure."""
    notes = []
    for sender in (stop or {}).get('senders') or []:
        last = sender.get('lastStop') or {}
        if sender.get('destination') == 'srt' and last.get('holdMs') == 0:
            notes.append('Stream stop: the SRT sender held 0 ms after its last picture (no #1707 receiver hold), '
                         f"stopMs={last.get('stopMs')}; the receiver's last picture may be cut short")
        if last.get('ffmpegTerminated') or last.get('drainTimedOut') or last.get('queuedChunksDiscarded'):
            notes.append(f"Stream stop: {sender.get('destination')} did not flush cleanly (drainTimedOut="
                         f"{last.get('drainTimedOut')}, discarded={last.get('queuedChunksDiscarded')}, "
                         f"ffmpegTerminated={last.get('ffmpegTerminated')})")
    if stop is not None and not stop.get('stopped'):
        notes.append('Stream stop: no stop record from the sender within 15 s')
    if sink is not None and sink.get('killed'):
        notes.append('Stream stop: the SRT sink did not reach EOF and was ended; its last packet may be cut short')
    return notes


def ndi_capture_rows(ndjson):
    """(summary, rows) of an ndi-receive.py capture, or raise ValueError with the reason."""
    ndjson = pathlib.Path(ndjson)
    summary_path = ndjson.with_name(ndjson.name[:-len('.ndjson')] + '.receive.json')
    if not ndjson.is_file() or not summary_path.is_file():
        raise ValueError(f'NDI capture missing: {ndjson.name} or its .receive.json')
    summary = json.loads(summary_path.read_text(encoding='utf-8'))
    rows = [json.loads(line) for line in ndjson.read_text(encoding='utf-8').splitlines() if line.strip()]
    return summary, rows


def capture_facts(summary, rows):
    """Per-capture facts for the summary: the first real capture must be read for timestamp jitter."""
    stamps = [row.get('timestamp') for row in rows if isinstance(row.get('timestamp'), int)]
    steps = [(b - a) / NDI_TICKS_PER_SECOND * 1000 for a, b in zip(stamps, stamps[1:])]
    return {'frames': len(rows), 'droppedVideoFrames': summary.get('droppedVideoFrames'), 'complete': summary.get('complete'),
            'maxStepMs': round(max(steps), 3) if steps else None, 'minStepMs': round(min(steps), 3) if steps else None}


FIT_MARGIN_SECONDS = 5   # the NDI clock fit spans the graphics timeline plus this either side


def fit_span(intervals):
    """(start, end) frame-clock seconds the NDI clock offset is fitted over: the first
    edge minus 5 s to the last window end plus 5 s (Task 6.5 fix round 3). The core's
    NDI frame timecodes are the frame's media clock (steady) carried into UTC, so a
    fit over a whole run would also carry steady/system clock rate drift; only the
    span the windows sit in places the FTB rows."""
    starts = [edge['at'] for edge in intervals.get('edges', [])] or \
        [w['start'] for key in ('ftbSteady', 'graphicOn', 'transitions') for w in intervals.get(key, [])]
    ends = [w['end'] for key in ('ftbSteady', 'graphicOn', 'transitions') for w in intervals.get(key, [])]
    if not starts or not ends:
        return None
    return min(starts) - FIT_MARGIN_SECONDS, max(ends) + FIT_MARGIN_SECONDS


def ndi_clock_offset(rows, fps, span=None):
    """Place an NDI Program capture on the frame clock, or raise ValueError.

    Returns {offsetSeconds, maxDeviationMs, worstFrame, frames, span}. The offset is the
    median of identity / fps - timecode / 1e7 over the decoded frames whose frame-clock
    time lies in `span` (fit_span; every frame when None). A frame deviating by more than
    half a frame period means the sender timecodes do not follow the frames there, and
    nothing is placed: the error names that frame. The identity row never uses this."""
    # A counted held repeat (a canvas switch, #1674) carries the held frame's identity at
    # its OWN slot's timecode, so only the first row of each identity is a frame-clock
    # point; the repeats would read 16.7, 33.3 ... ms off (#1689 drill, frame 9386).
    first_rows, previous = [], None
    for row in rows:
        identity = row.get('qaIdentity')
        if isinstance(identity, int) and identity != previous:
            first_rows.append(row)
        previous = identity if isinstance(identity, int) else previous
    pairs = [(row['qaIdentity'], row['qaIdentity'] / fps - row[NDI_FRAME_TIME] / NDI_TICKS_PER_SECOND) for row in first_rows
             if isinstance(row.get(NDI_FRAME_TIME), int)
             and (span is None or span[0] <= row['qaIdentity'] / fps <= span[1])]
    where = '' if span is None else f' in the fitted span {span[0]:.3f}..{span[1]:.3f} s'
    if len(pairs) < 2:
        raise ValueError(f'the NDI Program capture has no decoded QA counter{where}, so its frames cannot be placed on the frame clock')
    middle = statistics.median(value for _, value in pairs)
    worst_frame, worst = max(((identity, abs(value - middle)) for identity, value in pairs), key=lambda item: item[1])
    deviation = round(worst * 1000, 3)
    if deviation > 500 / fps:
        raise ValueError(f'NDI Program timecodes deviate from the frame clock by {deviation:.1f} ms at frame {worst_frame}'
                         f'{where} (more than half a frame at {fps} fps)')
    return {'offsetSeconds': middle, 'maxDeviationMs': deviation, 'worstFrame': worst_frame, 'frames': len(pairs),
            'span': None if span is None else [round(span[0], 6), round(span[1], 6)]}


def key_on_program_frames(program_rows, key_rows):
    """None when every key frame's timecode is one of the Program capture's frame
    timecodes (over the span both captures cover), else the reason the key cannot be
    placed with the Program offset. The key carries its fill frame's timecode
    (#1688 follow-up); a key stamped at send time drifts against the fill."""
    program = {row[NDI_FRAME_TIME] for row in program_rows if isinstance(row.get(NDI_FRAME_TIME), int)}
    if not program:
        return 'the NDI Program capture has no frame timecodes'
    low, high = min(program), max(program)
    inside = [row for row in key_rows if isinstance(row.get(NDI_FRAME_TIME), int) and low <= row[NDI_FRAME_TIME] <= high]
    off = [row for row in inside if row[NDI_FRAME_TIME] not in program]
    if not inside:
        return 'the NDI key capture shares no time span with the NDI Program capture'
    if off:
        return (f'{len(off)} of {len(inside)} NDI key timecodes are not NDI Program frame times (first at key frame '
                f"{off[0].get('index')}): the key is not stamped with its fill frame's timecode")
    return None


def video_counter_offset(path, fps, ffmpeg, ffprobe, decode_rows, frames=OFFSET_PROBE_FRAMES):
    """(offset seconds, largest deviation in ms) placing a 1920x1080 video file on the
    frame clock from the QA counter of its first frames, or raise ValueError."""
    probe = subprocess.run([ffprobe, '-v', 'error', '-select_streams', 'v:0', '-read_intervals', f'%+#{frames * 2}',
                            '-show_entries', 'frame=best_effort_timestamp_time', '-of', 'csv=p=0', str(path)],
                           capture_output=True, text=True)
    if probe.returncode:
        raise ValueError(f'frame times unreadable: {probe.stderr.strip()[:200]}')
    times = [float(line.strip().rstrip(',')) for line in probe.stdout.splitlines() if line.strip()]
    filters = ('format=gray,split[t][b];[t]crop=1920:1:0:16[top];'
               '[b]crop=1920:1:0:1064[bottom];[top][bottom]vstack')
    decoded = subprocess.run([ffmpeg, '-nostdin', '-v', 'error', '-i', str(path), '-filter_complex', filters, '-an',
                              '-fps_mode', 'passthrough', '-frames:v', str(frames), '-pix_fmt', 'gray', '-f', 'rawvideo',
                              'pipe:1'], capture_output=True)
    if decoded.returncode:
        raise ValueError(f'counter rows undecodable: {decoded.stderr.decode("utf-8", "replace").strip()[:200]}')
    bands = [decoded.stdout[i:i + 3840] for i in range(0, len(decoded.stdout), 3840)]
    identities = [decode_rows(band) for band in bands]
    pairs = [identity / fps - seconds for identity, seconds in zip(identities, times) if identity is not None]
    if len(pairs) < OFFSET_MINIMUM_FRAMES:
        raise ValueError(f'only {len(pairs)} of its first {len(bands)} frames carry a QA counter')
    middle = statistics.median(pairs)
    deviation = max(abs(value - middle) for value in pairs) * 1000
    if deviation > 500 / fps:
        raise ValueError(f'frame times deviate from the frame clock by up to {deviation:.1f} ms')
    return middle, round(deviation, 3)


def timeline_frames(intervals):
    """(first, last) compositor frame the graphics timeline spans, edges and transitions included."""
    fps = float(intervals['fps'])
    starts = [w['start'] for key in ('ftbSteady', 'graphicOn', 'transitions') for w in intervals.get(key, [])]
    starts += [edge['at'] for edge in intervals.get('edges', [])]
    ends = [w['end'] for key in ('ftbSteady', 'graphicOn', 'transitions') for w in intervals.get(key, [])]
    if not starts or not ends:
        return None
    return math.floor(min(starts) * fps), math.ceil(max(ends) * fps)


CONNECT_DUPLICATE_ROWS = 2  # at most this many leading copies of the first frame are dropped


def drop_duplicate_deliveries(rows):
    """(kept, dropped) of an ndi-receive.py capture. At connect only: up to
    CONNECT_DUPLICATE_ROWS rows right after the first, before the first distinct frame,
    whose qaIdentity AND timecode both equal the first row's are the receiver being handed
    the frame it connected on again (20261229-170033-1718-repro1 rows 0 and 1). They are
    dropped and listed. Anywhere later the same pair is judged as sent: a repeat, under the
    zero-tolerance gate (a held repeat carries a new timecode, #1688). Pure."""
    rows = list(rows)
    if not rows:
        return rows, []
    first = rows[0]
    identity, timecode = first.get('qaIdentity'), first.get('timecode')
    if not isinstance(identity, int) or not isinstance(timecode, int):
        return rows, []
    dropped, index = [], 1
    while (index < len(rows) and index <= CONNECT_DUPLICATE_ROWS
           and rows[index].get('qaIdentity') == identity and rows[index].get('timecode') == timecode):
        dropped.append({'row': index, 'qaIdentity': identity, 'timecode': timecode})
        index += 1
    return [first] + rows[index:], dropped


def ndi_identity_verdict(summary, rows, span):
    """Per-frame identity of the NDI Program capture from its QA counter, zero tolerance
    (the recording-pixel-verdict.py counts). `span` is the (first, last) frame the
    capture must cover: the graphics timeline."""
    if summary.get('complete') is not True:
        return {'error': f"receiver did not complete: {summary.get('error')}"}
    if summary.get('droppedVideoFrames') != 0:
        return {'error': f"receiver dropped {summary.get('droppedVideoFrames')} video frames; those were never judged"}
    if summary.get('frames') != len(rows) or not rows:
        return {'error': f"receive summary says {summary.get('frames')} frames, the index has {len(rows)}"}
    if any('qaIdentity' not in row for row in rows):
        return {'error': 'capture rows carry no qaIdentity (ndi-receive.py too old)'}
    rows, duplicates = drop_duplicate_deliveries(rows)
    invalid = repeated = missing = reordered = 0
    first = last = previous = None
    for row in rows:
        identity = row['qaIdentity']
        if not isinstance(identity, int):
            invalid += 1
            continue
        if previous is not None:
            delta = identity - previous
            repeated += delta == 0
            reordered += delta < 0
            missing += max(0, delta - 1)
        first = identity if first is None else first
        last = previous = identity
    covers = span is not None and first is not None and first <= span[0] and last >= span[1]
    return {'samples': len(rows), 'firstIdentity': first, 'lastIdentity': last, 'invalid': invalid, 'repeated': repeated,
            'missing': missing, 'reordered': reordered, 'span': list(span) if span else None, 'covers': covers,
            'duplicateDeliveriesDropped': duplicates}


def ndi_program_row(verdict, proof):
    """NDI Program joins the per-frame identity judgment like the stream: PASS only with zero
    invalid, repeated, missing or reordered identities over a capture spanning the graphics timeline."""
    output = 'NDI Program'
    if verdict is None:
        return not_judged(output, 'ndi-program', 'no judge output')
    if _judge_error(verdict):
        return not_judged(output, 'ndi-program', 'judge could not run: ' + str(verdict['error']))
    first, last = verdict.get('firstIdentity'), verdict.get('lastIdentity')
    expected = (last - first + 1) if isinstance(first, int) and isinstance(last, int) else None
    problems = [f'{key}={verdict[key]}' for key in ('invalid', 'repeated', 'missing', 'reordered') if verdict.get(key)]
    refusal = hold_excuse_refusal_text(verdict)
    if problems and refusal:
        problems.append(refusal)
    duplicates = verdict.get('duplicateDeliveriesDropped') or []
    duplicate_note = (f"dropped {len(duplicates)} duplicate delivery at connect (rows "
                      f"{', '.join(str(d['row']) for d in duplicates)}: same identity and timecode as row 0)"
                      if duplicates else None)
    if problems:
        status, reason = FAIL, '; '.join(problems + ([duplicate_note] if duplicate_note else []))
    elif not verdict.get('covers'):
        status = NOT_JUDGED
        reason = (f"capture spans frames {first}..{last}, the graphics timeline needs {verdict.get('span')}"
                  if verdict.get('span') else 'no graphics timeline to bound the capture (graphics/intervals.json missing)')
    else:
        status, reason = PASS, None
    if status != FAIL and duplicate_note:
        reason = duplicate_note if reason is None else reason + '; ' + duplicate_note
    accepted = format_change_text(verdict)
    if status != FAIL and accepted:
        reason = accepted if reason is None else accepted + '; ' + reason
    return {'output': output, 'kind': 'ndi-program', 'sourceId': None, 'status': status, 'expected': expected,
            'decoded': verdict.get('samples'), 'missing': verdict.get('missing'), 'repeated': verdict.get('repeated'),
            'reordered': verdict.get('reordered'), 'invalid': verdict.get('invalid'), 'reason': reason, 'proof': proof}


def ftb_row(row, proof, plan_problems=()):
    """One graphics-ftb-verdict.py output as a drill row. Plan problems (a key
    transition the drill could not prove fits its 0.5 s cap) make the key NOT
    JUDGED, unless it already failed inside an FTB-steady window, which no
    transition touches."""
    status, reason = row.get('status'), row.get('reason')
    if plan_problems and row.get('kind') == 'ndi-key':
        steady_fail = status == FAIL and (row.get('firstFailure') or {}).get('window') == 'ftbSteady'
        if not steady_fail:
            said = f' (the verdict said {status}' + (f': {reason})' if reason else ')')
            status, reason = NOT_JUDGED, 'key windows not proven: ' + '; '.join(plan_problems) + said
    if status not in (PASS, FAIL, NOT_JUDGED):
        status, reason = NOT_JUDGED, f'unknown verdict status {status!r}'
    return {'output': 'FTB ' + str(row.get('output')), 'kind': 'graphics-ftb', 'sourceId': None, 'status': status,
            'expected': None, 'decoded': row.get('framesInFtb'), 'missing': None, 'repeated': None, 'reordered': None,
            'invalid': None, 'reason': reason, 'proof': proof,
            'coverage': row.get('coverage') or [], 'failedFrames': row.get('failedFrames')}


def ftb_rows_from_verdict(verdict, proof, plan_problems=()):
    """Every output of ftb-verdict.json as drill rows; an unreadable verdict proves nothing."""
    outputs = (verdict or {}).get('outputs') if isinstance(verdict, dict) else None
    if not outputs:
        return [not_judged('FTB outputs', 'graphics-ftb', 'graphics-ftb-verdict.py wrote no output rows')]
    return [ftb_row(row, proof, plan_problems) for row in outputs]


# ---------------------------------------------------------------- live judging

def read_json(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


KEY_OUTPUT = 'NDI key'  # graphics-ftb-verdict.py names the key row this


def ftb_output_names(enabled):
    """The outputs a -GraphicsFtb run judges under Fade to black, in summary order."""
    names = ['Program recording'] + (['Stream'] if enabled.get('stream') else []) + ['NDI Program']
    names += (['OS virtual camera'] if enabled.get('camera') else []) + [KEY_OUTPUT]
    return names


def judge_graphics_ftb(evidence, enabled, final, tools, record_module, finalized_ok, attempt, save):
    """(rows, supplementary, notes) for a -GraphicsFtb run: the NDI Program identity
    row, then one FTB row per output from graphics-ftb-verdict.py. An output that
    cannot be placed on the frame clock is NOT JUDGED with the reason, never PASS."""
    graphics, judges = evidence / 'graphics', evidence / 'judges'
    names = ftb_output_names(enabled)
    supplementary = {'captures': {}, 'clockOffsets': {}}
    notes = []
    ndi_module = load_module('ndi_receive_for_drill', 'ndi-receive.py')
    captures, loaded = {}, {}
    if (graphics / 'captures.json').exists():
        info = read_json(graphics / 'captures.json')
        for role in ('program', 'key'):
            if info.get(role):
                captures[role] = pathlib.Path(info['folder']) / f"{ndi_module.file_stem(info[role])}.ndjson"
    for role, label in (('program', 'NDI Program'), ('key', KEY_OUTPUT)):
        if role in captures:
            try:
                loaded[role] = ndi_capture_rows(captures[role])
                supplementary['captures'][label] = capture_facts(*loaded[role])
            except (OSError, ValueError) as error:
                supplementary['captures'][label] = {'error': str(error)}
    intervals = None
    if (graphics / 'intervals.json').exists():
        try:
            intervals = read_json(graphics / 'intervals.json')
        except ValueError as error:
            notes.append(f'graphics/intervals.json unreadable: {error}')
    span = timeline_frames(intervals) if intervals else None

    if 'program' in loaded:
        identity, proof = attempt('ndi-program.json', lambda: ndi_identity_verdict(*loaded['program'], span))
        switches_path = evidence / 'canvas-switches.json'
        if switches_path.exists():
            # #1674: NDI sends the buffer's held repeats too; excuse exactly the counted ones.
            identities = [row.get('qaIdentity') if isinstance(row.get('qaIdentity'), int) else None
                          for row in drop_duplicate_deliveries(loaded['program'][1])[0]]
            switches = read_json(switches_path)
            identity = apply_counted_repeats(identity, identities, switch_held_deliveries(switches))
            identity = accept_format_change_loss(identity, identities, switches)
        ndi_row = ndi_program_row(identity, proof)
    else:
        reason = (supplementary['captures'].get('NDI Program') or {}).get('error') or 'no NDI Program capture (graphics/captures.json)'
        ndi_row = not_judged('NDI Program', 'ndi-program', reason)
    if intervals is None:
        reason = 'the graphics timeline did not complete (graphics/intervals.json missing or unreadable)'
        return [ndi_row] + [not_judged('FTB ' + name, 'graphics-ftb', reason) for name in names], supplementary, notes

    fps = int(intervals['fps'])
    plan_problems = list(intervals.get('planProblems') or [])
    if plan_problems:
        notes.append('Graphics timeline: ' + '; '.join(plan_problems))
    offsets, excluded, programs = {}, {}, []
    if 'program' in loaded:
        try:
            # Fitted over the graphics timeline span only; the identity row (above) needs no clock fit.
            fit = ndi_clock_offset(loaded['program'][1], fps, fit_span(intervals))
            # The key carries its fill frame's timecode: the Program offset places it too,
            # once every key timecode is shown to be a Program frame time.
            offsets['NDI Program'] = fit['offsetSeconds']
            supplementary['clockOffsets']['NDI Program'] = fit
            programs.append(('NDI Program', str(captures['program'])))
            if 'key' in loaded:
                off_program = key_on_program_frames(loaded['program'][1], loaded['key'][1])
                if off_program:
                    excluded[KEY_OUTPUT] = 'cannot place the key on the frame clock: ' + off_program
                else:
                    offsets[KEY_OUTPUT] = fit['offsetSeconds']
            else:
                offsets[KEY_OUTPUT] = fit['offsetSeconds']
        except ValueError as error:
            excluded['NDI Program'] = str(error)
            excluded[KEY_OUTPUT] = 'cannot place the key on the frame clock: ' + str(error)
    else:
        excluded['NDI Program'] = ndi_row['reason']
        excluded[KEY_OUTPUT] = 'no NDI Program capture to place the key on the frame clock'
    if 'key' not in captures and KEY_OUTPUT not in excluded:
        excluded[KEY_OUTPUT] = 'no NDI key capture (graphics/captures.json)'
    videos = [('Program recording', final.get('recording', {}).get('artifactPath') if finalized_ok else None,
               'recording did not finalize or has no artifact path')]
    if enabled.get('stream'):
        received = evidence / 'stream-received.ts'
        videos.append(('Stream', str(received) if received.exists() and received.stat().st_size else None,
                       'local SRT sink wrote no transport stream'))
    for name, path, missing in videos:
        if not path:
            excluded[name] = missing
            continue
        try:
            offset, deviation = video_counter_offset(path, fps, tools['ffmpeg'], tools['ffprobe'], record_module.decode_rows)
            offsets[name] = offset
            supplementary['clockOffsets'][name] = {'offsetSeconds': offset, 'maxDeviationMs': deviation,
                                                   'frames': OFFSET_PROBE_FRAMES, 'fitted': f'its first {OFFSET_PROBE_FRAMES} frames'}
            programs.append((name, path))
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            excluded[name] = 'cannot place it on the frame clock: ' + str(error)
    vcam_row = None
    if enabled.get('camera'):
        vcam_row = judge_vcam_sampled(evidence, intervals, fps, attempt)

    judged = [name for name, _ in programs] + ([KEY_OUTPUT] if KEY_OUTPUT not in excluded else [])
    save('ftb-intervals.json', dict(intervals, offsets=offsets, outputs=[{'name': n, 'fps': f'{fps}/1'} for n in judged]))
    by_name = {}
    if judged:
        argv = ['--intervals', str(judges / 'ftb-intervals.json'), '--out', str(judges / 'ftb')]
        for name, path in programs:
            argv += ['--program', f'{name}={path}']
        if KEY_OUTPUT not in excluded:
            argv += ['--ndi-key', str(captures['key'])]
        ftb_module = load_module('graphics_ftb_verdict', 'graphics-ftb-verdict.py')

        def run_verdict():
            try:
                return {'exitCode': ftb_module.main(argv)}
            except SystemExit as stop:  # argparse refusing the arguments proved nothing
                return {'error': f'graphics-ftb-verdict.py exited {stop.code}'}
        attempt('ftb-run.json', run_verdict)
        verdict_file = judges / 'ftb' / 'ftb-verdict.json'
        verdict = read_json(verdict_file) if verdict_file.exists() else None
        for row in ftb_rows_from_verdict(verdict, 'judges/ftb/ftb-verdict.json', plan_problems):
            by_name[row['output'][len('FTB '):]] = row
    for name, reason in excluded.items():
        by_name[name] = not_judged('FTB ' + name, 'graphics-ftb', reason)
    if vcam_row is not None:
        by_name['OS virtual camera'] = vcam_row
    rows = [ndi_row] + [by_name.get(name) or not_judged('FTB ' + name, 'graphics-ftb', 'graphics-ftb-verdict.py did not judge it')
                        for name in names]
    return rows, supplementary, notes


def judge_vcam_sampled(evidence, intervals, fps, attempt):
    """The vcam's FTB row from the OS camera receiver's sampled points (SAMPLED)."""
    receiver = evidence / 'os-camera' / 'receiver.ndjson'
    sampling_file = evidence / 'graphics' / 'vcam-sampling.json'
    if not sampling_file.exists():
        return not_judged('FTB OS virtual camera', 'graphics-ftb', VCAM_FTB_REASON)
    if not receiver.exists():
        return not_judged('FTB OS virtual camera', 'graphics-ftb', 'vcam: SAMPLED, but os-camera/receiver.ndjson is missing')
    sampling = read_json(sampling_file)
    rows = [json.loads(line) for line in receiver.read_text(encoding='utf-8').splitlines() if line.strip()]
    ftb_module = load_module('graphics_ftb_verdict_vcam', 'graphics-ftb-verdict.py')
    verdict, proof = attempt('ftb-vcam-sampled.json', lambda: vcam_sampled_verdict(rows, sampling, intervals, fps, ftb_module))
    return vcam_sampled_row(verdict, proof)


def _in_box(point, box):
    return box['x'] <= point[0] < box['x'] + box['width'] and box['y'] <= point[1] < box['y'] + box['height']


def vcam_sampled_verdict(rows, sampling, intervals, fps, ftb):
    """Fade to black on the virtual camera from sampled points (coordinator ruling, Task 6.5 fix round 0).

    The OS camera receiver (corevideo-shared-camera-receiver --picture-points) records the delivered
    NV12 luma at fixed points of every frame, plus the frame's QA counter, so a frame's timeline second
    is identity / fps with no offset. The same coverage rules as every other output apply
    (graphics-ftb-verdict.py: the expected rate, no gap). Rules:
      - every sampled point in every FTB-steady frame is Y <= 18, else FAIL;
      - in every graphic-on frame outside FTB-steady and the transitions, at least one in-box sample is
        brighter than black, so a sampler blind to the graphic is NOT JUDGED, never PASS;
      - at least 64 samples lie in the graphic's box.
    Not full-frame: a leak between the sampled points is not seen."""
    header = next((row for row in rows if row.get('schema')), None)
    completion = next((row for row in rows if 'complete' in row and 'sample' not in row), None)
    points = [tuple(p) for p in (header or {}).get('picturePoints') or []]
    box = sampling.get('box') or {}
    in_box = [i for i, p in enumerate(points) if box and _in_box(p, box)]
    facts = {'points': len(points), 'inBox': len(in_box), 'framesJudged': 0, 'framesInFtb': 0, 'framesGraphicOn': 0,
             'failedFrames': 0, 'firstFailure': None, 'blindFrame': None, 'coverage': []}

    def not_judged_because(reason):
        return dict(facts, status=NOT_JUDGED, problem=reason)

    if header is None or header.get('receiverMode') != 'os-camera':
        return not_judged_because('no OS camera receiver header')
    if points != [tuple(p) for p in sampling.get('points') or []]:
        return not_judged_because('the receiver sampled other points than graphics/vcam-sampling.json declares')
    if completion is None or completion.get('complete') is not True or completion.get('frameFailures'):
        return not_judged_because(f'receiver did not complete cleanly: {completion}')
    if len(in_box) < VCAM_MIN_IN_BOX:
        return not_judged_because(f'only {len(in_box)} samples in the graphic box; {VCAM_MIN_IN_BOX} needed')
    try:
        parsed = ftb.parse_intervals(dict(intervals, offsets={}, outputs=[{'name': 'OS virtual camera', 'fps': f'{fps}/1'}]))
    except ValueError as error:
        return not_judged_because(f'intervals invalid: {error}')
    if not parsed['ftbSteady'] or not parsed['graphicOn']:
        return not_judged_because('the vcam needs at least one FTB-steady and one graphic-on window')
    times, failures = [], []
    for row in (r for r in rows if 'sample' in r):
        identity, luma = row.get('identity'), row.get('pictureLuma')
        if not isinstance(identity, int):
            continue  # cannot be placed on the timeline: the coverage rules see the hole
        if not isinstance(luma, str) or len(luma) != 2 * len(points):
            return not_judged_because(f"sample {row.get('sample')} carries no luma for every point")
        values = bytes.fromhex(luma)
        t = identity / fps
        times.append(t)
        facts['framesJudged'] += 1
        if ftb._inside(parsed['ftbSteady'], t) is not None:
            facts['framesInFtb'] += 1
            worst = max(range(len(values)), key=values.__getitem__)
            if values[worst] > ftb.MAX_FTB_Y:
                failures.append(identity)
                if facts['firstFailure'] is None:
                    facts['firstFailure'] = {'identity': identity, 'seconds': round(t, 6), 'x': points[worst][0],
                                             'y': points[worst][1], 'luma': values[worst], 'inBox': worst in in_box}
            continue
        if ftb._inside(parsed['transitions'], t) is not None:
            continue
        if ftb._inside(parsed['graphicOn'], t) is not None:
            facts['framesGraphicOn'] += 1
            if facts['blindFrame'] is None and all(values[i] <= ftb.MAX_FTB_Y for i in in_box):
                facts['blindFrame'] = identity
    facts['failedFrames'] = len(failures)
    if failures:
        first = facts['firstFailure']
        where = ' in the graphic box' if first['inBox'] else ''
        return dict(facts, status=FAIL, problem=(
            f"{len(failures)} FTB-steady frame(s) show picture over black at a sampled point; first at frame "
            f"{first['identity']} ({first['seconds']:g} s), point ({first['x']}, {first['y']}){where} "
            f"Y={first['luma']} > {ftb.MAX_FTB_Y}"))
    try:
        declared = Fraction(header['fpsNumerator'], header['fpsDenominator']) if header.get('fpsNumerator') else None
        period = ftb.check_rate(Fraction(fps), declared, 'the receiver header (fpsNumerator/fpsDenominator)', times)
        facts['coverage'] = [ftb.window_coverage(times, period, window, name) for name, windows in
                             (('FTB-steady', parsed['ftbSteady']), ('graphic-on', parsed['graphicOn'])) for window in windows]
    except (ftb.NotJudged, ZeroDivisionError, TypeError) as reason:
        return not_judged_because(str(reason))
    if facts['framesGraphicOn'] == 0:
        return not_judged_because('no graphic-on frame outside the transitions, so the samples never had to see the graphic')
    if facts['blindFrame'] is not None:
        return not_judged_because(f"the samples did not see the graphic at frame {facts['blindFrame']} (every in-box "
                                  'sample black); a sampler blind to the graphic cannot pass')
    return dict(facts, status=PASS, problem=None)


def vcam_sampled_row(verdict, proof):
    """The vcam FTB row. Its reason always says it is SAMPLED, not full-frame."""
    if verdict is None or _judge_error(verdict):
        return not_judged('FTB OS virtual camera', 'graphics-ftb',
                          'vcam: SAMPLED judge could not run: ' + str((verdict or {}).get('error')))
    label = f"vcam: SAMPLED ({verdict['points']} points, {verdict['inBox']} in graphic box), not full-frame"
    return {'output': 'FTB OS virtual camera', 'kind': 'graphics-ftb', 'sourceId': None, 'status': verdict['status'],
            'expected': None, 'decoded': verdict.get('framesInFtb'), 'missing': None, 'repeated': None, 'reordered': None,
            'invalid': None, 'reason': label + (f"; {verdict['problem']}" if verdict.get('problem') else ''), 'proof': proof,
            'coverage': verdict.get('coverage') or [], 'failedFrames': verdict.get('failedFrames'),
            'sampled': {'points': verdict['points'], 'inBox': verdict['inBox']}}


def run(evidence):
    drill = read_json(evidence / 'drill.json')
    judges = evidence / 'judges'
    judges.mkdir(exist_ok=True)
    seconds = int(drill['seconds'])
    tools = drill['tools']
    enabled = dict(drill['outputs'])
    if isinstance(enabled.get('iso'), str):  # a one-ISO drill.json written before the array fix
        enabled['iso'] = [enabled['iso']]
    notes = list(drill.get('notes', []))
    skipped = [name for name, on in (('Stream', enabled.get('stream')), ('OS virtual camera', enabled.get('camera'))) if not on]
    # A -NoWebcam run (drill.json webcamExercised false) is reported as NOT
    # EXERCISED: a source that was never on the bench, not an output that was
    # skipped. It never changes the outputs' verdict.
    not_exercised = ['Webcam source'] if drill.get('webcamExercised') is False else []
    context = {'seconds': seconds, 'workload': drill.get('workload'), 'skipped': skipped, 'notExercised': not_exercised,
               'notes': notes, 'supplementary': {}}

    def save(name, value):
        (judges / name).write_text(json.dumps(value, indent=2), encoding='utf-8')
        return 'judges/' + name

    def attempt(name, call):
        print(f'Judging {name}', flush=True)
        try:
            value = call()
        except Exception as error:  # a judge that raised proved nothing
            value = {'error': f'{type(error).__name__}: {error}'}
        return value, save(name, value)

    planned = [('Program recording', 'program')] + [('ISO ' + s, 'iso') for s in enabled.get('iso', [])]
    if enabled.get('camera'):
        planned.append(('OS virtual camera', 'os-camera'))
    if enabled.get('stream'):
        planned.append(('Stream', 'stream'))
    graphics_ftb = bool((drill.get('graphicsFtb') or {}).get('enabled'))
    if graphics_ftb:
        planned.append(('NDI Program', 'ndi-program'))
        planned += [('FTB ' + name, 'graphics-ftb') for name in ftb_output_names(enabled)]

    failure_file = evidence / 'collection-failure.json'
    if failure_file.exists():
        context['collectionFailure'] = read_json(failure_file).get('error', 'unknown')
        rows = [not_judged(name, kind, 'live collection aborted before the interval completed') for name, kind in planned]
        return aggregate(rows, context)
    for required in ('measurement.json', 'finalized.json'):
        if not (evidence / required).exists():
            context['collectionFailure'] = f'{required} was not written'
            return aggregate([not_judged(name, kind, f'{required} missing') for name, kind in planned], context)

    measurement = read_json(evidence / 'measurement.json')
    final = read_json(evidence / 'finalized.json')
    start, end = int(measurement['start']['qpc']), int(measurement['end']['qpc'])
    frequency = int(measurement['qpcFrequency'])
    context['throughoutFailures'] = throughout_failures(measurement)
    missing_flags = [flag for flag in REQUIRED_FLAGS + (GRAPHICS_FTB_REQUIRED_FLAGS if graphics_ftb else ())
                     if flag not in measurement]
    if missing_flags:
        context['throughoutFailures'] += [flag + ' (not recorded)' for flag in missing_flags]
    software_isos = set(software_iso_sources(measurement))
    notes.extend(software_iso_notes(measurement))
    trace = evidence / 'arrival-trace.bin'
    ffmpeg, ffprobe = tools['ffmpeg'], tools['ffprobe']
    finalized_ok = bool(final.get('recording', {}).get('lifecycle', {}).get('finalized'))
    trace_ok = bool(final.get('deliveryEvidence', {}).get('captureComplete')) and trace.exists()
    record_module = load_module('record_pixels', 'recording-pixel-verdict.py')
    iso_module = load_module('iso_pixels', 'iso-pixel-verdict.py')
    rows = []

    # OS camera first: its bounded identities bound the Program recording and stream.
    bounds = None
    camera = None
    if enabled.get('camera'):
        receiver = evidence / 'os-camera' / 'receiver.ndjson'
        result = evidence / 'os-camera' / 'result.json'
        if not receiver.exists() or not result.exists():
            rows.append(not_judged('OS virtual camera', 'os-camera', 'receiver evidence missing'))
        elif read_json(result).get('exitCode') != 0:
            rows.append(not_judged('OS virtual camera', 'os-camera', 'receiver exited with ' + str(read_json(result).get('exitCode'))))
        else:
            start_us, end_us = start * 1_000_000 // frequency, -(-end * 1_000_000 // frequency)
            script = ("import {readFileSync} from 'node:fs';"
                      "import {judgeCameraPixels} from '" + (HERE / 'camera-pixel-receiver.mjs').as_uri() + "';"
                      "const r=judgeCameraPixels(readFileSync(process.argv[1],'utf8'),{warmupSeconds:0,"
                      "minimumSeconds:Number(process.argv[2]),startHostUs:Number(process.argv[3]),endHostUs:Number(process.argv[4])});"
                      "console.log(JSON.stringify(r));")
            camera, proof = attempt('os-camera.json', lambda: json.loads(subprocess.run(
                [tools['node'], '--input-type=module', '-e', script, str(receiver), str(seconds), str(start_us), str(end_us)],
                capture_output=True, text=True, check=True).stdout))
            samples = [json.loads(line) for line in receiver.read_text(encoding='utf-8').splitlines() if line.strip()]
            switches_path = evidence / 'canvas-switches.json'
            if switches_path.exists():
                camera = apply_counted_camera_repeats(camera, samples, start_us, end_us,
                                                      switch_held_deliveries(read_json(switches_path)))
            window = camera.get('measurement', {}) if isinstance(camera, dict) else {}
            covers = bool(camera.get('coverage', {}).get('complete') and window.get('includesEndpointBrackets')
                          and window.get('startHostUs') == start_us and window.get('endHostUs') == end_us) if isinstance(camera, dict) else False
            rows.append(camera_row(camera, proof, covers, (evidence / 'camera-serving-identity.json').exists()))
            bounds = bounded_camera_identities(samples, start_us, end_us)
            if bounds:
                save('bounded-program-identities.json', {'first': bounds[0], 'last': bounds[1], 'samples': bounds[2],
                     'basis': 'Independent OS receiver arrivals within the declared QPC interval'})
    if bounds is None:
        notes.append('Program recording and stream judged over their whole files: no OS camera interval was available to bound them.')
    if enabled.get('stream'):
        stop_path, sink_path = evidence / 'stream-stop.json', evidence / 'srt-sink-stopped.json'
        try:
            notes.extend(stream_stop_notes(read_json(stop_path) if stop_path.exists() else None,
                                           read_json(sink_path) if sink_path.exists() else None))
        except ValueError as error:
            notes.append(f'stream stop records unreadable: {error}')
    first, last = (bounds[0], bounds[1]) if bounds else (None, None)

    # #1612: the mismatch configurations. Each output is judged at its own render size, its
    # counter scaled from the Program canvas it was painted on.
    sizes = drill.get('renderSizes') or {}
    canvas_width, canvas_height = parse_size(sizes.get('canvas'))
    record_width, record_height = parse_size(sizes.get('recording'))
    stream_width, stream_height = parse_size(sizes.get('stream'))
    # A live canvas change: the counter is painted at each canvas width in turn, so every
    # frame is decoded under every width the run used (never one locked layout).
    live = [parse_size(step.get('canvas'))[0] for step in (sizes.get('liveCanvasChange') or [])]
    program_widths = sorted({canvas_width, *live}) if live else None
    live_heights = [parse_size(step.get('canvas'))[1] for step in (sizes.get('liveCanvasChange') or [])]
    program_height = max([canvas_height, *live_heights])
    if sizes:
        rows.append(render_size_row(evidence / 'render-sizes.json'))

    program_path = final.get('recording', {}).get('artifactPath')
    if not finalized_ok:
        rows.insert(0, not_judged('Program recording', 'program', 'recording did not finalize'))
    elif not program_path:
        rows.insert(0, recording_row('Program recording', 'program', {'error': 'no Program artifact path in finalized snapshot'}, None, False))
    else:
        program_identities = []
        verdict, proof = attempt('program.json', lambda: record_module.judge(
            program_path, ffmpeg, ffprobe, seconds, first, last, width=record_width, height=record_height,
            program_width=canvas_width, program_widths=program_widths, program_height=program_height,
            samples_out=program_identities))
        switches_path = evidence / 'canvas-switches.json'
        if live and switches_path.exists():
            switches = read_json(switches_path)
            excused = apply_counted_repeats(verdict, program_identities, switch_held_deliveries(switches))
            if excused is not verdict and 'holdExcuseRefused' not in excused:
                save('program-counted-holds.json', {'heldExcused': excused['heldExcused'], 'windows': excused['heldWindows'],
                     'rule': '#1674: a missed Program slot is a counted held repeat (#1038)'})
            verdict = accept_format_change_loss(excused, program_identities, switches)
        admissions, _ = attempt('program-source-admission.json', lambda: json.loads(subprocess.run(
            [tools['node'], str(HERE / 'program-source-admission-capture.mjs'), str(evidence / 'samples.ndjson'),
             str(evidence / 'measurement.json'), *drill.get('programSourceIds', [])],
            capture_output=True, text=True, check=True).stdout))
        rows.insert(0, gate_program_admissions(recording_row('Program recording', 'program', verdict, proof, bounds is not None), admissions))

    tracks = {row.get('sourceId'): row for row in final.get('recording', {}).get('streams', []) if row.get('kind') == 'iso'}
    for source in enabled.get('iso', []):
        track = tracks.get(source)
        if not finalized_ok:
            rows.append(not_judged('ISO ' + source, 'iso', 'recording did not finalize', source))
        elif track is None or not track.get('path'):
            rows.append(with_encoder({**not_judged('ISO ' + source, 'iso', 'ISO track missing from the finalized recording', source), 'status': FAIL},
                                     'software' if source in software_isos else None))
        elif not trace_ok:
            rows.append(not_judged('ISO ' + source, 'iso', 'delivery trace incomplete or missing', source))
        else:
            name = 'iso-' + source.replace(':', '_') + '.json'
            held_frames = int(track.get('heldFrames') or 0)
            tail_frames = int(track.get('tailFrames') or 0)
            frame_rate = float(track.get('frameRate') or 0)
            verdict, proof = attempt(name, lambda: iso_module.judge(track['path'], str(trace), source, start, end, seconds,
                                                                    ffmpeg, ffprobe, held_frames, tail_frames, frame_rate))
            rows.append(with_encoder(iso_row(source, verdict, proof), 'software' if source in software_isos else None))

    samples_path = evidence / 'samples.ndjson'
    if samples_path.exists():
        sample_rows = [json.loads(line.lstrip('\ufeff')) for line in samples_path.read_text(encoding='utf-8').splitlines()
                       if line.strip()]
        if any(x.get('destination') == 'ndi' for r in sample_rows for x in (r.get('senders') or [])):
            ndi_sender, proof = attempt('ndi-sender.json', lambda: ndi_sender_verdict(sample_rows, start, end))
            rows.append(ndi_sender_row(ndi_sender, proof))

    if enabled.get('stream'):
        received = evidence / 'stream-received.ts'
        if not received.exists() or received.stat().st_size == 0:
            rows.append(not_judged('Stream', 'stream', 'local SRT sink wrote no transport stream'))
        else:
            stream_identities = []
            verdict, proof = attempt('stream.json', lambda: record_module.judge(
                str(received), ffmpeg, ffprobe, seconds, first, last, width=stream_width, height=stream_height,
                program_width=canvas_width, program_widths=program_widths, program_height=program_height,
                samples_out=stream_identities))
            switches_path = evidence / 'canvas-switches.json'
            if live and switches_path.exists():
                switches = read_json(switches_path)
                excused = apply_counted_switch_holds(verdict, stream_identities, switches)
                if excused is not verdict and 'holdExcuseRefused' not in excused:
                    save('stream-counted-holds.json', {'heldExcused': excused['heldExcused'],
                         'windows': excused['heldWindows'], 'rule': 'owner ruling #1038: held frames pass when counted'})
                verdict = accept_format_change_loss(excused, stream_identities, switches)
            rows.append(recording_row('Stream', 'stream', verdict, proof, bounds is not None))

    if graphics_ftb:
        ftb_rows, facts, ftb_notes = judge_graphics_ftb(evidence, enabled, final, tools, record_module, finalized_ok, attempt, save)
        rows.extend(ftb_rows)
        notes.extend(ftb_notes)
        context['supplementary']['graphicsFtb'] = facts

    # Supplementary, never part of the overall verdict.
    if trace_ok and drill.get('programSourceIds'):
        delivery_module = load_module('delivery_trace', 'delivery-trace.py')
        deadlines, _ = attempt('program-deadlines.json', lambda: delivery_module.judge(
            trace, 0, seconds, start_ticks=start, end_ticks=end, require_program_deadlines=True,
            require_exact_source_selection=True, expected_source_ids=drill['programSourceIds']))
        context['supplementary']['programGpuDeadlines'] = deadlines.get('result', 'NOT JUDGED') if isinstance(deadlines, dict) else 'NOT JUDGED'
    return aggregate(rows, context)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('evidence', type=pathlib.Path)
    args = parser.parse_args()
    evidence = args.evidence.resolve()
    try:
        verdict = run(evidence)
    except Exception as error:  # never leave a drill without a verdict file
        verdict = aggregate([], {'collectionFailure': f'judge orchestration failed: {error}',
                                 'notes': [traceback.format_exc(limit=3)]})
    (evidence / 'verdict.json').write_text(json.dumps(verdict, indent=2), encoding='utf-8')
    text = summary_text(verdict)
    (evidence / 'summary.txt').write_text(text, encoding='utf-8')
    sys.stdout.write(text)
    return 0 if verdict['overall'] == PASS else 1


if __name__ == '__main__':
    raise SystemExit(main())
