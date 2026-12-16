#!/usr/bin/env bash
# Flash ESP-IDF build directories through the Windows COM port.
#
#   tools/flash.sh [options] <build-dir> [<build-dir>]
#
#   tools/flash.sh build-wrover                   bootloader, table, bridge
#   tools/flash.sh build-wrover recovery/build-wrover   the same plus recovery
#   tools/flash.sh recovery/build-wrover          bootloader, table, recovery
#   tools/flash.sh --app-only build-wrover        the application image only
#   tools/flash.sh --recovery-only recovery/build-wrover   recovery image only
#   PORT=COM5 tools/flash.sh build-wrover        PORT, or tools/env.local
#   PORT=/dev/ttyUSB0 tools/flash.sh build-wrover   a port of this host (Linux)
#
# Options:
#   --app-only       write only the application image (one build)
#   --recovery-only  write only the recovery image (one recovery build)
#   --init-otadata   also write otadata with both entries, the application
#                    selected and recovery as its rollback target (in the
#                    update layout; blank in any other layout)
#   --erase          erase the whole flash first (settings and bond too)
#   --dry-run        print what would be written and the esptool command;
#                    no serial port is used
#
# The offset of each image comes from the build's partition table
# (tools/layout.py), by project: the recovery image (project aptx_recovery)
# goes to ota_1 and is refused unless the table is the update layout; every
# other image (bridge and its variants, benchmark, test applications) goes
# to ota_0, or to factory in the single-factory layout.
# Bootloader and partition table are written only from a bridge or
# recovery build, otadata only on request. Details: tools/flash_plan.py. Flash settings and chip come from the build;
# the chip is reset into the application afterwards.
set -euo pipefail

ERASE=0
DRY=0
PLAN_ARGS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --erase) ERASE=1 ;;
        --dry-run) DRY=1 ;;
        --app-only|--recovery-only|--init-otadata) PLAN_ARGS+=("$1") ;;
        -*) echo "flash.sh: unknown option $1" >&2; exit 2 ;;
        *) break ;;
    esac
    shift
done
if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    sed -n '2,31p' "$0" >&2
    exit 2
fi
BUILD_DIRS=()
for d in "$@"; do
    [ -d "$d" ] || { echo "flash.sh: $d is not a directory" >&2; exit 2; }
    BUILD_DIRS+=("$(cd "$d" && pwd)")
done
TOOLS="$(cd "$(dirname "$0")" && pwd)"

if [ "$DRY" = 1 ] || [[ "${PORT:-}" == /dev/* ]]; then
    # Dry run, or a serial device this host reaches itself (PORT=/dev/...):
    # no Windows Python, the esptool of the active (ESP-IDF) Python.
    STAGE="$(mktemp -d)"
    trap 'rm -rf "$STAGE"' EXIT
    PORT="${PORT:-<PORT>}"
    BAUD="${BAUD:-921600}"
    WIN_PYTHON=python3
else
    . "$TOOLS/env.sh"
    STAGE="$WIN_STAGE/flash"
    rm -rf "$STAGE"
    mkdir -p "$STAGE"
fi

# Copy the images into the stage directory and get the esptool arguments,
# one per line; the plan itself is printed on stderr.
echo "flash.sh: ${BUILD_DIRS[*]} -> $PORT at $BAUD baud" >&2
mapfile -t ESPTOOL_ARGS < <(python3 "$TOOLS/flash_plan.py" ${PLAN_ARGS[@]+"${PLAN_ARGS[@]}"} \
                                    --stage "$STAGE" "${BUILD_DIRS[@]}" || echo "__failed__")
if [ ${#ESPTOOL_ARGS[@]} -eq 0 ] || [ "${ESPTOOL_ARGS[-1]}" = "__failed__" ]; then
    exit 2
fi

if [ "$DRY" = 1 ]; then
    [ "$ERASE" = 1 ] && echo "esptool --port $PORT --baud $BAUD --chip esp32 --after no-reset erase-flash"
    echo "esptool --port $PORT --baud $BAUD ${ESPTOOL_ARGS[*]}"
    exit 0
fi

cd "$STAGE"
if [ "$ERASE" = 1 ]; then
    "$WIN_PYTHON" -m esptool --port "$PORT" --baud "$BAUD" --chip esp32 --after no-reset erase-flash
fi
"$WIN_PYTHON" -m esptool --port "$PORT" --baud "$BAUD" "${ESPTOOL_ARGS[@]}"
