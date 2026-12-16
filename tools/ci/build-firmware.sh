#!/usr/bin/env bash
# Build the firmware variants the CI checks. Needs the ESP-IDF environment
# (. <idf>/export.sh). Run from anywhere; build directories are created in
# the repository:
#
#   build-wrover          the product for a module with a revision 3 chip
#                         and no board-specific parts (no overlay); the
#                         closed archives must be the ones
#                         tools/ci/idf-libs.sha256 records, and the image
#                         must carry the coexistence policy's link-time
#                         wrappers, the speaker control channel, and none
#                         of the development images'
#   build-lilygo-wrover   the product for the LilyGO T-A7670 (-DOVERLAY=lilygo);
#                         the image must contain the modem handling
#   build-rev1-wrover     the product for chips older than revision 3
#                         (-DOVERLAY=rev1)
#                         (lilygo and rev1 carry the speaker control
#                         channel and no development wrapper either)
#   build-coexnone-wrover the product against a deliberately wrong hash
#                         file: the build must fall back to
#                         coex_policy_radio_none.c (no wrapper) and still link
#   build-dev-wrover      a development image with every development addition
#                         that stacks (-DOVERLAY=netcon,dev,heapw,sprof), so
#                         that their guards are compiled; it must carry
#                         the development wrappers
#   test/bench/build-wrover   the on-device encoder benchmark
#   recovery/build-wrover       the recovery image, partner of build-wrover
#                               and build-lilygo-wrover
#   recovery/build-rev1-wrover  the recovery image for chips older than
#                               revision 3 (-DOVERLAY=rev1), partner of
#                               build-rev1-wrover (tools/flash.sh refuses a
#                               mismatched pair)
#
# Smallest recovery image (without IPv6 and WPA3-SAE), only when named:
#
#   recovery/build-small-wrover   -DOVERLAY=recovery-no-ipv6,recovery-no-wpa3
#
#   tools/ci/build-firmware.sh [product|lilygo|rev1|coexnone|dev|bench|recovery|recovery-rev1|recovery-small]...
#   (default: product lilygo rev1 coexnone dev bench recovery recovery-rev1)
#
# The product targets stop on closed archives that differ from the recorded
# ones (COEX_POLICY_LIBS_STRICT): a release must not silently lose the own
# coexistence table.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
if ! command -v idf.py >/dev/null 2>&1; then
    echo "build-firmware.sh: idf.py not found; source ESP-IDF's export.sh first" >&2
    exit 2
fi

targets=("$@")
[ ${#targets[@]} -gt 0 ] || targets=(product lilygo rev1 coexnone dev bench recovery recovery-rev1)

# Collapsible log sections on GitHub Actions; plain headers elsewhere.
group()    { if [ -n "${GITHUB_ACTIONS:-}" ]; then echo "::group::$1"; else echo "=== $1"; fi; }
endgroup() { if [ -n "${GITHUB_ACTIONS:-}" ]; then echo "::endgroup::"; fi; }

# Which radio part of the coexistence policy a build directory compiled and
# linked: "radio" with every wrapper in the image, "none" without any.
COEX_WRAPPED=(coex_schm_status_bit_set coex_schm_status_bit_clear coex_schm_process_restart esp_wifi_internal_reg_rxcb)
coex_radio_check() {
    local dir="$1" want="$2" elf cc
    elf="$(ls "$dir"/*.elf | head -n 1)"
    cc="$dir/compile_commands.json"
    local has_radio=0 has_none=0
    grep -q 'coex_policy/coex_policy_radio\.c"' "$cc" && has_radio=1
    grep -q 'coex_policy/coex_policy_radio_none\.c"' "$cc" && has_none=1
    local syms
    syms="$(xtensa-esp32-elf-nm "$elf")"
    for f in "${COEX_WRAPPED[@]}"; do
        local wrapped=0
        grep -q " T __wrap_$f\$" <<<"$syms" && wrapped=1
        if [ "$want" = radio ] && [ $wrapped -eq 0 ]; then
            echo "coex: __wrap_$f missing in $elf" >&2; return 1
        fi
        if [ "$want" = none ] && [ $wrapped -eq 1 ]; then
            echo "coex: __wrap_$f present in $elf, expected the fallback" >&2; return 1
        fi
    done
    if [ "$want" = radio ] && { [ $has_radio -ne 1 ] || [ $has_none -ne 0 ]; }; then
        echo "coex: $dir did not compile coex_policy_radio.c alone" >&2; return 1
    fi
    if [ "$want" = none ] && { [ $has_radio -ne 0 ] || [ $has_none -ne 1 ]; }; then
        echo "coex: $dir did not compile coex_policy_radio_none.c alone" >&2; return 1
    fi
    echo "coex: $dir links the expected radio part ($want)"
}

# The link-time wrappers of development diagnostics (the completion record
# of the Bluetooth send path, CONFIG_BT_SOURCE_ACKWIN): "yes" when the image
# must carry every one of them, "no" when it must carry none.
DEV_WRAPPED=(esp_vhci_host_send_packet esp_vhci_host_register_callback)
dev_wrap_check() {
    local dir="$1" want="$2" elf syms f has
    elf="$(ls "$dir"/*.elf | head -n 1)"
    syms="$(xtensa-esp32-elf-nm "$elf")"
    for f in "${DEV_WRAPPED[@]}"; do
        has=no
        grep -q " T __wrap_$f\$" <<<"$syms" && has=yes
        if [ "$has" != "$want" ]; then
            echo "dev: __wrap_$f in $elf: $has, expected $want" >&2; return 1
        fi
    done
    echo "dev: $dir development wrappers $want, as expected"
}

# Whether the image of a build directory carries the on-board modem
# handling (board_modem.c built for the LilyGO board): "yes" or "no".
modem_check() {
    local dir="$1" want="$2" elf has=no
    elf="$(ls "$dir"/*.elf | head -n 1)"
    xtensa-esp32-elf-nm "$elf" | grep -q ' t late_probe_task$' && has=yes
    if [ "$has" != "$want" ]; then
        echo "board: $elf has the modem handling: $has, expected $want" >&2; return 1
    fi
    echo "board: $dir modem handling $has, as expected"
}

# Whether the image of a build directory carries the speaker control
# channel (components/speaker_ctl) with its console diagnostics: "yes",
# "no"; the diagnostics ("spk raw", "spk listen", "spk sdp") only in a
# development image.
spk_check() {
    local dir="$1" want="$2" diag="$3" elf syms has=no hasdiag=no
    elf="$(ls "$dir"/*.elf | head -n 1)"
    syms="$(xtensa-esp32-elf-nm "$elf")"
    grep -q ' T speaker_ctl_query$' <<<"$syms" && has=yes
    grep -q ' T spk_sdp_list$' <<<"$syms" && hasdiag=yes   # the service-record listing of "spk sdp"
    if [ "$has" != "$want" ] || [ "$hasdiag" != "$diag" ]; then
        echo "spk: $elf speaker control $has (expected $want), diagnostics $hasdiag (expected $diag)" >&2; return 1
    fi
    echo "spk: $dir speaker control $has, diagnostics $hasdiag, as expected"
}

for t in "${targets[@]}"; do
    group "build $t"
    case "$t" in
        product)
            (cd "$ROOT" && idf.py -B build-wrover -DCOEX_POLICY_LIBS_STRICT=ON build)
            coex_radio_check "$ROOT/build-wrover" radio
            dev_wrap_check "$ROOT/build-wrover" no
            spk_check "$ROOT/build-wrover" yes no
            modem_check "$ROOT/build-wrover" no ;;
        lilygo)
            (cd "$ROOT" && idf.py -B build-lilygo-wrover -DOVERLAY=lilygo -DCOEX_POLICY_LIBS_STRICT=ON build)
            coex_radio_check "$ROOT/build-lilygo-wrover" radio
            dev_wrap_check "$ROOT/build-lilygo-wrover" no
            spk_check "$ROOT/build-lilygo-wrover" yes no
            modem_check "$ROOT/build-lilygo-wrover" yes ;;
        rev1)
            (cd "$ROOT" && idf.py -B build-rev1-wrover -DOVERLAY=rev1 -DCOEX_POLICY_LIBS_STRICT=ON build)
            coex_radio_check "$ROOT/build-rev1-wrover" radio
            dev_wrap_check "$ROOT/build-rev1-wrover" no
            spk_check "$ROOT/build-rev1-wrover" yes no ;;
        coexnone)
            # A copy of the hash file with the first archive's hash altered.
            mkdir -p "$ROOT/build-coexnone-wrover"
            wrong="$ROOT/build-coexnone-wrover/idf-libs.wrong.sha256"
            sed -E '0,/^[0-9a-f]{64} /s/^([0-9a-f]{63})[0-9a-f]/\10/' "$ROOT/tools/ci/idf-libs.sha256" >"$wrong"
            if cmp -s "$wrong" "$ROOT/tools/ci/idf-libs.sha256"; then
                sed -E -i '0,/^[0-9a-f]{64} /s/^([0-9a-f]{63})[0-9a-f]/\11/' "$wrong"
            fi
            (cd "$ROOT" && idf.py -B build-coexnone-wrover -DCOEX_POLICY_LIBS_SHA256="$wrong" build)
            coex_radio_check "$ROOT/build-coexnone-wrover" none ;;
        dev)    (cd "$ROOT" && idf.py -B build-dev-wrover -DOVERLAY=netcon,dev,heapw,sprof build)
                dev_wrap_check "$ROOT/build-dev-wrover" yes
                spk_check "$ROOT/build-dev-wrover" yes yes ;;
        bench)  (cd "$ROOT/test/bench" && idf.py -B build-wrover build) ;;
        recovery) (cd "$ROOT/recovery" && idf.py -B build-wrover build) ;;
        recovery-rev1) (cd "$ROOT/recovery" && idf.py -B build-rev1-wrover -DOVERLAY=rev1 build) ;;
        recovery-small) (cd "$ROOT/recovery" && idf.py -B build-small-wrover -DOVERLAY=recovery-no-ipv6,recovery-no-wpa3 build) ;;
        *) echo "build-firmware.sh: unknown target '$t'" >&2; exit 2 ;;
    esac
    endgroup
done
