#!/bin/bash
# Print the minimum macOS of every CoreVideo Pro Mac build, on one line.
#
#   scripts/macos-min-version.sh
#
# The ONE source for that number (owner decision: macOS 14.2, Apple Silicon
# only, for every release including 1.0.0). The app and engine Info.plists, the
# package's OS check and the release manifest read it from here;
# scripts/tests/test-macos-min-version.sh pins the places that cannot call a
# script (mac-shell/Package.swift, scripts/macos-ffmpeg.lock, native/CMakeLists.txt,
# and the camera extension's hashed Info.plist block) to the same value.
# scripts/check-macos-minos.sh reads every built binary back against it.
printf '%s\n' "14.2"
