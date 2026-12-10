import importlib.util
from pathlib import Path
import subprocess
import sys
import time
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location(
    "mac_show_drill", Path(__file__).resolve().parents[1] / "mac-show-drill.py"
)
drill = importlib.util.module_from_spec(spec)
spec.loader.exec_module(drill)


class StrictTilesTrafficTests(unittest.TestCase):
    def test_meter_step_needs_a_new_sequence_after_the_command(self):
        older_loud = drill.MeterSample(sequence=7, received_at=12.02, peak_dbfs=-16)
        early = drill.MeterSample(sequence=8, received_at=11.99, peak_dbfs=-16)
        still_quiet = drill.MeterSample(sequence=9, received_at=12.03, peak_dbfs=-55)
        changed = drill.MeterSample(sequence=10, received_at=12.08, peak_dbfs=-16)
        rows = [older_loud, early, still_quiet, changed]
        self.assertIsNone(drill.first_meter_step(rows[:-1], 7, 12, lambda peak: peak > -36))
        observed = drill.first_meter_step(rows, 7, 12, lambda peak: peak > -36)
        self.assertIs(observed, changed)
        self.assertAlmostEqual((observed.received_at - 12) * 1000, 80)

    def test_meter_samples_use_the_measured_master_bus(self):
        event = {
            "type": "audio-meters", "audioObservation": {"sequence": 42},
            "audioRoutingMatrix": {"busTaps": [{"busId": "stream", "peakDbfs": 0, "frames": 960},
                                               {"busId": "master", "peakDbfs": -18, "frames": 960}]},
        }
        sample = drill.MeterSample.parse(event, 12.5)
        self.assertEqual((sample.sequence, sample.received_at, sample.peak_dbfs), (42, 12.5, -18))
        event["audioRoutingMatrix"]["busTaps"][1]["frames"] = 0
        self.assertIsNone(drill.MeterSample.parse(event, 12.5))

    def test_strict_audio_uses_real_meeting_pcm_and_routes_to_both_outputs(self):
        spine = drill.strict_audio_spine()
        self.assertTrue(spine["startCapture"])
        self.assertEqual(spine["subscriptions"],
                         [{"participantId": "101", "kind": "meeting-audio", "purpose": "program", "priority": 0}])
        routes = drill.strict_audio_routes()
        self.assertEqual({send["sourceId"] for send in routes["sends"]}, {"zoom-mix"})
        self.assertEqual({send["busId"] for send in routes["sends"]}, {"master", "stream"})

    def test_takes_alternate_distinct_tiles_without_removing_sources(self):
        members = ["zoom:101", "zoom:102"]
        traffic = drill.StrictTilesTraffic(members, "rounded-glow")
        initial = traffic.scene("set-preview-scene", traffic.preview)
        first = traffic.take(10)
        self.assertEqual(first[0]["operationId"], "drill-take-10")
        self.assertEqual([row["type"] for row in first],
                         ["begin-take-transition", "load-scene-graph", "set-preview-scene"])
        self.assertEqual(first[1]["tiles"], initial["tiles"])
        self.assertNotEqual(first[1]["tiles"]["style"], first[2]["tiles"]["style"])
        self.assertEqual(first[1]["tiles"]["members"], members)
        self.assertEqual(first[2]["tiles"]["members"], members)
        second = traffic.take(20)
        self.assertEqual(second[1]["sceneId"], first[2]["sceneId"])
        self.assertEqual(second[2]["sceneId"], first[1]["sceneId"])


FAKE_CORE = """
import json
import sys

late_id = None
for line in sys.stdin:
    request = json.loads(line)
    if request["type"] == "late":
        late_id = request["id"]
        continue
    if late_id is not None:
        print(json.dumps({"id": late_id, "snapshot": {"marker": "late reply"}}), flush=True)
        late_id = None
    if request["type"] == "flush-late":
        print(json.dumps({"type": "late-flushed"}), flush=True)
        continue
    response = {"id": request["id"], "snapshot": {
        "payload": "x" * 330000,
        "nativeDiagnostics": {"logDropped": 7},
    }}
    print(json.dumps(response), flush=True)
"""


class DrillReplyLifetimeTests(unittest.TestCase):
    def setUp(self):
        spawn = subprocess.Popen

        def spawn_fixture(_argv, **kwargs):
            return spawn([sys.executable, "-c", FAKE_CORE], **kwargs)

        with patch.object(drill.subprocess, "Popen", side_effect=spawn_fixture):
            self.core = drill.Core("unused")
        self.addCleanup(self.core.kill)

    def test_consumed_replies_do_not_accumulate(self):
        for i in range(6):
            response = self.core.sync([], i)
            self.assertEqual(len(response["snapshot"]["payload"]), 330000)
        self.assertEqual(len(self.core.request_evidence), 6)
        observed = self.core.request_evidence[-1]
        self.assertEqual(observed["nativeLog"]["logDropped"], 7)
        self.assertIsNotNone(observed["readerParseMs"])
        self.assertGreaterEqual(observed["callerAfterReaderMs"], 0)
        self.assertEqual(len(self.core.responses), 0)
        self.assertEqual(len(self.core.response_times), 0)

    def test_late_reply_does_not_stay_cached_or_replace_the_next_reply(self):
        self.assertIsNone(self.core.request({"type": "late"}, timeout=0))
        response = self.core.sync([], 1)
        self.assertEqual(response["id"], "drill-2")
        self.assertTrue(self.core.request_evidence[0]["timedOut"])
        self.assertFalse(self.core.request_evidence[1]["timedOut"])
        self.assertEqual(len(self.core.responses), 0)
        self.assertEqual(len(self.core.response_times), 0)

    def test_reply_arriving_during_timeout_reporting_has_no_reader_timing(self):
        observe_request = self.core._observe_request

        def report_after_late_reply(*args):
            self.core.proc.stdin.write('{"type":"flush-late"}\n')
            self.core.proc.stdin.flush()
            deadline = time.monotonic() + 2
            while not self.core.events and time.monotonic() < deadline:
                time.sleep(0.001)
            self.assertEqual(self.core.events[-1]["type"], "late-flushed")
            observe_request(*args)

        with patch.object(self.core, "_observe_request", side_effect=report_after_late_reply):
            self.assertIsNone(self.core.request({"type": "late"}, timeout=0))
        observed = self.core.request_evidence[0]
        self.assertTrue(observed["timedOut"])
        self.assertIsNone(observed["readerReceivedMs"])
        self.assertIsNone(observed["readerParseMs"])
        self.assertIsNone(observed["callerAfterReaderMs"])
