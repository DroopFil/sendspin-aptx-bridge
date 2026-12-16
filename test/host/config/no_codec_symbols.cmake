# config.no_codec_symbols: the settings library references no symbol of the
# codec component (codec_*, ldac_*, bt_source_*).
#
#   cmake -DNM=<nm> -DLIB=<libconfig_host.a> -P no_codec_symbols.cmake

if(NOT NM OR NOT LIB)
    message(FATAL_ERROR "usage: cmake -DNM=<nm> -DLIB=<lib> -P no_codec_symbols.cmake")
endif()

execute_process(COMMAND "${NM}" -u "${LIB}"
    OUTPUT_VARIABLE out
    RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${NM} -u ${LIB} failed (${rc})")
endif()

string(REGEX MATCHALL "[^\n]+" lines "${out}")
set(bad)
set(undefined 0)
foreach(line IN LISTS lines)
    string(STRIP "${line}" line)
    if(line MATCHES "^U ")
        math(EXPR undefined "${undefined} + 1")
        string(REGEX REPLACE "^U +" "" sym "${line}")
        if(sym MATCHES "^_?(codec_|ldac_|bt_source_)")
            list(APPEND bad "${sym}")
        endif()
    endif()
endforeach()

if(undefined EQUAL 0)
    message(FATAL_ERROR "${NM} -u ${LIB} listed no undefined symbols; the check would prove nothing")
endif()
if(bad)
    list(JOIN bad ", " bad_text)
    message(FATAL_ERROR "the settings library references codec symbols: ${bad_text}")
endif()
message(STATUS "settings library: ${undefined} undefined symbols, none of the codecs")
