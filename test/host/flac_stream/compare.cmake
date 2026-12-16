# Compares the streaming FLAC decoder with micro-flac and with ffmpeg over a
# corpus of files (see CMakeLists.txt):
#
#   cmake -DPROG=<test_flac_stream> -DFFMPEG=<ffmpeg> -DDIR=<corpus dir> [-DMUSIC=1] -P compare.cmake
#
# Without MUSIC: encodes the ffmpeg corpus into DIR/ffmpeg, then checks it
# and the streams the other tests wrote into DIR/crafted and DIR/enc. With
# MUSIC: the FLAC files in $ENV{FLAC_STREAM_MUSIC_DIR} (read only), and
# their first 20 seconds re-encoded at several block sizes into DIR/music.
# For each file: `PROG file` (frame by frame against the library at several
# window sizes, and the STREAMINFO MD5) and `PROG pipe` on ffmpeg's decode.

foreach(var PROG FFMPEG DIR)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "compare.cmake: ${var} not set")
    endif()
endforeach()

set(files)
if(MUSIC)
    if("$ENV{FLAC_STREAM_MUSIC_DIR}" STREQUAL "")
        message("FLAC_STREAM_MUSIC_DIR is not set")
        return()
    endif()
    file(GLOB originals "$ENV{FLAC_STREAM_MUSIC_DIR}/*.flac")
    list(SORT originals)
    set(n 0)
    foreach(src IN LISTS originals)
        list(APPEND files "${src}")
        get_filename_component(base "${src}" NAME_WE)
        # 24-bit (or the source's depth) at the block sizes a sender may choose
        foreach(spec "1024,-compression_level,5" "2048,-compression_level,8" "4096,-compression_level,8"
                     "4608,-compression_level,5" "8192,-compression_level,8" "16384,-compression_level,12"
                     "4096,-ch_mode,mid_side,-compression_level,8" "4096,-ch_mode,indep,-compression_level,5")
            string(REPLACE "," ";" spec "${spec}")
            list(GET spec 0 fs)
            list(SUBLIST spec 1 -1 opts)
            string(REPLACE ";" "" tag "${opts}")
            set(out "${DIR}/music/${base}_fs${fs}${tag}.flac")
            execute_process(COMMAND "${FFMPEG}" -v error -y -t 20 -i "${src}" -map 0:a -c:a flac -frame_size ${fs}
                                    ${opts} "${out}" RESULT_VARIABLE rc)
            if(NOT rc EQUAL 0)
                message(FATAL_ERROR "ffmpeg could not re-encode ${src} (${spec})")
            endif()
            list(APPEND files "${out}")
        endforeach()
    endforeach()
else()
    # a test signal: tones, a sweep, noise and silence, different per channel
    set(expr0 "0.4*sin(2*PI*440*t)+0.2*sin(2*PI*(100+800*t)*t)+0.05*(random(0)-0.5)+if(lt(mod(t\\,1)\\,0.1)\\,0\\,0.1*sin(2*PI*5000*t))")
    set(expr1 "0.3*sin(2*PI*660*t+1)+0.15*sin(2*PI*3000*t)*sin(2*PI*0.5*t)+0.08*(random(1)-0.5)")
    # name | rate | channels | sample format | raw bits | encoder options, comma-separated
    set(specs
        "fs16_l0|48000|2|s16|16|-frame_size,16,-compression_level,0"
        "fs192_l5|44100|2|s16|16|-frame_size,192,-compression_level,5"
        "fs576_l8|44100|2|s16|16|-frame_size,576,-compression_level,8"
        "fs1024_l8_24|48000|2|s32|24|-frame_size,1024,-compression_level,8"
        "fs1152_l12_24|96000|2|s32|24|-frame_size,1152,-compression_level,12"
        "fs2048_l8_24|96000|2|s32|24|-frame_size,2048,-compression_level,8"
        "fs4096_l5_24|48000|2|s32|24|-frame_size,4096,-compression_level,5"
        "fs4608_l8_24|96000|2|s32|24|-frame_size,4608,-compression_level,8"
        "fs8192_l8_24|96000|2|s32|24|-frame_size,8192,-compression_level,8"
        "fs16384_l8_24|192000|2|s32|24|-frame_size,16384,-compression_level,8"
        "fs32768_l8_24|96000|2|s32|24|-frame_size,32768,-compression_level,8"
        "fs65535_l5_24|48000|2|s32|24|-frame_size,65535,-compression_level,5"
        "fs4096_indep|96000|2|s32|24|-frame_size,4096,-ch_mode,indep"
        "fs4096_left|96000|2|s32|24|-frame_size,4096,-ch_mode,left_side"
        "fs4096_right|96000|2|s32|24|-frame_size,4096,-ch_mode,right_side"
        "fs4096_mid|96000|2|s32|24|-frame_size,4096,-ch_mode,mid_side"
        "fs4096_o32|48000|2|s32|24|-frame_size,4096,-lpc_type,cholesky,-min_prediction_order,24,-max_prediction_order,32,-lpc_coeff_precision,15,-exact_rice_parameters,1,-max_partition_order,8"
        "fs2048_o32_16|44100|2|s16|16|-frame_size,2048,-lpc_type,levinson,-max_prediction_order,32,-prediction_order_method,search,-max_partition_order,8"
        "fs4096_prec5|48000|2|s32|24|-frame_size,4096,-lpc_coeff_precision,5,-max_prediction_order,16"
        "fs4096_fixed|48000|2|s32|24|-frame_size,4096,-lpc_type,fixed"
        "fs4096_verbatim|48000|2|s32|24|-frame_size,4096,-lpc_type,none"
        "fs4096_mono16|44100|1|s16|16|-frame_size,4096,-compression_level,8"
        "fs4096_mono24|96000|1|s32|24|-frame_size,4096,-compression_level,8"
        "fs4096_20bit|48000|2|s32|20|-frame_size,4096,-compression_level,8"
        "fs4096_32bit|48000|2|s32|32|-frame_size,4096,-compression_level,5"
        "fs4096_32bit_ms|96000|2|s32|32|-frame_size,4096,-ch_mode,mid_side"
        "fs1024_8k|8000|1|s16|16|-frame_size,1024"
        "fs2048_22k|22050|2|s16|16|-frame_size,2048"
        "fs2048_32k|32000|2|s16|16|-frame_size,2048"
        "fs4096_88k|88200|2|s32|24|-frame_size,4096"
        "fs4096_176k|176400|2|s32|24|-frame_size,4096"
        "fs8192_384k|384000|2|s32|24|-frame_size,8192"
        "fs4096_6ch|48000|6|s16|16|-frame_size,4096")
    foreach(spec IN LISTS specs)
        string(REPLACE "|" ";" f "${spec}")
        list(GET f 0 name)
        list(GET f 1 rate)
        list(GET f 2 ch)
        list(GET f 3 sfmt)
        list(GET f 4 bits)
        list(GET f 5 opts)
        string(REPLACE "," ";" opts "${opts}")
        if(ch EQUAL 1)
            set(exprs "${expr0}")
        else()
            set(exprs "${expr0}")
            foreach(c RANGE 2 ${ch})
                if(c EQUAL 2)
                    set(exprs "${exprs}|${expr1}")
                else()
                    set(exprs "${exprs}|0.2*sin(2*PI*${c}00*t)")
                endif()
            endforeach()
        endif()
        set(out "${DIR}/ffmpeg/${name}.flac")
        execute_process(COMMAND "${FFMPEG}" -v error -y -f lavfi -i "aevalsrc=exprs=${exprs}:s=${rate}:d=3"
                                -sample_fmt ${sfmt} -bits_per_raw_sample ${bits} -c:a flac -strict -2 ${opts} "${out}"
                        RESULT_VARIABLE rc ERROR_VARIABLE err)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "ffmpeg could not encode ${name}: ${err}")
        endif()
        list(APPEND files "${out}")
    endforeach()
    file(GLOB generated "${DIR}/crafted/*.flac" "${DIR}/enc/*.flac")
    list(SORT generated)
    list(APPEND files ${generated})
endif()

set(failed 0)
set(count 0)
foreach(f IN LISTS files)
    execute_process(COMMAND "${PROG}" file "${f}" RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message("library comparison failed: ${f}\n${out}${err}")
        math(EXPR failed "${failed} + 1")
    endif()
    execute_process(COMMAND "${PROG}" fmt "${f}" OUTPUT_VARIABLE fmt OUTPUT_STRIP_TRAILING_WHITESPACE)
    separate_arguments(fmt)
    list(GET fmt 1 maxblock)
    list(GET fmt 0 fmt)
    execute_process(COMMAND "${FFMPEG}" -v error -i "${f}" -map 0:a -f ${fmt} -
                    COMMAND "${PROG}" pipe "${f}"
                    RESULTS_VARIABLE rcs OUTPUT_VARIABLE out ERROR_VARIABLE err)
    list(GET rcs 0 rc0)
    list(GET rcs 1 rc1)
    if(rc0 EQUAL 0 AND rc1 EQUAL 3 AND maxblock GREATER_EQUAL 32768)
        # ffmpeg's FLAC reader gives up on frames of 32768 samples and more
        # (it outputs nothing); the library and the signal or the MD5 cover them.
        list(APPEND no_reference "${f}")
    elseif(NOT rc0 EQUAL 0 OR NOT rc1 EQUAL 0)
        message("ffmpeg comparison failed (${rcs}): ${f}\n${out}${err}")
        math(EXPR failed "${failed} + 1")
    endif()
    math(EXPR count "${count} + 1")
endforeach()
list(LENGTH no_reference nnr)
message("compared ${count} files, ${failed} failures; ${nnr} with blocks of 32768 or more that ffmpeg did not decode")
if(failed GREATER 0)
    message(FATAL_ERROR "${failed} comparisons failed")
endif()
