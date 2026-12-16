#!/usr/bin/env bash
# Check that the Bluetooth stack still prints the log lines that
# components/bt_source/bt_logtap.c counts, and that the Sendspin library
# still prints the lines that components/sendspin_player/ss_sync.c counts.
#
# The tap recognises congestion, transmit queue overflow and dropped media
# packets only by a piece of the format string of the stack's log line.
# When a move of the ESP-IDF pin changes that text or the trace macro that
# prints it (and with it the layer and level the line depends on), the
# counter silently stays at zero: the BT statistics line under-reports, and
# the LDAC rate controller loses its early congestion signal. This script
# reads every string from bt_logtap_strings.h together with the macro and
# the file named next to it, and fails when the string is no longer in that
# file or no longer on a line with that macro.
#
# The Sendspin library reports unanswered time messages and losses of sync
# only as warning lines; the time-sync counters recognise them by tag and
# format string. When a new library version changes either, the counters
# stay at zero and the coexistence policy loses its earliest Wi-Fi signal.
# The strings and tags of ss_logtap_strings.h are checked against the
# library version the build fetched into managed_components, together with
# the mapping of the library's warning macro to ESP-IDF's.
#
#   tools/ci/check-logtap-strings.sh [IDF_PATH [SENDSPIN_DIR]]
#
# IDF_PATH defaults to the environment variable of the same name;
# SENDSPIN_DIR to managed_components/sendspin__sendspin-cpp, which exists
# once a firmware build has fetched the components.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
IDF="${1:-${IDF_PATH:-}}"
HDR="$ROOT/components/bt_source/bt_logtap_strings.h"
SS_HDR="$ROOT/components/sendspin_player/ss_logtap_strings.h"
SS="${2:-$ROOT/managed_components/sendspin__sendspin-cpp}"

if [ -z "$IDF" ] || [ ! -d "$IDF/components/bt" ]; then
    echo "check-logtap-strings.sh: no ESP-IDF tree (pass its path or set IDF_PATH)" >&2
    exit 2
fi
BT="$IDF/components/bt"

# Lines of the form
#   #define BT_LOGTAP_STR_X "text"  /* check: MACRO path/below/components/bt */
entries="$(sed -n 's/^#define BT_LOGTAP_STR_[A-Z0-9_]* *"\([^"]*\)" *\/\* check: \([A-Z0-9_]*\) \([^ ]*\) \*\/.*$/\1|\2|\3/p' "$HDR")"
if [ -z "$entries" ]; then
    echo "check-logtap-strings.sh: no strings found in $HDR" >&2
    exit 2
fi

fail=0
n=0
while IFS='|' read -r text macro file; do
    n=$((n + 1))
    src="$BT/$file"
    if [ ! -f "$src" ]; then
        echo "FAIL \"$text\": $file is not in the ESP-IDF tree"
        fail=1
        continue
    fi
    lines="$(grep -nF -- "$text" "$src" || true)"
    if [ -z "$lines" ]; then
        echo "FAIL \"$text\": not found in $file"
        fail=1
        continue
    fi
    if printf '%s\n' "$lines" | grep -qE "(^|[^A-Z_])${macro}[[:space:]]*\("; then
        echo "ok   \"$text\": $macro in $file"
    else
        echo "FAIL \"$text\": found in $file, but not printed by $macro:"
        printf '       %s\n' "$lines"
        fail=1
    fi
done <<< "$entries"

if [ "$fail" -ne 0 ]; then
    echo "check-logtap-strings.sh: the stack's log lines changed; update bt_logtap_strings.h and bt_logtap.c" >&2
    exit 1
fi
echo "check-logtap-strings.sh: $n strings found with their trace macros"

# --- Sendspin library ---------------------------------------------------------

if [ ! -d "$SS/src" ]; then
    echo "check-logtap-strings.sh: no Sendspin library at $SS (build the firmware first or pass its path)" >&2
    exit 2
fi

# Lines of the form
#   #define SS_LOGTAP_STR_X "text"  /* check: MACRO path/below/the/library */
#   #define SS_LOGTAP_TAG_X "tag"   /* tag: path/below/the/library */
ss_entries="$(sed -n 's/^#define SS_LOGTAP_STR_[A-Z0-9_]* *"\([^"]*\)" *\/\* check: \([A-Z0-9_]*\) \([^ ]*\) \*\/.*$/\1|\2|\3/p' "$SS_HDR")"
ss_tags="$(sed -n 's/^#define SS_LOGTAP_TAG_[A-Z0-9_]* *"\([^"]*\)" *\/\* tag: \([^ ]*\) \*\/.*$/\1|\2/p' "$SS_HDR")"
if [ -z "$ss_entries" ] || [ -z "$ss_tags" ]; then
    echo "check-logtap-strings.sh: no strings or tags found in $SS_HDR" >&2
    exit 2
fi

n=0
while IFS='|' read -r text macro file; do
    n=$((n + 1))
    src="$SS/$file"
    if [ ! -f "$src" ]; then
        echo "FAIL \"$text\": $file is not in the Sendspin library"
        fail=1
        continue
    fi
    lines="$(grep -nF -- "$text" "$src" || true)"
    if [ -z "$lines" ]; then
        echo "FAIL \"$text\": not found in $file"
        fail=1
    elif printf '%s\n' "$lines" | grep -qE "(^|[^A-Z_])${macro}[[:space:]]*\("; then
        echo "ok   \"$text\": $macro in $file"
    else
        echo "FAIL \"$text\": found in $file, but not printed by $macro:"
        printf '       %s\n' "$lines"
        fail=1
    fi
done <<< "$ss_entries"

while IFS='|' read -r tag file; do
    n=$((n + 1))
    src="$SS/$file"
    if [ -f "$src" ] && grep -qE "TAG[[:space:]]*=[[:space:]]*\"${tag//./\\.}\"" "$src"; then
        echo "ok   tag $tag in $file"
    else
        echo "FAIL tag $tag: not the TAG of $file"
        fail=1
    fi
done <<< "$ss_tags"

# The library's warnings must reach ESP-IDF's log as warnings.
if grep -qE '^#define SS_LOGW\(tag, fmt, \.\.\.\) ESP_LOGW\(tag, fmt' "$SS/src/platform/logging.h"; then
    echo "ok   SS_LOGW is ESP_LOGW"
else
    echo "FAIL SS_LOGW no longer maps to ESP_LOGW in src/platform/logging.h"
    fail=1
fi

if [ "$fail" -ne 0 ]; then
    echo "check-logtap-strings.sh: the Sendspin library's log lines changed; update ss_logtap_strings.h and ss_sync.c" >&2
    exit 1
fi
echo "check-logtap-strings.sh: $n Sendspin strings and tags found"
