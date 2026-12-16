# faac.bench: the wrapper's speed on this host as a multiple of real time
# (informative; the chip's figures come from test/bench).
#
#   cmake -DENC=<faac_enc_wrap> -DIN=<music_48000.s32le> -DOUT=<file> -P faac_bench.cmake

string(TIMESTAMP t0 "%s%f")
foreach(i RANGE 1 10)
    execute_process(COMMAND "${ENC}" "${IN}" "${OUT}" --rate 48000 --br 320000 --peak 372000
                    RESULT_VARIABLE rc OUTPUT_QUIET)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "encode failed")
    endif()
endforeach()
string(TIMESTAMP t1 "%s%f")
math(EXPR us "${t1} - ${t0}")
file(SIZE "${IN}" bytes)
math(EXPR audio_us "${bytes} / 8 * 1000000 / 48000 * 10")
math(EXPR x "${audio_us} / ${us}")
math(EXPR per_frame "${us} * 1024 / (${bytes} / 8) / 10")
message(STATUS "host: ${x} x real time, about ${per_frame} us per frame (process start included)")
