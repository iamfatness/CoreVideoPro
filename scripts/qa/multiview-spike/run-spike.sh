#!/usr/bin/env bash
# Runs the multiview SRT spike harness with owner data isolated.
set -u
RUN=${1:-run1}
EVD=/d/dev/cvp-l3-evidence/$RUN
WIN_EVD="D:\\dev\\cvp-l3-evidence\\$RUN"
mkdir -p "$EVD/localappdata" "$EVD/appdata" "$EVD/vcam" "$EVD/temp"
export LOCALAPPDATA="$WIN_EVD\\localappdata"
export APPDATA="$WIN_EVD\\appdata"
export COREVIDEO_APP_DATA_DIR="$WIN_EVD\\localappdata\\CoreVideoPro"
export COREVIDEO_VCAM_SHM_DIR="$WIN_EVD\\vcam"
export TEMP="$WIN_EVD\\temp" TMP="$WIN_EVD\\temp"
# pre-flight: never the owner's folders
case "$LOCALAPPDATA$APPDATA$COREVIDEO_VCAM_SHM_DIR" in
  *cvp-l3-evidence*cvp-l3-evidence*cvp-l3-evidence*) ;;
  *) echo "PREFLIGHT FAILED: data dirs not isolated"; exit 2;;
esac
echo "preflight ok LOCALAPPDATA=$LOCALAPPDATA APPDATA=$APPDATA"
export COREVIDEO_MV_SPIKE=1
nvidia-smi --query-gpu=timestamp,utilization.gpu,utilization.encoder,encoder.stats.sessionCount,encoder.stats.averageLatency --format=csv,noheader,nounits -lms 500 > "$EVD/gpu.csv" &
SMI=$!
/d/dev/cvp-remote-l3-mvspike/native/build-dev/corevideo-native-tests.exe "--gtest_filter=${SPIKE_FILTER:-MultiviewSrtSpike.Measure*}" > "$EVD/harness.out" 2> "$EVD/harness.log"
echo "test exit $?"
kill $SMI 2>/dev/null; taskkill //F //IM nvidia-smi.exe >/dev/null 2>&1
grep "\[mv-spike\]\|MISSING\|FAILED\|OK \]" "$EVD/harness.log" "$EVD/harness.out" | cut -c1-600
