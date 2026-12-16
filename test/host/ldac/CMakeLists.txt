# Tests for components/ldac: the vendored tree, and the wrapper and port
# against the stock encoder.
#
# The reference encoder is the stock ldacBT_* API built from a pristine
# upstream checkout at the commit the component vendors. FetchContent clones
# it into the build directory at configure time; nothing of it is committed.
# For an offline build, point FETCHCONTENT_SOURCE_DIR_LIBLDAC_UPSTREAM at a
# local checkout of that commit.

include(FetchContent)

set(LIBLDAC_UPSTREAM_URL "https://android.googlesource.com/platform/external/libldac")
# Must match the commit recorded in components/ldac/README.md.
set(LIBLDAC_UPSTREAM_COMMIT "eeee1a3f5f8df1282e3a6d297085885fd886737b")

FetchContent_Declare(libldac_upstream
    GIT_REPOSITORY "${LIBLDAC_UPSTREAM_URL}"
    GIT_TAG        "${LIBLDAC_UPSTREAM_COMMIT}"
    # Check out the files as committed: a git set up to convert line endings
    # (in its configuration or its attributes file) would make the byte
    # comparison with the vendored copy fail.
    GIT_CONFIG     core.autocrlf=false core.eol=lf core.attributesFile=/dev/null
    # Upstream has no CMakeLists.txt; only populate the sources.
    SOURCE_SUBDIR  "no-cmake-project-here")
FetchContent_MakeAvailable(libldac_upstream)
set(LDAC_UPSTREAM_DIR "${libldac_upstream_SOURCE_DIR}")

set(LDAC_TEST_WARNINGS ${HOST_COMPONENT_WARNINGS})
set(LDAC_DATA_DIR "${CMAKE_CURRENT_BINARY_DIR}/data")
set(FREEAPTX_DATA_DIR "${CMAKE_BINARY_DIR}/freeaptx/data")
file(MAKE_DIRECTORY "${LDAC_DATA_DIR}")

# --- Programs ------------------------------------------------------------------

# Reference encoder from the upstream checkout only (library layer and the
# stock transport layer), float and fixed point. Same options as the
# component's firmware build of the library: -O2 and no fused multiply-add,
# so that a host compiler that contracts floating-point expressions by
# default still computes what every other build computes.
foreach(arith float fixed)
    if(arith STREQUAL "float")
        set(sfx "")
    else()
        set(sfx "_fixed")
    endif()
    add_executable(ldacenc_ref${sfx}
        ldacenc_ref.c
        "${LDAC_UPSTREAM_DIR}/src/ldaclib.c"
        "${LDAC_UPSTREAM_DIR}/src/ldacBT.c")
    target_include_directories(ldacenc_ref${sfx} PRIVATE "${LDAC_UPSTREAM_DIR}/inc" "${LDAC_UPSTREAM_DIR}/src")
    target_compile_options(ldacenc_ref${sfx} PRIVATE -O2 -ffp-contract=off)
    target_link_libraries(ldacenc_ref${sfx} PRIVATE m)
    if(arith STREQUAL "fixed")
        target_compile_definitions(ldacenc_ref${sfx} PRIVATE _32BIT_FIXED_POINT)
    endif()
endforeach()

add_executable(ldac_gen_testsig ldac_gen_testsig.c)
target_compile_options(ldac_gen_testsig PRIVATE ${LDAC_TEST_WARNINGS})

# Wrapper programs, once per host build of the component.
foreach(sfx "" "_fixed" "_sqrtf")
    foreach(prog ldac_enc_compare test_ldac_frame_sizes test_ldac_reset ldac_bench_vectors)
        add_executable(${prog}${sfx} ${prog}.c)
        target_link_libraries(${prog}${sfx} PRIVATE ldac_host${sfx})
        target_compile_options(${prog}${sfx} PRIVATE ${LDAC_TEST_WARNINGS})
    endforeach()
    # The allocator is intercepted to fail allocations and count live blocks.
    target_link_options(test_ldac_reset${sfx} PRIVATE
        -Wl,--wrap=calloc -Wl,--wrap=malloc -Wl,--wrap=free)
endforeach()
target_compile_definitions(ldac_bench_vectors_fixed PRIVATE LDAC_ARITH_NAME="fixed")
# The table copies of the port (the firmware's float build).
add_executable(test_ldac_hot_tables test_ldac_hot_tables.c)
target_link_libraries(test_ldac_hot_tables PRIVATE ldac_host)
target_compile_options(test_ldac_hot_tables PRIVATE ${LDAC_TEST_WARNINGS})
target_link_options(test_ldac_hot_tables PRIVATE
    -Wl,--wrap=calloc -Wl,--wrap=malloc -Wl,--wrap=free)

# --- Tests ---------------------------------------------------------------------

# The vendored tree is identical to the pinned upstream commit.
set(LDAC_VENDORED_FILES LICENSE NOTICE inc/ldacBT.h abr/inc/ldacBT_abr.h abr/src/ldacBT_abr.c)
file(GLOB _ldac_src RELATIVE "${FIRMWARE_COMPONENTS_DIR}/ldac/libldac" "${FIRMWARE_COMPONENTS_DIR}/ldac/libldac/src/*")
list(APPEND LDAC_VENDORED_FILES ${_ldac_src})
file(GLOB _ldac_up_src RELATIVE "${LDAC_UPSTREAM_DIR}" "${LDAC_UPSTREAM_DIR}/src/*")
foreach(f IN LISTS _ldac_up_src)
    if(NOT f IN_LIST LDAC_VENDORED_FILES)
        # A file upstream has and the vendored tree lacks fails the test below.
        list(APPEND LDAC_VENDORED_FILES "${f}")
    endif()
endforeach()
foreach(f IN LISTS LDAC_VENDORED_FILES)
    add_test(NAME ldac.vendored_matches_upstream.${f}
        COMMAND ${CMAKE_COMMAND} -E compare_files
                "${FIRMWARE_COMPONENTS_DIR}/ldac/libldac/${f}"
                "${LDAC_UPSTREAM_DIR}/${f}")
endforeach()

add_test(NAME ldac.hot_tables COMMAND test_ldac_hot_tables)
# The revision 1 build's staging (LDAC_ENC_INTERNAL_IO): no external address
# reaches the library, staged frames equal direct ones.
add_executable(test_ldac_internal_io test_ldac_internal_io.c)
target_link_libraries(test_ldac_internal_io PRIVATE ldac_host_io)
target_include_directories(test_ldac_internal_io PRIVATE
    "${FIRMWARE_COMPONENTS_DIR}/ldac/libldac/inc" "${FIRMWARE_COMPONENTS_DIR}/ldac/libldac/src")
target_compile_options(test_ldac_internal_io PRIVATE ${LDAC_TEST_WARNINGS})
target_link_options(test_ldac_internal_io PRIVATE -Wl,--wrap=ldaclib_encode)
add_test(NAME ldac.internal_io COMMAND test_ldac_internal_io)
add_test(NAME ldac.unity_matches_vendored
    COMMAND ${CMAKE_COMMAND}
            "-DVENDORED=${FIRMWARE_COMPONENTS_DIR}/ldac/libldac/src/ldaclib.c"
            "-DPORT=${FIRMWARE_COMPONENTS_DIR}/ldac/port/ldaclib.c"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/check_unity.cmake")
add_test(NAME ldac.port_notices
    COMMAND ${CMAKE_COMMAND}
            "-DPORT_DIR=${FIRMWARE_COMPONENTS_DIR}/ldac/port"
            "-DFILES=ldaclib.c,ldac_setpcm.h,ldac_sfc.h,ldac_pack.h,ldac_frame_status.h,ldac_bitalloc.h,ldac_bitalloc_top.h"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/check_port_notices.cmake")
add_test(NAME ldac.frame_sizes COMMAND test_ldac_frame_sizes)
add_test(NAME ldac.frame_sizes.fixed COMMAND test_ldac_frame_sizes_fixed)
add_test(NAME ldac.frame_sizes.sqrtf COMMAND test_ldac_frame_sizes_sqrtf)
# A reset gives the frames of a newly opened encoder.
add_test(NAME ldac.reset_equals_open COMMAND test_ldac_reset)
add_test(NAME ldac.reset_equals_open.fixed COMMAND test_ldac_reset_fixed)
add_test(NAME ldac.reset_equals_open.block COMMAND test_ldac_reset block)
add_test(NAME ldac.reset_equals_open.block.fixed COMMAND test_ldac_reset_fixed block)

# CRC values for the on-device benchmark (informative; compared by hand
# with the crc= field of the benchmark's RESULT lines).
add_test(NAME ldac.bench_vectors COMMAND ldac_bench_vectors)
add_test(NAME ldac.bench_vectors.fixed COMMAND ldac_bench_vectors_fixed)
add_test(NAME ldac.bench_vectors.sqrtf COMMAND ldac_bench_vectors_sqrtf)

# Integer test signal, 12 s at each rate (44.1, 48, 88.2, 96 kHz).
foreach(rate 44100 48000 88200 96000)
    add_test(NAME ldac.gen_testsig.${rate}
        COMMAND ldac_gen_testsig ${rate} 12 "${LDAC_DATA_DIR}/int_${rate}.s16le" "${LDAC_DATA_DIR}/int_${rate}.s24le")
    set_tests_properties(ldac.gen_testsig.${rate} PROPERTIES FIXTURES_SETUP ldac_sig_${rate})
endforeach()

# Reference streams. Input files per sample width (the freeaptx group's
# test and adversarial signals, and the integer signal of the rate):
#   16-bit: test.s16le, adv.s16le, int_<rate>.s16le
#   24-bit: test.s24le (16-bit values), adv_wide.s24le (full 24-bit range), int_<rate>.s24le
# Levels hq, sq and mq are set directly; q0 and q1 start at sq and are
# stepped down at the first one or two packet boundaries.
set(LDAC_LEVELS hq sq q0 q1 mq)
set(LDAC_ALL_INDEX_FILES)
set(LDAC_ALL_REF_FIXTURES)

function(ldac_level_args level out)
    if(level STREQUAL "q0")
        set(${out} --level sq --alter 1:-1 PARENT_SCOPE)
    elseif(level STREQUAL "q1")
        set(${out} --level sq --alter 1:-1 --alter 2:-1 PARENT_SCOPE)
    else()
        set(${out} --level ${level} PARENT_SCOPE)
    endif()
endfunction()

foreach(arith float fixed)
    if(arith STREQUAL "float")
        set(sfx "")
        set(tsfx "")
    else()
        set(sfx "_fixed")
        set(tsfx ".fixed")
    endif()
    foreach(rate 44100 48000 88200 96000)
        foreach(bits 16 24)
            if(bits EQUAL 16)
                set(sigs "test|${FREEAPTX_DATA_DIR}/test.s16le|freeaptx_audio"
                         "adv|${FREEAPTX_DATA_DIR}/adv.s16le|freeaptx_adv_audio"
                         "int|${LDAC_DATA_DIR}/int_${rate}.s16le|ldac_sig_${rate}")
                set(fmt s16)
            else()
                set(sigs "test|${FREEAPTX_DATA_DIR}/test.s24le|freeaptx_audio"
                         "adv|${FREEAPTX_DATA_DIR}/adv_wide.s24le|freeaptx_adv_audio"
                         "int|${LDAC_DATA_DIR}/int_${rate}.s24le|ldac_sig_${rate}")
                set(fmt s24)
            endif()
            foreach(level ${LDAC_LEVELS})
                ldac_level_args(${level} level_args)
                set(compare_args)
                set(compare_fixtures)
                foreach(sig IN LISTS sigs)
                    string(REPLACE "|" ";" sig_l "${sig}")
                    list(GET sig_l 0 sig_name)
                    list(GET sig_l 1 sig_file)
                    list(GET sig_l 2 sig_fixture)
                    set(base "${LDAC_DATA_DIR}/ref_${sig_name}_${rate}_${level}_${bits}${sfx}")
                    set(tname ldac.reference_encode.${sig_name}.${rate}.${level}.${bits}${tsfx})
                    add_test(NAME ${tname}
                        COMMAND ldacenc_ref${sfx} --rate ${rate} ${level_args} --fmt ${fmt}
                                --index "${base}.idx" "${sig_file}" "${base}.ldac")
                    set_tests_properties(${tname} PROPERTIES
                        FIXTURES_REQUIRED ${sig_fixture}
                        FIXTURES_SETUP ldac_ref_${sig_name}_${rate}_${level}_${bits}${sfx})
                    list(APPEND compare_args "${sig_file}" "${base}.ldac" "${base}.idx")
                    list(APPEND compare_fixtures ${sig_fixture} ldac_ref_${sig_name}_${rate}_${level}_${bits}${sfx})
                    list(APPEND LDAC_ALL_INDEX_FILES "${base}.idx")
                    list(APPEND LDAC_ALL_REF_FIXTURES ldac_ref_${sig_name}_${rate}_${level}_${bits}${sfx})
                endforeach()

                # The wrapper equals the stock encoder of the same arithmetic.
                add_test(NAME ldac.wrapper_matches_stock.${rate}.${level}.${bits}${tsfx}
                    COMMAND ldac_enc_compare${sfx} --rate ${rate} --fmt ${fmt} --level ${level} --min-seconds 10
                            ${compare_args})
                set_tests_properties(ldac.wrapper_matches_stock.${rate}.${level}.${bits}${tsfx} PROPERTIES
                    FIXTURES_REQUIRED "${compare_fixtures}")
                # The same in one caller-owned block (ldac_enc_open_block()), both arithmetic builds.
                add_test(NAME ldac.block_matches_stock.${rate}.${level}.${bits}${tsfx}
                    COMMAND ldac_enc_compare${sfx} --block --rate ${rate} --fmt ${fmt} --level ${level} --min-seconds 10
                            ${compare_args})
                set_tests_properties(ldac.block_matches_stock.${rate}.${level}.${bits}${tsfx} PROPERTIES
                    FIXTURES_REQUIRED "${compare_fixtures}")
                # The float build with sqrt mapped to sqrtf equals the stock float build.
                if(arith STREQUAL "float")
                    add_test(NAME ldac.sqrtf_matches_stock.${rate}.${level}.${bits}
                        COMMAND ldac_enc_compare_sqrtf --rate ${rate} --fmt ${fmt} --level ${level} --min-seconds 10
                                ${compare_args})
                    set_tests_properties(ldac.sqrtf_matches_stock.${rate}.${level}.${bits} PROPERTIES
                        FIXTURES_REQUIRED "${compare_fixtures}")
                endif()
            endforeach()

            # Level changes: HQ, SQ, Q0, Q1, MQ and back, one step every 50 packets,
            # at packet boundaries of the reference, on the integer signal.
            set(base "${LDAC_DATA_DIR}/walk_${rate}_${bits}${sfx}")
            add_test(NAME ldac.reference_encode_walk.${rate}.${bits}${tsfx}
                COMMAND ldacenc_ref${sfx} --rate ${rate} --level hq
                        --alter 50:-1 --alter 100:-1 --alter 150:-1 --alter 200:-1
                        --alter 250:+1 --alter 300:+1 --alter 350:+1 --alter 400:+1
                        --fmt ${fmt} --index "${base}.idx" "${LDAC_DATA_DIR}/int_${rate}.s${bits}le" "${base}.ldac")
            set_tests_properties(ldac.reference_encode_walk.${rate}.${bits}${tsfx} PROPERTIES
                FIXTURES_REQUIRED ldac_sig_${rate}
                FIXTURES_SETUP ldac_walk_${rate}_${bits}${sfx})
            add_test(NAME ldac.level_change_matches_stock.${rate}.${bits}${tsfx}
                COMMAND ldac_enc_compare${sfx} --rate ${rate} --fmt ${fmt}
                        "${LDAC_DATA_DIR}/int_${rate}.s${bits}le" "${base}.ldac" "${base}.idx")
            set_tests_properties(ldac.level_change_matches_stock.${rate}.${bits}${tsfx} PROPERTIES
                FIXTURES_REQUIRED "ldac_sig_${rate};ldac_walk_${rate}_${bits}${sfx}")
            add_test(NAME ldac.block_level_change_matches_stock.${rate}.${bits}${tsfx}
                COMMAND ldac_enc_compare${sfx} --block --rate ${rate} --fmt ${fmt}
                        "${LDAC_DATA_DIR}/int_${rate}.s${bits}le" "${base}.ldac" "${base}.idx")
            set_tests_properties(ldac.block_level_change_matches_stock.${rate}.${bits}${tsfx} PROPERTIES
                FIXTURES_REQUIRED "ldac_sig_${rate};ldac_walk_${rate}_${bits}${sfx}")
            list(APPEND LDAC_ALL_INDEX_FILES "${base}.idx")
            list(APPEND LDAC_ALL_REF_FIXTURES ldac_walk_${rate}_${bits}${sfx})
        endforeach()
    endforeach()
endforeach()

# Every frame the reference tool wrote has one of the five table lengths,
# and every packet holds frames of one length, as many as fit.
add_test(NAME ldac.reference_table_lengths
    COMMAND ldacenc_ref --check-index ${LDAC_ALL_INDEX_FILES})
set_tests_properties(ldac.reference_table_lengths PROPERTIES
    FIXTURES_REQUIRED "${LDAC_ALL_REF_FIXTURES}")

# Audio from a directory named by LDAC_EXTRA_PCM_DIR (skipped without it).
add_test(NAME ldac.extra_pcm_matches_stock
    COMMAND ${CMAKE_COMMAND} "-DREF=$<TARGET_FILE:ldacenc_ref>" "-DCMP=$<TARGET_FILE:ldac_enc_compare>"
            "-DOUT_DIR=${LDAC_DATA_DIR}/extra" -P "${CMAKE_CURRENT_SOURCE_DIR}/extra_pcm.cmake")
# Without the variable the script says so and returns: reported as skipped,
# so that a pass always means files were encoded and compared.
set_tests_properties(ldac.extra_pcm_matches_stock PROPERTIES
    SKIP_REGULAR_EXPRESSION "LDAC_EXTRA_PCM_DIR not set: skipped")
