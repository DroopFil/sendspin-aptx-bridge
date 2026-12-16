# Undefined-symbol check of the LDAC library as built for the target:
#
#   cmake -DNM=<nm> -DLIB=<libldac.a> -DSQRT=<stock|single> -P check_symbols.cmake
#
# With the single-precision square root (LDAC_SQRT=single) the library must
# not reference sqrt() or any double-precision helper of the compiler's
# run-time library (__extendsfdf2, __truncdfsf2, __adddf3, __muldf3, ...):
# such a reference means a double-precision path is still in the encoder,
# which on the ESP32 runs in software and costs far more time per frame than
# the single-precision path the option is meant to give. A host link cannot
# show this (the host has double-precision hardware), so the check runs on
# the firmware build's library. With the stock square root the references
# are listed and the check passes.

if(NOT NM OR NOT LIB OR NOT SQRT)
    message(FATAL_ERROR "usage: cmake -DNM=<nm> -DLIB=<lib> -DSQRT=<stock|single> -P check_symbols.cmake")
endif()

execute_process(COMMAND "${NM}" -u "${LIB}"
    OUTPUT_VARIABLE out
    RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${NM} -u ${LIB} failed (${rc})")
endif()

string(REGEX MATCHALL "[^\n]+" lines "${out}")
set(bad)
foreach(line IN LISTS lines)
    string(STRIP "${line}" line)
    if(line MATCHES "^U ")
        string(REGEX REPLACE "^U +" "" sym "${line}")
        if(sym MATCHES "^(sqrt|__extendsfdf2|__truncdfsf2|__.*df3|__.*df2|__.*dfsi|__.*sidf|__.*didf|__.*dfdi)$")
            list(APPEND bad "${sym}")
        endif()
    endif()
endforeach()
list(REMOVE_DUPLICATES bad)

if(bad)
    list(JOIN bad ", " bad_text)
    if(SQRT STREQUAL "single")
        message(FATAL_ERROR "LDAC library references double-precision symbols: ${bad_text}")
    endif()
    message(STATUS "LDAC library (square root ${SQRT}) references: ${bad_text}")
else()
    message(STATUS "LDAC library (square root ${SQRT}): no double-precision references")
endif()
