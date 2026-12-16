# ldac.unity_matches_vendored: components/ldac/port/ldaclib.c includes the
# same library files in the same order as the vendored unity file's float
# branch, plus the table hook ldac_hot_tables.h and the port headers.
#   cmake -DVENDORED=<libldac/src/ldaclib.c> -DPORT=<port/ldaclib.c> -P check_unity.cmake
function(includes file out)
    file(STRINGS "${file}" lines REGEX "^#include \"")
    set(names)
    foreach(l IN LISTS lines)
        string(REGEX REPLACE "^#include \"([^\"]+)\".*" "\\1" n "${l}")
        list(APPEND names "${n}")
    endforeach()
    set(${out} "${names}" PARENT_SCOPE)
endfunction()
includes("${VENDORED}" v)
list(FILTER v EXCLUDE REGEX "fixp")
includes("${PORT}" p)
list(REMOVE_ITEM p "ldac_setpcm.h" "ldac_hot_tables.h" "ldac_bitalloc.h" "ldac_bitalloc_top.h" "ldac_frame_status.h" "ldac_sfc.h" "ldac_pack.h" "ldac_prof.h")
if(NOT v STREQUAL p)
    message(FATAL_ERROR "include lists differ:\n vendored float branch: ${v}\n port: ${p}")
endif()
message(STATUS "same ${v}")
