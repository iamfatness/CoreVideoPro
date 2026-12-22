#!/usr/bin/env bash
# CVP Remote video: live WHIP -> MediaMTX -> WHEP -> headless Chrome measurement
# (docs/reference/remote-video-whip.md). Owner data is isolated; only processes
# this script starts are stopped.
#   run-whip-live.sh <run> [phases] [seconds]
#   phases: comma list of fps:kbps:lossPercent (default 30:4000:0,60:6000:0,60:6000:2,60:6000:5)
set -u
RUN=${1:-run1}
PHASES=${2:-30:4000:0,60:6000:0,60:6000:2,60:6000:5}
SECONDS_PER_PHASE=${3:-30}
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
TOOLS=${CVP_WEBRTC_TOOLS:-/d/dev/cvp-webrtc-tools}
EVD=/d/dev/cvp-webrtc-evidence/$RUN
WIN_EVD="D:\\dev\\cvp-webrtc-evidence\\$RUN"
mkdir -p "$EVD/localappdata" "$EVD/appdata" "$EVD/vcam" "$EVD/temp" "$EVD/results" "$EVD/profiles"
export LOCALAPPDATA="$WIN_EVD\\localappdata"
export APPDATA="$WIN_EVD\\appdata"
export COREVIDEO_APP_DATA_DIR="$WIN_EVD\\localappdata\\CoreVideoPro"
export COREVIDEO_VCAM_SHM_DIR="$WIN_EVD\\vcam"
export TEMP="$WIN_EVD\\temp" TMP="$WIN_EVD\\temp"
case "$LOCALAPPDATA$APPDATA$COREVIDEO_VCAM_SHM_DIR$TEMP" in
  *cvp-webrtc-evidence*cvp-webrtc-evidence*cvp-webrtc-evidence*cvp-webrtc-evidence*) ;;
  *) echo "PREFLIGHT FAILED: data dirs not isolated"; exit 2;;
esac
echo "preflight ok LOCALAPPDATA=$LOCALAPPDATA APPDATA=$APPDATA VCAM=$COREVIDEO_VCAM_SHM_DIR"
tasklist //FI "IMAGENAME eq corevideo-native.exe" | grep -i corevideo-native > "$EVD/owner-core-before.txt" && \
  echo "note: an owner corevideo-native.exe is running; it is left alone (this harness opens no devices)"

"$TOOLS/mediamtx/mediamtx.exe" "$HERE/mediamtx-local.yml" > "$EVD/mediamtx.log" 2>&1 &
MTX=$!
node "$HERE/measure-server.mjs" "$WIN_EVD\\results" 8899 > "$EVD/measure-server.log" 2>&1 &
NODE=$!
sleep 2
grep -q "listeners on 127.0.0.1:8889" "$EVD/mediamtx.log" || { echo "MediaMTX did not start"; cat "$EVD/mediamtx.log"; }

nvidia-smi --query-gpu=timestamp,utilization.gpu,utilization.encoder,encoder.stats.sessionCount,encoder.stats.averageLatency \
  --format=csv,noheader,nounits -lms 500 > "$EVD/gpu.csv" &
SMI=$!

export COREVIDEO_WHIP_LIVE=1
export COREVIDEO_WHIP_URL=http://127.0.0.1:8889/cvp/whip
export COREVIDEO_WHIP_PAGE=http://127.0.0.1:8899/whep-measure.html
export COREVIDEO_WHIP_RESULTS="$WIN_EVD\\results"
export COREVIDEO_WHIP_PROFILE_ROOT="$WIN_EVD\\profiles"
export COREVIDEO_WHIP_PHASES="$PHASES"
export COREVIDEO_WHIP_SECONDS="$SECONDS_PER_PHASE"
"$REPO/native/build-dev/corevideo-native-tests.exe" "--gtest_filter=WhipLiveHarness.Measure*" \
  > "$EVD/harness.out" 2> "$EVD/harness.log"
echo "test exit $?"

kill $SMI 2>/dev/null
for pid in $MTX $NODE; do
  winpid=$(cat /proc/$pid/winpid 2>/dev/null)
  kill $pid 2>/dev/null
  [ -n "$winpid" ] && taskkill //F //PID "$winpid" >/dev/null 2>&1
done
grep "\[whip-live\]\|MISSING\|FAILED\|OK \]" "$EVD/harness.log" "$EVD/harness.out" | cut -c1-900
node "$HERE/summarize.mjs" "$EVD/results" "$EVD/gpu.csv" "$EVD/harness.log" | tee "$EVD/summary.txt"
