import importlib.util
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location(
    "mac_show_drill", Path(__file__).resolve().parents[1] / "mac-show-drill.py"
)
drill = importlib.util.module_from_spec(spec)
spec.loader.exec_module(drill)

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
