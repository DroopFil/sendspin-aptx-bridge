#!/usr/bin/env bash
# Collect the release files of one product build and its recovery partner
# into OUT_DIR, named after the version (git describe of the repository
# unless VERSION is given) and, for a variant, its name:
#
#   aptx-bridge-<ver>[-<variant>]-full.bin       a new module: bootloader,
#                                                partition table, blank
#                                                settings, application,
#                                                recovery and otadata, to be
#                                                written at 0x0 (erases the
#                                                settings)
#   aptx-bridge-<ver>[-<variant>]-app.bin        the application alone: an
#                                                update (its page or
#                                                tools/ota.sh); keeps the
#                                                settings and pairings
#   aptx-bridge-<ver>[-<variant>]-recovery.bin   the recovery image alone
#                                                (tools/ota.sh recovery)
#   aptx-bridge-<ver>[-<variant>].elf            symbols of the application,
#   aptx-bridge-<ver>[-<variant>]-recovery.elf   and of recovery, for
#                                                decoding backtraces
#   SHA256SUMS                                   checksums of every file in
#                                                OUT_DIR
#
#   tools/ci/package.sh [--variant NAME] APP_BUILD RECOVERY_BUILD OUT_DIR [VERSION]
#
# The application image must carry the project descriptor with the confirm
# capability (tools/image_desc.py): without it the update paths would refuse
# the image. The full image is made by tools/factory_image.py, which checks
# every part against the partition table. Plain Python and coreutils; no
# ESP-IDF needed.
set -euo pipefail

VARIANT=""
if [ "${1:-}" = "--variant" ]; then
    VARIANT="${2:?--variant needs a name}"
    shift 2
fi
if [ $# -lt 3 ] || [ $# -gt 4 ]; then
    sed -n '2,28p' "$0" >&2
    exit 2
fi
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
APP="$(cd "$1" && pwd)"
RCV="$(cd "$2" && pwd)"
OUT="$3"
VERSION="${4:-$(git -C "$ROOT" describe --tags --always --dirty)}"
NAME="aptx-bridge-$VERSION${VARIANT:+-$VARIANT}"

for f in "$APP/aptx_bridge.bin" "$APP/aptx_bridge.elf" "$RCV/aptx_recovery.bin" "$RCV/aptx_recovery.elf"; do
    [ -f "$f" ] || { echo "package.sh: $f missing; build first" >&2; exit 2; }
done
python3 "$ROOT/tools/image_desc.py" --project aptx_bridge --require-caps confirms "$APP/aptx_bridge.bin" >/dev/null
python3 "$ROOT/tools/image_desc.py" --project aptx_recovery --allow-missing "$RCV/aptx_recovery.bin" >/dev/null

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
python3 "$ROOT/tools/factory_image.py" -o "$OUT/$NAME-full.bin" "$APP" "$RCV"
cp "$APP/aptx_bridge.bin" "$OUT/$NAME-app.bin"
cp "$APP/aptx_bridge.elf" "$OUT/$NAME.elf"
cp "$RCV/aptx_recovery.bin" "$OUT/$NAME-recovery.bin"
cp "$RCV/aptx_recovery.elf" "$OUT/$NAME-recovery.elf"

(cd "$OUT" && find . -maxdepth 1 -type f ! -name SHA256SUMS -printf '%f\n' | LC_ALL=C sort \
    | xargs sha256sum > SHA256SUMS)
echo "package.sh: $NAME files in $OUT:"
ls -l "$OUT"
