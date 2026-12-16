# ldac.extra_pcm_matches_stock: the wrapper's output equals the stock ldacBT
# encoder's on audio from outside the repository, for example decoded music:
#
#   LDAC_EXTRA_PCM_DIR=<dir> ctest -R ldac.extra_pcm
#
# Every file <name>-<rate>.s24le in that directory (packed 24-bit stereo,
# little-endian; rate 44100, 48000, 88200 or 96000) is encoded at the levels
# hq, sq and mq by both encoders, which must give the same octets. Output
# goes to OUT_DIR; the input is only read. Without the variable the test is
# skipped.
#
#   cmake -DREF=<ldacenc_ref> -DCMP=<ldac_enc_compare> -DOUT_DIR=<dir> -P extra_pcm.cmake

if(NOT DEFINED ENV{LDAC_EXTRA_PCM_DIR})
    message(STATUS "LDAC_EXTRA_PCM_DIR not set: skipped")
    return()
endif()
file(GLOB files "$ENV{LDAC_EXTRA_PCM_DIR}/*.s24le")
if(NOT files)
    message(FATAL_ERROR "no *.s24le files in $ENV{LDAC_EXTRA_PCM_DIR}")
endif()
file(MAKE_DIRECTORY "${OUT_DIR}")
foreach(f IN LISTS files)
    get_filename_component(name "${f}" NAME_WE)
    if(NOT name MATCHES "-(44100|48000|88200|96000)$")
        message(FATAL_ERROR "${f}: name does not end in -<rate>")
    endif()
    set(rate "${CMAKE_MATCH_1}")
    foreach(level hq sq mq)
        set(base "${OUT_DIR}/${name}_${level}")
        execute_process(COMMAND "${REF}" --rate ${rate} --level ${level} --fmt s24 --index "${base}.idx"
                                "${f}" "${base}.ldac"
                        RESULT_VARIABLE rc)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} ${level}: reference encoder failed (${rc})")
        endif()
        execute_process(COMMAND "${CMP}" --rate ${rate} --fmt s24 --level ${level} "${f}" "${base}.ldac" "${base}.idx"
                        RESULT_VARIABLE rc)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "${name} ${level}: output differs from the stock encoder (${rc})")
        endif()
        file(REMOVE "${base}.ldac" "${base}.idx")
        message(STATUS "${name} ${level}: same")
    endforeach()
endforeach()
