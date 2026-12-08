#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
pkg="$(node -p "require('./package.json').version")"
[ "$(env -u COREVIDEO_RELEASE_VERSION scripts/macos-version.sh)" = "$pkg" ]
[ "$(COREVIDEO_RELEASE_VERSION=1.0.0 scripts/macos-version.sh)" = "1.0.0" ]
for bad in v1.0.0 1.0 "1.0.0 beta"; do
  rc=0; COREVIDEO_RELEASE_VERSION="$bad" scripts/macos-version.sh >/dev/null 2>&1 || rc=$?
  [ "$rc" = 2 ]
done
echo PASS
