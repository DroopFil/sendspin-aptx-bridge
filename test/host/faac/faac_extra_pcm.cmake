# faac.extra_pcm_matches_stock: the wrapper's output equals the stock
# library's on audio from outside the repository, for example decoded music:
#
#   FAAC_EXTRA_PCM_DIR=<dir> ctest -R faac.extra_pcm
#
# Every file <name>-<rate>.s32le in that directory (interleaved stereo,
# 24-bit values in little-endian int32; rate 44100 or 48000) is encoded at
# 320 kbit/s under the 3-DH5 ceiling in both rate modes and at the 2-DH5
# rate. Output goes to OUT_DIR; the input is only read. Without the variable
# the test is skipped.

if(NOT DEFINED ENV{FAAC_EXTRA_PCM_DIR})
    message(STATUS "FAAC_EXTRA_PCM_DIR not set: skipped")
    return()
endif()
file(GLOB files "$ENV{FAAC_EXTRA_PCM_DIR}/*.s32le")
if(NOT files)
    message(FATAL_ERROR "no *.s32le files in $ENV{FAAC_EXTRA_PCM_DIR}")
endif()
file(MAKE_DIRECTORY "${OUT_DIR}")
foreach(f IN LISTS files)
    get_filename_component(name "${f}" NAME_WE)
    if(NOT name MATCHES "-(44100|48000)$")
        message(FATAL_ERROR "${f}: name does not end in -44100 or -48000")
    endif()
    set(rate "${CMAKE_MATCH_1}")
    math(EXPR p3 "992 * 8 * ${rate} / 1024")
    math(EXPR p2 "651 * 8 * ${rate} / 1024")
    if(rate EQUAL 48000)
        set(a2 232000)
    else()
        set(a2 213000)
    endif()
    foreach(cfg "320abr|--br;320000;--peak;${p3};--rc;abr" "320cbr|--br;320000;--peak;${p3};--rc;cbr"
                "2dh5|--br;${a2};--peak;${p2};--rc;abr")
        string(REPLACE "|" ";" l "${cfg}")
        list(GET l 0 n)
        list(REMOVE_AT l 0)
        set(base "${OUT_DIR}/${name}_${n}")
        foreach(side ref enc)
            if(side STREQUAL "ref")
                set(tool "${REF}")
            else()
                set(tool "${ENC}")
            endif()
            execute_process(COMMAND "${tool}" "${f}" "${base}.${side}.au" --rate ${rate} ${l} RESULT_VARIABLE rc)
            if(NOT rc EQUAL 0)
                message(FATAL_ERROR "${name} ${n}: ${side} encoder failed (${rc})")
            endif()
        endforeach()
        execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files "${base}.ref.au" "${base}.enc.au" RESULT_VARIABLE rc)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} ${n}: output differs from the stock library")
        endif()
        message(STATUS "${name} ${n}: identical")
    endforeach()
endforeach()
