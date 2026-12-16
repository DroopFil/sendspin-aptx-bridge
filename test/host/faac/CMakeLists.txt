# Tests for components/faac (AAC encoder on FAAC): the pin and the patches,
# the wrapper and port against the library, the packet ceilings, decoding
# and relative quality.
#
# The configure step fetches FAAC at the pin of components/faac/faac_pin.cmake
# and checks it (commit and file hashes). Offline:
# -DFETCHCONTENT_SOURCE_DIR_FAAC_UPSTREAM=<checkout of that commit>.
#
# Host builds of the library, all LC only, with the firmware's options:
#   faac_host_stock   the unpatched library, the reference
#   faac_host_stats   the same with FAAC_STATS (counts frames coded again
#                     for the per-frame ceiling)
#   faac_host_p1      patch 0001 applied
#   faac_host_p2      patches 0001 and 0002
#   faac_host_p3      patches 0001 to 0003, whole-frame input
#   faac_host_p<N>    patches 0001 to N, for every N from 4 below the full set
#   faac_host_all     every patch, whole-frame input (0004 on change the
#                     bitstream); faac_host_all_stats the same with FAAC_STATS
#   faac_host         as the firmware builds it: all patches, the project's
#                     allocator (port/) and the wrapper aac_enc
#   faad_host         FAAD from the same checkout, the reference decoder
# Patches 0001 to 0003 must give the stock library's access units octet for
# octet (faac.p<N>_matches_stock.*); the wrapper must give those of the fully
# patched library (faac.port_matches_lib.*). Patches that change the
# bitstream are proven by the ceiling, decoding and quality tests; an exact
# patch after them (FAAC_EXACT_LATER) must give the access units of the
# level before it (faac.p<N>_matches_p<N-1>.*).

include("${FIRMWARE_COMPONENTS_DIR}/faac/faac_pin.cmake")
faac_fetch(FAAC_SRC)

set(FAAC_COMPONENT_DIR "${FIRMWARE_COMPONENTS_DIR}/faac")
set(FAAC_DATA_DIR "${CMAKE_CURRENT_BINARY_DIR}/data")
file(MAKE_DIRECTORY "${FAAC_DATA_DIR}")

# Patched copies, one per patch level.
list(GET FAAC_PATCHES 0 _p1)
list(GET FAAC_PATCHES 1 _p2)
list(GET FAAC_PATCHES 2 _p3)
faac_patched_copy("${FAAC_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/src-p1" "${_p1}")
faac_patched_copy("${FAAC_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/src-p2" "${_p1}" "${_p2}")
faac_patched_copy("${FAAC_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/src-p3" "${_p1}" "${_p2}" "${_p3}")
# From 0004 on, one copy per level below the full set: src-p<N> holds
# patches 0001 to N.
list(LENGTH FAAC_PATCHES _npatches)
math(EXPR _plast "${_npatches} - 1")
set(FAAC_MID_LEVELS)
foreach(_n RANGE 4 ${_plast})
    set(_set)
    foreach(_k RANGE 1 ${_n})
        math(EXPR _i "${_k} - 1")
        list(GET FAAC_PATCHES ${_i} _pk)
        list(APPEND _set "${_pk}")
    endforeach()
    faac_patched_copy("${FAAC_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/src-p${_n}" ${_set})
    list(APPEND FAAC_MID_LEVELS p${_n})
endforeach()
faac_patched_copy("${FAAC_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/src-all" ${FAAC_PATCHES})

function(faac_host_lib name src)
    set(srcs)
    foreach(f IN LISTS FAAC_LC_SOURCES)
        list(APPEND srcs "${src}/${f}")
    endforeach()
    add_library(${name} STATIC ${srcs})
    target_include_directories(${name} PUBLIC "${src}/include" PRIVATE "${src}/common" "${src}/libfaac")
    target_compile_definitions(${name} PRIVATE ${FAAC_LC_DEFINITIONS})
    target_compile_options(${name} PRIVATE ${FAAC_LC_OPTIONS} -ffunction-sections -fdata-sections -w)
    target_link_libraries(${name} PUBLIC m)
endfunction()

faac_host_lib(faac_host_stock "${FAAC_SRC}")
faac_host_lib(faac_host_stats "${FAAC_SRC}")
target_compile_definitions(faac_host_stats PRIVATE FAAC_STATS)
faac_host_lib(faac_host_p1 "${CMAKE_CURRENT_BINARY_DIR}/src-p1")
faac_host_lib(faac_host_p2 "${CMAKE_CURRENT_BINARY_DIR}/src-p2")
faac_host_lib(faac_host_p3 "${CMAKE_CURRENT_BINARY_DIR}/src-p3")
target_compile_definitions(faac_host_p3 PRIVATE FAAC_WHOLE_FRAMES=1)
foreach(_lvl IN LISTS FAAC_MID_LEVELS)
    faac_host_lib(faac_host_${_lvl} "${CMAKE_CURRENT_BINARY_DIR}/src-${_lvl}")
    target_compile_definitions(faac_host_${_lvl} PRIVATE FAAC_WHOLE_FRAMES=1)
endforeach()
faac_host_lib(faac_host_all "${CMAKE_CURRENT_BINARY_DIR}/src-all")
target_compile_definitions(faac_host_all PRIVATE FAAC_WHOLE_FRAMES=1)
faac_host_lib(faac_host_all_stats "${CMAKE_CURRENT_BINARY_DIR}/src-all")
target_compile_definitions(faac_host_all_stats PRIVATE FAAC_WHOLE_FRAMES=1 FAAC_STATS)
# The fully patched library with the shared scratch buffer overwritten with
# NaN at the entry of each stage that uses it (patch 0011): its output must
# equal faac_host_all's, or a stage reads what another left behind.
faac_host_lib(faac_host_poison "${CMAKE_CURRENT_BINARY_DIR}/src-all")
target_compile_definitions(faac_host_poison PRIVATE FAAC_WHOLE_FRAMES=1 FAAC_POISON_SCRATCH)

# As the firmware component builds it (components/faac/CMakeLists.txt).
set(_allsrc "${CMAKE_CURRENT_BINARY_DIR}/src-all")
faac_host_lib(faac_host "${_allsrc}")
target_sources(faac_host PRIVATE "${FAAC_COMPONENT_DIR}/port/faac_port.c" "${FAAC_COMPONENT_DIR}/aac_enc.c")
target_compile_definitions(faac_host PRIVATE FAAC_WHOLE_FRAMES=1)
target_compile_options(faac_host PRIVATE -include "${FAAC_COMPONENT_DIR}/port/faac_port.h")
target_include_directories(faac_host
    PUBLIC "${FAAC_COMPONENT_DIR}/include" "${CMAKE_SOURCE_DIR}/codec/shim"
    PRIVATE "${FAAC_COMPONENT_DIR}/port")
# The wrapper and the allocator are project code: full warnings.
set_source_files_properties("${FAAC_COMPONENT_DIR}/port/faac_port.c" "${FAAC_COMPONENT_DIR}/aac_enc.c"
    TARGET_DIRECTORY faac_host
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror;-Wno-unused-parameter;-Wno-sign-compare")

# FAAD, the decoder of the same checkout (all of its default features).
add_library(faad_host STATIC
    "${FAAC_SRC}/libfaad/decoder.c" "${FAAC_SRC}/libfaad/bits.c" "${FAAC_SRC}/libfaad/asc.c"
    "${FAAC_SRC}/libfaad/huffman.c" "${FAAC_SRC}/libfaad/syntax.c" "${FAAC_SRC}/libfaad/dequant.c"
    "${FAAC_SRC}/libfaad/stereo.c" "${FAAC_SRC}/libfaad/tns.c" "${FAAC_SRC}/libfaad/imdct.c"
    "${FAAC_SRC}/libfaad/sbr.c" "${FAAC_SRC}/libfaad/ps.c" "${FAAC_SRC}/libfaad/coupling.c"
    "${FAAC_SRC}/libfaad/sbr_dec_tables.c"
    "${FAAC_SRC}/common/fft.c" "${FAAC_SRC}/common/sbr_tables.c" "${FAAC_SRC}/common/sfb_tables.c")
target_include_directories(faad_host PUBLIC "${FAAC_SRC}/include" PRIVATE "${FAAC_SRC}" "${FAAC_SRC}/common")
target_compile_definitions(faad_host PRIVATE "PACKAGE=\"faac\"" "PACKAGE_VERSION=\"3.0.1\"" COMMON_PREFIX=faad_
    MAX_CHANNELS=8)
target_compile_options(faad_host PRIVATE -O2 -fno-math-errno -w)
target_link_libraries(faad_host PUBLIC m)

# --- Programs ------------------------------------------------------------------

set(FAAC_TEST_WARNINGS ${HOST_COMPONENT_WARNINGS})

add_executable(faac_gen faac_gen.c)
target_link_libraries(faac_gen PRIVATE m)
target_compile_options(faac_gen PRIVATE ${FAAC_TEST_WARNINGS})

foreach(lvl stock stats p1 p2 p3 ${FAAC_MID_LEVELS} all all_stats)
    add_executable(faac_enc_${lvl} faac_enc_tool.c)
    target_link_libraries(faac_enc_${lvl} PRIVATE faac_host_${lvl})
    target_compile_definitions(faac_enc_${lvl} PRIVATE FAAC_TOOL_API)
    target_compile_options(faac_enc_${lvl} PRIVATE ${FAAC_TEST_WARNINGS})
endforeach()
# The statistics counters are in the library's private headers.
target_compile_definitions(faac_enc_stats PRIVATE FAAC_STATS ${FAAC_LC_DEFINITIONS})
target_include_directories(faac_enc_stats PRIVATE "${FAAC_SRC}/libfaac" "${FAAC_SRC}/common")
target_compile_options(faac_enc_stats PRIVATE -Wno-unused-function)
target_compile_definitions(faac_enc_all_stats PRIVATE FAAC_STATS FAAC_TOOL_PASSES ${FAAC_LC_DEFINITIONS})
target_include_directories(faac_enc_all_stats PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/src-all/libfaac"
    "${CMAKE_CURRENT_BINARY_DIR}/src-all/common")
target_compile_options(faac_enc_all_stats PRIVATE -Wno-unused-function)

add_executable(faac_enc_poison faac_enc_tool.c)
target_link_libraries(faac_enc_poison PRIVATE faac_host_poison)
target_compile_definitions(faac_enc_poison PRIVATE FAAC_TOOL_API)
target_compile_options(faac_enc_poison PRIVATE ${FAAC_TEST_WARNINGS})

add_executable(faac_enc_wrap faac_enc_tool.c)
target_link_libraries(faac_enc_wrap PRIVATE faac_host)
target_compile_definitions(faac_enc_wrap PRIVATE FAAC_TOOL_WRAP)
target_compile_options(faac_enc_wrap PRIVATE ${FAAC_TEST_WARNINGS})

add_executable(faad_dec faad_dec_tool.c)
target_link_libraries(faad_dec PRIVATE faad_host)
target_compile_options(faad_dec PRIVATE ${FAAC_TEST_WARNINGS})

add_executable(faac_loas faac_loas.c "${CMAKE_SOURCE_DIR}/codec/aac_latm_ref.c")
target_include_directories(faac_loas PRIVATE "${CMAKE_SOURCE_DIR}/codec")
target_compile_options(faac_loas PRIVATE ${FAAC_TEST_WARNINGS})

add_executable(pcm_cmp pcm_cmp.c)
target_link_libraries(pcm_cmp PRIVATE m)
target_compile_options(pcm_cmp PRIVATE ${FAAC_TEST_WARNINGS})

add_executable(test_aac_enc test_aac_enc.c)
target_link_libraries(test_aac_enc PRIVATE faac_host faad_host m)
target_include_directories(test_aac_enc PRIVATE "${FAAC_COMPONENT_DIR}/port")
target_compile_options(test_aac_enc PRIVATE ${FAAC_TEST_WARNINGS})
target_link_options(test_aac_enc PRIVATE
    -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free)

# --- Tests -----------------------------------------------------------------------

set(FAAC_CASE "${CMAKE_CURRENT_SOURCE_DIR}/faac_case.cmake")

# faac.pin: the checkout is at the pinned commit with the recorded file
# hashes, and every patch applies (both are checked at configure time,
# which stops on a difference; the test repeats the check on the tree).
add_test(NAME faac.pin
    COMMAND ${CMAKE_COMMAND} "-DFAAC_SRC=${FAAC_SRC}" "-DPATCHED=${CMAKE_CURRENT_BINARY_DIR}/src-all"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/faac_pin_check.cmake")

# Signals, 10 s at each rate.
set(FAAC_SIGNALS music music16 attack noise sweep edge)
foreach(rate 48000 44100)
    foreach(sig IN LISTS FAAC_SIGNALS)
        add_test(NAME faac.gen.${sig}.${rate}
            COMMAND faac_gen ${sig} ${rate} 10 "${FAAC_DATA_DIR}/${sig}_${rate}.s32le")
        set_tests_properties(faac.gen.${sig}.${rate} PROPERTIES FIXTURES_SETUP faac_sig_${sig}_${rate})
    endforeach()
endforeach()

# Ceilings of the carriers and MTUs of the bit rate rule (codec_aac_rate.c): largest
# access unit L and the rule's average, per rate. peak = L * 8 * rate / 1024.
#   name    L    avg48  avg44
set(FAAC_ROWS
    "3dh5|992|320000|320000"
    "mtu895|869|310000|285000"
    "2dh5|651|232000|213000"
    "mtu672|647|231000|212000")

function(faac_peak L rate out)
    math(EXPR p "${L} * 8 * ${rate} / 1024")
    set(${out} ${p} PARENT_SCOPE)
endfunction()

# Encoder settings compared octet for octet: name|options (the peak is
# filled in per rate; P3 and P2 stand for the 3-DH5 and 2-DH5 ceilings).
set(FAAC_CFGS
    "320abr|--br 320000 --peak P3 --rc abr"
    "320cbr|--br 320000 --peak P3 --rc cbr"
    "2dh5abr|--br A2 --peak P2 --rc abr"
    "256abr|--br 256000 --peak P3 --rc abr"
    "192cbr|--br 192000 --peak P2 --rc cbr"
    "128abr|--br 128000 --rc abr")
# Tool sets (4.3 and lever O4), at the default rate.
set(FAAC_FLAG_CFGS
    "lr|--br 320000 --peak P3 --flags none"
    "notns|--br 320000 --peak P3 --flags ms,is"
    "ms|--br 320000 --peak P3 --flags tns,ms"
    "is|--br 320000 --peak P3 --flags tns,is"
    "noshort|--br 320000 --peak P3 --flags tns,ms,is,noshort")

function(faac_args cfg rate out_name out_args)
    string(REPLACE "|" ";" l "${cfg}")
    list(GET l 0 n)
    list(GET l 1 a)
    faac_peak(992 ${rate} p3)
    faac_peak(651 ${rate} p2)
    if(rate EQUAL 48000)
        set(a2 232000)
    else()
        set(a2 213000)
    endif()
    string(REPLACE "P3" "${p3}" a "${a}")
    string(REPLACE "P2" "${p2}" a "${a}")
    string(REPLACE "A2" "${a2}" a "${a}")
    set(${out_name} ${n} PARENT_SCOPE)
    set(${out_args} "${a}" PARENT_SCOPE)
endfunction()

function(faac_match level enc sig rate cfg extra)
    faac_args("${cfg}" ${rate} n a)
    if(level STREQUAL "port")
        set(t faac.port_matches_lib.${sig}.${rate}.${n}${extra})
        set(ref faac_enc_all)
    elseif(level STREQUAL "poison")
        set(t faac.scratch_poisoned_matches_lib.${sig}.${rate}.${n}${extra})
        set(ref faac_enc_all)
    elseif(level MATCHES "^p([0-9]+)$" AND CMAKE_MATCH_1 GREATER 4)
        math(EXPR _prev "${CMAKE_MATCH_1} - 1")
        set(t faac.${level}_matches_p${_prev}.${sig}.${rate}.${n}${extra})
        set(ref faac_enc_p${_prev})
    else()
        set(t faac.${level}_matches_stock.${sig}.${rate}.${n}${extra})
        set(ref faac_enc_stock)
    endif()
    add_test(NAME ${t}
        COMMAND ${CMAKE_COMMAND} -DMODE=match "-DREF=$<TARGET_FILE:${ref}>" "-DENC=$<TARGET_FILE:${enc}>"
                "-DIN=${FAAC_DATA_DIR}/${sig}_${rate}.s32le" "-DOUT=${FAAC_DATA_DIR}/m_${level}_${sig}_${rate}_${n}${extra}"
                -DRATE=${rate} "-DARGS=${a} ${ARGN}" -P "${FAAC_CASE}")
    set_tests_properties(${t} PROPERTIES FIXTURES_REQUIRED faac_sig_${sig}_${rate})
endfunction()

foreach(rate 48000 44100)
    foreach(sig IN LISTS FAAC_SIGNALS)
        foreach(cfg IN LISTS FAAC_CFGS)
            # The exact patch levels equal the stock library, the wrapper
            # ("port") the fully patched one.
            faac_match(p1 faac_enc_p1 ${sig} ${rate} "${cfg}" "")
            faac_match(p2 faac_enc_p2 ${sig} ${rate} "${cfg}" "")
            faac_match(p3 faac_enc_p3 ${sig} ${rate} "${cfg}" "")
            faac_match(port faac_enc_wrap ${sig} ${rate} "${cfg}" "")
            faac_match(poison faac_enc_poison ${sig} ${rate} "${cfg}" "")
            # Exact patches after 0004 against the level before them.
            foreach(_e IN LISTS FAAC_EXACT_LATER)
                if(_e EQUAL _npatches)
                    faac_match(p${_e} faac_enc_all ${sig} ${rate} "${cfg}" "")
                else()
                    faac_match(p${_e} faac_enc_p${_e} ${sig} ${rate} "${cfg}" "")
                endif()
            endforeach()
        endforeach()
    endforeach()
    foreach(sig music attack)
        foreach(cfg IN LISTS FAAC_FLAG_CFGS)
            faac_match(p3 faac_enc_p3 ${sig} ${rate} "${cfg}" "")
            faac_match(port faac_enc_wrap ${sig} ${rate} "${cfg}" "")
            faac_match(poison faac_enc_poison ${sig} ${rate} "${cfg}" "")
            foreach(_e IN LISTS FAAC_EXACT_LATER)
                if(_e GREATER 6 AND _e EQUAL _npatches)
                    faac_match(p${_e} faac_enc_all ${sig} ${rate} "${cfg}" "")
                elseif(_e GREATER 6)
                    faac_match(p${_e} faac_enc_p${_e} ${sig} ${rate} "${cfg}" "")
                endif()
            endforeach()
        endforeach()
    endforeach()
    # 16-bit input beside the 24-bit main case.
    foreach(cfg IN LISTS FAAC_CFGS)
        faac_match(p3 faac_enc_p3 music16 ${rate} "${cfg}" ".s16" --bits 16)
        faac_match(port faac_enc_wrap music16 ${rate} "${cfg}" ".s16" --bits 16)
        foreach(_e IN LISTS FAAC_EXACT_LATER)
            if(_e GREATER 6 AND _e EQUAL _npatches)
                faac_match(p${_e} faac_enc_all music16 ${rate} "${cfg}" ".s16" --bits 16)
            elseif(_e GREATER 6)
                faac_match(p${_e} faac_enc_p${_e} music16 ${rate} "${cfg}" ".s16" --bits 16)
            endif()
        endforeach()
    endforeach()
endforeach()

# faac.ceiling: no access unit above the ceiling, both rate modes, every
# row of the rule; the share of frames coded again is printed.
foreach(rate 48000 44100)
    foreach(row IN LISTS FAAC_ROWS)
        string(REPLACE "|" ";" r "${row}")
        list(GET r 0 rn)
        list(GET r 1 L)
        if(rate EQUAL 48000)
            list(GET r 2 avg)
        else()
            list(GET r 3 avg)
        endif()
        faac_peak(${L} ${rate} peak)
        foreach(rc abr cbr)
            foreach(sig attack music noise edge)
                set(t faac.ceiling.${rn}.${rate}.${rc}.${sig})
                add_test(NAME ${t}
                    COMMAND ${CMAKE_COMMAND} -DMODE=ceiling "-DENC=$<TARGET_FILE:faac_enc_all_stats>"
                            "-DIN=${FAAC_DATA_DIR}/${sig}_${rate}.s32le" "-DOUT=${FAAC_DATA_DIR}/c_${rn}_${rate}_${rc}_${sig}"
                            -DRATE=${rate} "-DARGS=--br ${avg} --peak ${peak} --rc ${rc}" -DMAX_AU=${L}
                            -DTARGET=${avg} -DRC=${rc} -P "${FAAC_CASE}")
                set_tests_properties(${t} PROPERTIES FIXTURES_REQUIRED faac_sig_${sig}_${rate})
            endforeach()
        endforeach()
    endforeach()
endforeach()

# faac.decodes / faac.decodes_ffmpeg: the wrapper's streams.
# The ffmpeg cases look for ffmpeg when they run; it is looked for here as
# well so that its absence is reported with the configuration.
find_program(FAAC_FFMPEG ffmpeg)
if(NOT FAAC_FFMPEG)
    host_test_left_out("faac.decodes_ffmpeg.*" "ffmpeg not found")
endif()
foreach(rate 48000 44100)
    faac_peak(992 ${rate} p3)
    foreach(sig IN LISTS FAAC_SIGNALS)
        foreach(rc abr cbr)
            set(a "--br 320000 --peak ${p3} --rc ${rc}")
            set(common "-DENC=$<TARGET_FILE:faac_enc_wrap>" "-DDEC=$<TARGET_FILE:faad_dec>"
                       "-DCMP=$<TARGET_FILE:pcm_cmp>" "-DLOAS=$<TARGET_FILE:faac_loas>"
                       "-DIN=${FAAC_DATA_DIR}/${sig}_${rate}.s32le" -DRATE=${rate} "-DARGS=${a}" -DDELAY=3072)
            # The edge item (full-scale alternation at the Nyquist rate,
            # full-scale squares) lies largely above the coded bandwidth.
            if(sig STREQUAL "edge")
                set(min_snr 3)
            else()
                set(min_snr 6)
            endif()
            add_test(NAME faac.decodes.${sig}.${rate}.${rc}
                COMMAND ${CMAKE_COMMAND} -DMODE=decodes ${common} "-DOUT=${FAAC_DATA_DIR}/d_${sig}_${rate}_${rc}"
                        -DMIN_SNR=${min_snr} -P "${FAAC_CASE}")
            add_test(NAME faac.decodes_ffmpeg.${sig}.${rate}.${rc}
                COMMAND ${CMAKE_COMMAND} -DMODE=ffmpeg ${common} "-DOUT=${FAAC_DATA_DIR}/f_${sig}_${rate}_${rc}"
                        -P "${FAAC_CASE}")
            set_tests_properties(faac.decodes.${sig}.${rate}.${rc} faac.decodes_ffmpeg.${sig}.${rate}.${rc}
                PROPERTIES FIXTURES_REQUIRED faac_sig_${sig}_${rate})
            set_tests_properties(faac.decodes_ffmpeg.${sig}.${rate}.${rc} PROPERTIES
                SKIP_REGULAR_EXPRESSION "ffmpeg not found: skipped")
        endforeach()
    endforeach()
endforeach()

# Wrapper tests on its API.
add_test(NAME faac.asc COMMAND test_aac_enc asc)
add_test(NAME faac.reset COMMAND test_aac_enc reset)
add_test(NAME faac.mem_classes COMMAND test_aac_enc mem)
add_test(NAME faac.s24_input COMMAND test_aac_enc s24)
add_test(NAME faac.delay COMMAND test_aac_enc delay)
add_test(NAME faac.work_arrays COMMAND test_aac_enc arrays)
add_test(NAME faac.tables_shared COMMAND test_aac_enc tables)
add_test(NAME faac.args COMMAND test_aac_enc args)
add_test(NAME faac.work_area COMMAND test_aac_enc area)

# faac.mem_classes_32: the class sizes in the target's 32-bit layout, from
# the target compiler when one is found (skipped otherwise).
find_program(FAAC_XTENSA_GCC xtensa-esp32-elf-gcc
    HINTS $ENV{IDF_TOOLS_PATH}/tools/xtensa-esp-elf $ENV{HOME}/.espressif/tools/xtensa-esp-elf
    PATH_SUFFIXES esp-16.2.0_20261109/xtensa-esp-elf/bin)
add_test(NAME faac.mem_classes_32
    COMMAND ${CMAKE_COMMAND} "-DCC=${FAAC_XTENSA_GCC}" "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}/faac_sizes.c"
            "-DLIB=${_allsrc}" "-DOUT=${FAAC_DATA_DIR}/faac_sizes.s" "-DDEFS=${FAAC_LC_DEFINITIONS}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/faac_sizes.cmake")
set_tests_properties(faac.mem_classes_32 PROPERTIES SKIP_REGULAR_EXPRESSION "no target compiler: skipped")
if(NOT FAAC_XTENSA_GCC)
    host_test_left_out("faac.mem_classes_32" "no xtensa-esp32-elf-gcc found")
endif()

# faac.no_double: double precision in the library's sources only where the
# allow-list of faac_no_double.py says (table generators, statistics).
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME faac.no_double
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/faac_no_double.py" "${_allsrc}" ${FAAC_LC_SOURCES})
    # Relative quality against ffmpeg's AAC encoder, SBC and aptX.
    add_test(NAME faac.quality
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/aac_quality.py"
                --enc "$<TARGET_FILE:faac_enc_wrap>" --dec "$<TARGET_FILE:faad_dec>"
                --gen "$<TARGET_FILE:faac_gen>" --work "${FAAC_DATA_DIR}/quality")
    set_tests_properties(faac.quality PROPERTIES
        SKIP_REGULAR_EXPRESSION "numpy not found: skipped" LABELS quality TIMEOUT 900)
endif()

# Audio from a directory named by FAAC_EXTRA_PCM_DIR (skipped without it).
add_test(NAME faac.extra_pcm_matches_lib
    COMMAND ${CMAKE_COMMAND} "-DREF=$<TARGET_FILE:faac_enc_all>" "-DENC=$<TARGET_FILE:faac_enc_wrap>"
            "-DOUT_DIR=${FAAC_DATA_DIR}/extra" -P "${CMAKE_CURRENT_SOURCE_DIR}/faac_extra_pcm.cmake")
set_tests_properties(faac.extra_pcm_matches_lib PROPERTIES
    SKIP_REGULAR_EXPRESSION "FAAC_EXTRA_PCM_DIR not set: skipped")

# faac.bench: multiple of real time on this host, informative.
add_test(NAME faac.bench
    COMMAND ${CMAKE_COMMAND} "-DENC=$<TARGET_FILE:faac_enc_wrap>" "-DIN=${FAAC_DATA_DIR}/music_48000.s32le"
            "-DOUT=${FAAC_DATA_DIR}/bench.au" -P "${CMAKE_CURRENT_SOURCE_DIR}/faac_bench.cmake")
set_tests_properties(faac.bench PROPERTIES LABELS bench FIXTURES_REQUIRED faac_sig_music_48000)

# faac.bench_vectors: CRCs of the benchmark cases for the device's crc=.
add_executable(faac_bench_vectors faac_bench_vectors.c)
target_link_libraries(faac_bench_vectors PRIVATE faac_host)
target_include_directories(faac_bench_vectors PRIVATE "${CMAKE_SOURCE_DIR}/ldac")
target_compile_options(faac_bench_vectors PRIVATE ${FAAC_TEST_WARNINGS})
add_test(NAME faac.bench_vectors COMMAND faac_bench_vectors)
