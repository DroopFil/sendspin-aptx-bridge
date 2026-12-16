# Double-precision check of the FAAC library as built for the target:
#
#   cmake -DOBJDUMP=<objdump> -DLIB=<libfaac.a> -P check_symbols.cmake
#
# The ESP32 computes double precision in software, so a double-precision
# helper of the compiler's run-time library (__adddf3, __muldf3,
# __extendsfdf2, ...) or a double-precision C library routine (sin, cos,
# sqrt, pow, ...) called on the frame path costs far more per frame than
# the host suggests. The library is compiled with one section per
# function; the check reads the relocations of each function's section
# and fails when a function outside the allow-list below references such
# a symbol. The allow-list holds the table generators, which run once when
# the first encoder opens, and the one comparison per frame of AACstereo()
# with a double constant (the host test faac.no_double scans the sources
# with the same list).

if(NOT OBJDUMP OR NOT LIB)
    message(FATAL_ERROR "usage: cmake -DOBJDUMP=<objdump> -DLIB=<lib> -P check_symbols.cmake")
endif()

set(allowed fft_init_tables faac_fft_init_tables FilterBankTablesInit QuantizeInit kbd_window AACstereo)
set(pattern "^(sin|cos|tan|asin|acos|atan|atan2|exp|log|log10|pow|sqrt|floor|ceil|fabs|fmod|__[a-z]+df[23]|__extendsfdf2|__truncdfsf2|__fix[a-z]*dfsi|__float[a-z]*sidf|__[a-z]*didf|__fix[a-z]*dfdi)$")

execute_process(COMMAND "${OBJDUMP}" -r "${LIB}" OUTPUT_VARIABLE out RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${OBJDUMP} -r ${LIB} failed (${rc})")
endif()
string(REGEX MATCHALL "[^\n]+" lines "${out}")
set(func)
set(bad)
set(seen)
foreach(line IN LISTS lines)
    if(line MATCHES "^RELOCATION RECORDS FOR \\[\\.(text|literal)\\.([A-Za-z0-9_]+)\\]")
        set(func "${CMAKE_MATCH_2}")
    elseif(line MATCHES "^RELOCATION RECORDS FOR")
        set(func)
    elseif(func AND line MATCHES "[ \t]([A-Za-z0-9_]+)(\\+0x[0-9a-f]+)?$")
        set(sym "${CMAKE_MATCH_1}")
        if(sym MATCHES "${pattern}")
            list(FIND allowed "${func}" i)
            if(i LESS 0)
                list(APPEND bad "${func}: ${sym}")
            else()
                list(APPEND seen "${func}: ${sym}")
            endif()
        endif()
    endif()
endforeach()
list(REMOVE_DUPLICATES bad)
list(REMOVE_DUPLICATES seen)
if(seen)
    list(JOIN seen ", " seen_text)
    message(STATUS "FAAC: double precision in allowed functions: ${seen_text}")
endif()
if(bad)
    list(JOIN bad ", " bad_text)
    message(FATAL_ERROR "FAAC: double precision outside the allow-list: ${bad_text}")
endif()
message(STATUS "FAAC: no double precision outside the allow-list")
