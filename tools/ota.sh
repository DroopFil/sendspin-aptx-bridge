#!/usr/bin/env bash
# Wireless update from a PC on the same network as the bridge (layout B).
#
#   OTA_KEY=<key> tools/ota.sh upload <device-ip> build-wrover/aptx_bridge.bin [--force]
#       The application update in one command:
#         1. if the application answers on its update port (OTA_PORT,
#            default 3232), ask it to restart into recovery (--force: even
#            while a stream plays); otherwise assume recovery already serves;
#         2. wait until the recovery page answers;
#         3. upload the image with its SHA-256; recovery checks the head
#            (project, chip, update support) before it erases anything,
#            writes as the data arrives, then checks the whole image and the
#            SHA-256 before it selects it;
#         4. wait until the application answers on its update port again
#            and report the time (OTA_WAIT_CONFIRM=1: also wait for its
#            confirmation, read over the network console on port 2323 when
#            the image has one).
#       Exit codes: 0 done, 1 usage, 2 trigger refused, 3 recovery not
#       reached, 4 upload refused or install failed, 5 application not back.
#       When the upload is refused after this run sent the device to
#       recovery, the installed application is started again with the same
#       key (--stay: leave recovery serving).
#
#   OTA_KEY=<key> tools/ota.sh recovery <device-ip> recovery/build-rev1-wrover/aptx_recovery.bin [--force]
#       Replaces the recovery image through the running application (its
#       update port): written into the recovery slot as it arrives, checked
#       whole, never selected; the application keeps running. --force: even
#       while a stream plays. Exit codes: 0 written, 1 usage, 2 refused
#       before writing, 4 failed after writing began (the recovery slot holds
#       no valid image until the next successful write).
#
#   OTA_KEY=<key> tools/ota.sh trigger <device-ip> [--force]
#       Only step 1: restart into recovery. Refused without OTA_KEY: the way
#       back (an upload or boot-app) needs the same key, and recovery that
#       was asked for returns to the application by itself only after some
#       minutes without a client.
#
#   OTA_KEY=<key> tools/ota.sh boot-app <device-ip>
#       Leave recovery: start the installed application again.
#
#   tools/ota.sh status <device-ip>
#
# OTA_KEY is the access key of the page, the update port and the recovery
# page, as set on the page or with "ota key <key>"; the console shows only
# whether one is set, so a forgotten key is replaced, not read back.
# On the recovery access point (http://192.168.4.1/) no key is needed.
set -euo pipefail

die() { echo "ota.sh: $*" >&2; exit 1; }
boot_app() {      # start the installed application from recovery
    curl -sS --max-time 10 -X POST -H "X-OTA-Key: ${OTA_KEY:-}" -w ' %{http_code}' "http://$1/api/boot-app" 2>&1 || true
}
sha_of() { sha256sum "$1" | cut -d' ' -f1; }

status() {
    curl -fsS --max-time 5 "http://$1/api/status"
}

OTA_PORT="${OTA_PORT:-3232}"

# trigger <ip> <force 0|1> -> 0 restarting, 2 refused, 10 no update port
trigger() {
    local ip="$1" force="$2" body="" out code
    [ "$force" = 1 ] && body="force=1"
    out=$(curl -sS --max-time 15 -o /dev/stdout -w '\n%{http_code}' -X POST \
          -H "X-OTA-Key: ${OTA_KEY:-}" --data "$body" "http://$ip:$OTA_PORT/api/recovery" 2>/dev/null) || return 10
    code="${out##*$'\n'}"
    echo "trigger: $code ${out%$'\n'*}"
    [ "$code" = 202 ] && return 0
    [ "$code" = 000 ] && return 10
    return 2
}

wait_for() {      # wait_for <seconds> <what> <command...>
    local n="$1" what="$2" i; shift 2
    for i in $(seq 1 "$n"); do
        "$@" >/dev/null 2>&1 && return 0
        sleep 1
    done
    return 1
}

app_up() { curl -s --max-time 2 -o /dev/null -X GET "http://$1:$OTA_PORT/" ; }

cmd="${1:-}"; shift || true
case "$cmd" in
    upload)
        [ $# -ge 2 ] || die "usage: OTA_KEY=<key> $0 upload <device-ip> <image.bin> [--force]"
        ip="$1"; img="$2"; shift 2
        force=0; stay=0
        for a in "$@"; do
            case "$a" in --force) force=1 ;; --stay) stay=1 ;; *) die "unknown option $a" ;; esac
        done
        [ -f "$img" ] || die "$img: no such file"
        sha=$(sha_of "$img")
        t0=$(date +%s)
        # 1. trigger
        rc=0; trigger "$ip" "$force" || rc=$?
        case $rc in
            0)  echo "[1/4] the application restarts into recovery" ;;
            10) echo "[1/4] no trigger on $ip:$OTA_PORT: assuming recovery serves already" ;;
            *)  echo "[1/4] trigger refused"; exit 2 ;;
        esac
        # 2. recovery page
        if [ $rc = 0 ]; then
            wait_for 10 "application gone" sh -c "! curl -s --max-time 1 -o /dev/null http://$ip:$OTA_PORT/" || true
        fi
        wait_for 90 "recovery page" status "$ip" || { echo "[2/4] recovery page not reached at http://$ip/ within 90 s"; exit 3; }
        echo "[2/4] recovery answers: $(status "$ip")"
        # 3. upload and install
        hdr=(-H "Content-Type: application/octet-stream" -H "X-SHA256: $sha")
        [ -n "${OTA_KEY:-}" ] && hdr+=(-H "X-OTA-Key: $OTA_KEY")
        echo "[3/4] uploading $img ($(stat -c %s "$img") octets, sha256 $sha); recovery writes as it receives"
        out=$(curl -sS --max-time 300 -w '\n%{http_code}' "${hdr[@]}" --data-binary @"$img" "http://$ip/api/update") \
            || { echo "[3/4] upload failed: $out"; exit 4; }
        code="${out##*$'\n'}"
        echo "      $code ${out%$'\n'*}"
        if [ "$code" != 202 ]; then
            echo "      recovery keeps serving: $(status "$ip" 2>/dev/null)"
            if [ $rc = 0 ] && [ $stay = 0 ]; then
                echo "      sent there by this run: starting the installed application again: $(boot_app "$ip")"
            fi
            exit 4
        fi
        # 4. application back
        wait_for 120 "application" app_up "$ip" || { echo "[4/4] application not back on port $OTA_PORT within 120 s"; exit 5; }
        echo "[4/4] application back after $(( $(date +%s) - t0 )) s"
        if [ "${OTA_WAIT_CONFIRM:-0}" = 1 ]; then
            for i in $(seq 1 30); do
                st=$( { printf 'ota status\r\n'; sleep 2; printf 'quit\r\n'; } | timeout 8 nc -N "$ip" 2323 2>/dev/null | grep -a 'image=app' | tail -n 1)
                echo "      $st"
                case "$st" in *state=confirmed*) echo "confirmed after $(( $(date +%s) - t0 )) s"; exit 0 ;; esac
                sleep 10
            done
            echo "[4/4] not confirmed within 5 min"; exit 5
        fi
        ;;
    recovery)
        [ $# -ge 2 ] || die "usage: OTA_KEY=<key> $0 recovery <device-ip> <aptx_recovery.bin> [--force]"
        ip="$1"; img="$2"; shift 2
        hdr=(-H "Content-Type: application/octet-stream" -H "X-OTA-Key: ${OTA_KEY:-}")
        for a in "$@"; do
            case "$a" in --force) hdr+=(-H "X-Force: 1") ;; *) die "unknown option $a" ;; esac
        done
        [ -f "$img" ] || die "$img: no such file"
        sha=$(sha_of "$img")
        hdr+=(-H "X-SHA256: $sha")
        echo "uploading $img ($(stat -c %s "$img") octets, sha256 $sha) to the application on $ip:$OTA_PORT"
        out=$(curl -sS --max-time 300 -w '\n%{http_code}' "${hdr[@]}" --data-binary @"$img" \
              "http://$ip:$OTA_PORT/api/recovery-image") || { echo "upload failed: $out"; exit 4; }
        code="${out##*$'\n'}"
        echo "  $code ${out%$'\n'*}"
        case "$code" in
            200) exit 0 ;;
            500) exit 4 ;;
            *)   exit 2 ;;
        esac
        ;;
    boot-app)
        [ $# -ge 1 ] || die "usage: OTA_KEY=<key> $0 boot-app <device-ip>"
        boot_app "$1"
        ;;
    trigger)
        [ $# -ge 1 ] || die "usage: OTA_KEY=<key> $0 trigger <device-ip> [--force]"
        [ -n "${OTA_KEY:-}" ] || die "trigger refused without OTA_KEY: without the key recovery cannot be left again"
        ip="$1"; shift; force=0
        for a in "$@"; do
            case "$a" in --force) force=1 ;; *) die "unknown option $a" ;; esac
        done
        rc=0; trigger "$ip" "$force" || rc=$?
        [ $rc = 10 ] && { echo "no update port on $ip:$OTA_PORT"; exit 2; }
        exit $rc
        ;;
    status)
        [ $# -ge 1 ] || die "usage: $0 status <device-ip>"
        status "$1"; echo
        ;;
    *)
        die "usage: $0 upload|recovery|trigger|boot-app|status ... (see the head of this file)"
        ;;
esac
