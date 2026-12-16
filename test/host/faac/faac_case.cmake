# One file-based case of the faac group, run by ctest:
#
#   cmake -DMODE=<mode> -DIN=<pcm> -DOUT=<prefix> -DRATE=<hz> -DARGS=<encoder options>
#         [-DREF=<encoder>] [-DENC=<encoder>] [-DDEC=<faad_dec>] [-DLOAS=<faac_loas>]
#         [-DCMP=<pcm_cmp>] [-DMAX_AU=<octets>] [-DTARGET=<bps>] [-DRC=abr|cbr] [-DDELAY=<frames>]
#         -P faac_case.cmake
#
# MODE
#   match    ENC and REF give the same access units, octet for octet
#   ceiling  ENC (the statistics build) keeps every unit at or below MAX_AU;
#            constant-rate mode: long-run rate within 1 % of TARGET; average-
#            rate mode: at most 1 % above TARGET; prints the share of frames
#            the ceiling made the encoder code again
#   decodes  ENC's stream decodes with DEC without an error, one frame of
#            PCM per unit, and the output follows the input at the delay
#            DELAY (signal-to-difference ratio of at least MIN_SNR, 6 dB by
#            default: a sanity bound, the quality check is aac_quality.py)
#   ffmpeg   the stream in LOAS through ffmpeg equals DEC's output (skipped
#            when ffmpeg is not on the path)

separate_arguments(ARGS)

function(run)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${ARGN}\nfailed (${rc}): ${out}${err}")
    endif()
    set(run_out "${out}" PARENT_SCOPE)
endfunction()

if(MODE STREQUAL "match")
    run("${REF}" "${IN}" "${OUT}.ref.au" --rate ${RATE} ${ARGS})
    set(ref_line "${run_out}")
    run("${ENC}" "${IN}" "${OUT}.enc.au" --rate ${RATE} ${ARGS})
    execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files "${OUT}.ref.au" "${OUT}.enc.au" RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "access units differ from the reference build")
    endif()
    message(STATUS "identical: ${ref_line}")
elseif(MODE STREQUAL "ceiling")
    run("${ENC}" "${IN}" "${OUT}.au" --rate ${RATE} ${ARGS})
    message(STATUS "${run_out}")
    if(NOT run_out MATCHES "max_au=([0-9]+) mean_kbps=([0-9.]+)")
        message(FATAL_ERROR "no summary line")
    endif()
    set(max_au ${CMAKE_MATCH_1})
    set(kbps ${CMAKE_MATCH_2})
    if(max_au GREATER MAX_AU)
        message(FATAL_ERROR "access unit of ${max_au} octets above the ceiling of ${MAX_AU}")
    endif()
    # kbit/s with two decimals against the target, in units of 10 bit/s
    string(REPLACE "." "" k10 "${kbps}")
    math(EXPR t10 "${TARGET} / 10")
    math(EXPR hi "${t10} * 101 / 100")
    math(EXPR lo "${t10} * 99 / 100")
    if(k10 GREATER hi)
        message(FATAL_ERROR "long-run rate ${kbps} kbit/s more than 1 % above ${TARGET} bit/s")
    endif()
    if(RC STREQUAL "cbr" AND k10 LESS lo)
        message(FATAL_ERROR "long-run rate ${kbps} kbit/s more than 1 % below ${TARGET} bit/s")
    endif()
elseif(MODE STREQUAL "decodes")
    run("${ENC}" "${IN}" "${OUT}.au" --rate ${RATE} ${ARGS})
    run("${DEC}" "${OUT}.au" "${OUT}.faad.s32le" --rate ${RATE})
    file(SIZE "${IN}" in_size)
    file(SIZE "${OUT}.faad.s32le" out_size)
    if(NOT in_size EQUAL out_size)
        message(FATAL_ERROR "decoded ${out_size} octets of PCM for ${in_size} of input")
    endif()
    if(NOT DEFINED MIN_SNR)
        set(MIN_SNR 6)
    endif()
    run("${CMP}" "${IN}" "${OUT}.faad.s32le" --delay ${DELAY} --min-snr ${MIN_SNR})
    message(STATUS "decoded, against the input: ${run_out}")
elseif(MODE STREQUAL "ffmpeg")
    find_program(FFMPEG ffmpeg)
    if(NOT FFMPEG)
        message(STATUS "ffmpeg not found: skipped")
        return()
    endif()
    run("${ENC}" "${IN}" "${OUT}.au" --rate ${RATE} ${ARGS})
    run("${DEC}" "${OUT}.au" "${OUT}.faad.s32le" --rate ${RATE})
    run("${LOAS}" "${OUT}.au" "${OUT}.loas" --rate ${RATE})
    run("${FFMPEG}" -nostdin -v error -y -f loas -i "${OUT}.loas" -f s32le -acodec pcm_s32le "${OUT}.ff.s32le")
    # ffmpeg gives full-scale 32-bit samples; both decoders compute in float.
    run("${CMP}" "${OUT}.faad.s32le" "${OUT}.ff.s32le" --b32 --min-snr 90)
    message(STATUS "ffmpeg against faad: ${run_out}")
else()
    message(FATAL_ERROR "unknown MODE ${MODE}")
endif()
