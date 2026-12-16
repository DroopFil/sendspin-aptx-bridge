# FAAC upstream pin, fetch, verification and patching. Included by the
# component (components/faac/CMakeLists.txt) when CONFIG_CODEC_AAC is set,
# and by the host tests (test/host/faac). Nothing of FAAC is in the
# repository except the patch files in patches/ and the hashes in
# upstream.sha256.
#
#   faac_fetch(<out_dir_var>)
#       Fetches the pinned commit (FetchContent, name faac_upstream; offline:
#       -DFETCHCONTENT_SOURCE_DIR_FAAC_UPSTREAM=<checkout of that commit>),
#       then checks the checkout: HEAD is the pinned commit when the source
#       is a git checkout, and every file listed in upstream.sha256 has its
#       recorded SHA-256. Any difference stops the configuration.
#
#   faac_patched_copy(<src_dir> <dst_dir> <patch>...)
#       Copies the files of upstream.sha256 from <src_dir> into a fresh
#       <dst_dir> and applies the patches in the order given. A patch that
#       does not apply stops the configuration.
#
# Moving the pin: change FAAC_UPSTREAM_TAG and FAAC_UPSTREAM_COMMIT,
# regenerate upstream.sha256 from the new checkout
#   (cd <checkout> && sha256sum libfaac/*.c libfaac/*.h common/*.c common/*.h include/faac.h COPYING)
# refresh the patches, then run the whole faac and codec host test groups
# (see README.md).

include_guard(GLOBAL)
include(FetchContent)

set(FAAC_UPSTREAM_URL "https://github.com/FreewareAdvancedAudio/faac")
set(FAAC_UPSTREAM_TAG "faac-3.0.1")
set(FAAC_UPSTREAM_COMMIT "abe837f95ef10b4c51eb5b4c7723ab5530d3c4e0")
set(FAAC_PIN_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(FAAC_UPSTREAM_SHA256 "${CMAKE_CURRENT_LIST_DIR}/upstream.sha256")
# Every git that reads or writes FAAC's files runs with these: no line-end
# conversion and no attributes file of the user, so that the checkout, the
# patches and the patched copy keep the bytes committed, whatever the
# builder's git configuration says.
set(FAAC_GIT_PLAIN_CONFIG core.autocrlf=false core.eol=lf core.attributesFile=/dev/null)
set(FAAC_GIT_PLAIN_ARGS)
foreach(_kv IN LISTS FAAC_GIT_PLAIN_CONFIG)
    list(APPEND FAAC_GIT_PLAIN_ARGS -c "${_kv}")
endforeach()

# The patch set in the order it is applied (README.md, "Patches").
set(FAAC_PATCHES
    "${CMAKE_CURRENT_LIST_DIR}/patches/0001-allocation-classes.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0002-shared-tables-on-demand.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0003-whole-frame-input.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0004-bounded-ceiling.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0005-quantise-by-thresholds.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0006-band-log-and-power.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0007-pass-targets.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0008-band-constants.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0009-round-without-calls.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0010-working-arrays-class.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0011-tns-scratch-off-stack.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0012-quantiser-values-off-stack.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0013-sample-rate-table-read-only.patch")
# Patches 0001 to 0003 keep the bitstream octet for octet (faac.p<N>_matches_stock);
# 0004 and 0006 change it and have their own proof; the later exact patches
# keep that of the level before them (faac.p<N>_matches_p<N-1>) (README, Patches).
set(FAAC_PATCHES_EXACT_COUNT 3)
set(FAAC_EXACT_LATER 5 7 8 9 10 11 12 13)

# The LC-only encoder: every libfaac/*.c except the SSE quantiser, parametric
# stereo, SBR, the resampler and DRC; plus the FFT of common/ (upstream's
# "Without Meson" list for an LC build).
set(FAAC_LC_SOURCES
    libfaac/bitstream.c libfaac/blockswitch.c libfaac/channels.c libfaac/cpu_compute.c
    libfaac/faac.c libfaac/filtbank.c libfaac/frame.c libfaac/huff2.c libfaac/huffdata.c
    libfaac/quantize.c libfaac/ratecontrol.c libfaac/stereo.c libfaac/tns.c libfaac/util.c
    common/fft.c)
set(FAAC_LC_DEFINITIONS
    "PACKAGE=\"faac\"" "PACKAGE_VERSION=\"3.0.1\"" COMMON_PREFIX=faac_
    MAX_CHANNELS=2 FAAC_ENCODER_SBR=0 FAAC_ENCODER_PS=0 FAAC_ENCODER_DRC=0)
# -fno-math-errno: as upstream builds (sqrtf may expand inline); no fused
# multiply-add, so the host and the target compute the same products.
set(FAAC_LC_OPTIONS -O2 -fno-math-errno -ffp-contract=off)

function(_faac_check_hashes dir)
    file(STRINGS "${FAAC_UPSTREAM_SHA256}" lines)
    set(bad)
    foreach(line IN LISTS lines)
        if(NOT line MATCHES "^([0-9a-f]+)  (.+)$")
            continue()
        endif()
        set(want "${CMAKE_MATCH_1}")
        set(rel "${CMAKE_MATCH_2}")
        if(NOT EXISTS "${dir}/${rel}")
            list(APPEND bad "${rel} (missing)")
            continue()
        endif()
        file(SHA256 "${dir}/${rel}" got)
        if(NOT got STREQUAL want)
            list(APPEND bad "${rel}")
        endif()
    endforeach()
    if(bad)
        list(JOIN bad ", " bad_text)
        message(FATAL_ERROR "FAAC checkout ${dir} differs from the pin ${FAAC_UPSTREAM_TAG} "
                            "(${FAAC_UPSTREAM_COMMIT}): ${bad_text}")
    endif()
endfunction()

function(faac_fetch out_var)
    FetchContent_Declare(faac_upstream
        GIT_REPOSITORY "${FAAC_UPSTREAM_URL}"
        GIT_TAG        "${FAAC_UPSTREAM_COMMIT}"
        # The files as committed: a git that converts line endings would
        # change every hash and stop the patches from applying.
        GIT_CONFIG     ${FAAC_GIT_PLAIN_CONFIG}
        # Upstream builds with Meson; only the sources are wanted.
        SOURCE_SUBDIR  "no-cmake-project-here")
    FetchContent_MakeAvailable(faac_upstream)
    set(dir "${faac_upstream_SOURCE_DIR}")
    if(EXISTS "${dir}/.git")
        find_package(Git QUIET REQUIRED)
        execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
            WORKING_DIRECTORY "${dir}" OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE rc)
        if(NOT rc EQUAL 0 OR NOT head STREQUAL FAAC_UPSTREAM_COMMIT)
            message(FATAL_ERROR "FAAC checkout ${dir} is at '${head}', the pin is ${FAAC_UPSTREAM_COMMIT}")
        endif()
    endif()
    _faac_check_hashes("${dir}")
    set(${out_var} "${dir}" PARENT_SCOPE)
endfunction()

function(faac_patched_copy src dst)
    set(patches ${ARGN})
    find_package(Git QUIET REQUIRED)
    file(REMOVE_RECURSE "${dst}")
    file(STRINGS "${FAAC_UPSTREAM_SHA256}" lines)
    foreach(line IN LISTS lines)
        if(line MATCHES "^[0-9a-f]+  (.+)$")
            get_filename_component(sub "${CMAKE_MATCH_1}" DIRECTORY)
            file(COPY "${src}/${CMAKE_MATCH_1}" DESTINATION "${dst}/${sub}")
        endif()
    endforeach()
    get_filename_component(parent "${dst}" DIRECTORY)
    foreach(p IN LISTS patches)
        # GIT_CEILING_DIRECTORIES: the copy may lie inside another work tree
        # (a build directory in this repository); git apply must not take
        # that repository's root as the base of the patch's paths.
        # GIT_ATTR_NOSYSTEM and FAAC_GIT_PLAIN_ARGS: the files are read and
        # written with the line ends of the checkout and the patch.
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${parent}" GIT_ATTR_NOSYSTEM=1
                    "${GIT_EXECUTABLE}" ${FAAC_GIT_PLAIN_ARGS} apply --whitespace=nowarn "${p}"
            WORKING_DIRECTORY "${dst}" RESULT_VARIABLE rc ERROR_VARIABLE err)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "FAAC patch ${p} does not apply to ${FAAC_UPSTREAM_TAG}: ${err}")
        endif()
        # Proof that it was applied here and not silently skipped.
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${parent}" GIT_ATTR_NOSYSTEM=1
                    "${GIT_EXECUTABLE}" ${FAAC_GIT_PLAIN_ARGS} apply --reverse --check "${p}"
            WORKING_DIRECTORY "${dst}" RESULT_VARIABLE rc ERROR_VARIABLE err)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "FAAC patch ${p} did not change ${dst}: ${err}")
        endif()
    endforeach()
    # A changed patch configures the copy again.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${patches} "${FAAC_UPSTREAM_SHA256}")
endfunction()
