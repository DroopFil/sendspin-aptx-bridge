# faac.pin: the fetched checkout is the pinned commit with the recorded file
# hashes, the patches apply to it in order, and the patched tree the tests
# build from is exactly that result.
#
#   cmake -DFAAC_SRC=<checkout> -DPATCHED=<patched copy> -P faac_pin_check.cmake

include("${CMAKE_CURRENT_LIST_DIR}/../../../components/faac/faac_pin.cmake")
find_package(Git QUIET REQUIRED)

if(EXISTS "${FAAC_SRC}/.git")
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD WORKING_DIRECTORY "${FAAC_SRC}"
                    OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT head STREQUAL FAAC_UPSTREAM_COMMIT)
        message(FATAL_ERROR "checkout at ${head}, pin ${FAAC_UPSTREAM_COMMIT}")
    endif()
endif()
_faac_check_hashes("${FAAC_SRC}")

set(work "${PATCHED}.pincheck")
file(REMOVE_RECURSE "${work}")
file(STRINGS "${FAAC_UPSTREAM_SHA256}" lines)
set(files)
foreach(line IN LISTS lines)
    if(line MATCHES "^[0-9a-f]+  (.+)$")
        get_filename_component(sub "${CMAKE_MATCH_1}" DIRECTORY)
        file(COPY "${FAAC_SRC}/${CMAKE_MATCH_1}" DESTINATION "${work}/${sub}")
        list(APPEND files "${CMAKE_MATCH_1}")
    endif()
endforeach()
get_filename_component(parent "${work}" DIRECTORY)
foreach(p IN LISTS FAAC_PATCHES)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${parent}" GIT_ATTR_NOSYSTEM=1
                            "${GIT_EXECUTABLE}" ${FAAC_GIT_PLAIN_ARGS} apply --whitespace=nowarn "${p}"
                    WORKING_DIRECTORY "${work}" RESULT_VARIABLE rc ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${p} does not apply: ${err}")
    endif()
endforeach()
set(diff)
foreach(f IN LISTS files)
    file(SHA256 "${work}/${f}" a)
    file(SHA256 "${PATCHED}/${f}" b)
    if(NOT a STREQUAL b)
        list(APPEND diff "${f}")
    endif()
endforeach()
file(REMOVE_RECURSE "${work}")
if(diff)
    message(FATAL_ERROR "patched tree differs from a fresh application: ${diff}")
endif()
list(LENGTH files nfiles)
list(LENGTH FAAC_PATCHES npatches)
message(STATUS "pin ${FAAC_UPSTREAM_TAG} ${FAAC_UPSTREAM_COMMIT}: ${nfiles} files as recorded, ${npatches} patches apply")
