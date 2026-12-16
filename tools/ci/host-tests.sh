#!/usr/bin/env bash
# Build and run the host test suite (test/host), without the labels
# "bench" (host speed, informative), "quality" (the AAC quality comparison)
# and "long" (the long fuzz run).
#
#   tools/ci/host-tests.sh [--require-all] [BUILD_DIR]   (default: build-host-ci)
#
# --require-all stops the configuration when a group or case would be left
# out for a missing input (managed components of a firmware build, ESP-IDF,
# the Xtensa compiler, ffmpeg); without it such parts are listed at the end
# of the configuration and the run passes without them.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
REQUIRE_ALL=OFF
if [ "${1:-}" = "--require-all" ]; then
    REQUIRE_ALL=ON
    shift
fi
BUILD="${1:-$ROOT/build-host-ci}"
JOBS="$(nproc 2>/dev/null || echo 2)"

cmake -S "$ROOT/test/host" -B "$BUILD" -G "Unix Makefiles" -DHOST_TESTS_REQUIRE_ALL="$REQUIRE_ALL"
cmake --build "$BUILD" -j "$JOBS"
ctest --test-dir "$BUILD" --output-on-failure -LE "bench|quality|long" -j "$JOBS"
