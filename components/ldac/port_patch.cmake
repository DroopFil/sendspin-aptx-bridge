# The library files the port compiles in changed form, made at configure
# time from the vendored files (libldac/, byte-identical to upstream) and
# the patch series in patches/ (README.md, "The port"). Included by the
# component (components/ldac/CMakeLists.txt) and by the host tests
# (test/host/CMakeLists.txt).
#
#   ldac_port_sources(<dst_dir>)
#       Copies the files the patches change into a fresh <dst_dir> and
#       applies the patches in order. A patch that does not apply stops the
#       configuration. The caller puts <dst_dir> on the include path of
#       port/ldaclib.c before libldac/src, so that its includes of those
#       files find the patched copies; the files the patches leave alone
#       come from libldac/src. A change of a patch or of a patched vendored
#       file configures again.

include_guard(GLOBAL)

set(LDAC_PORT_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(LDAC_PORT_PATCHES
    "${CMAKE_CURRENT_LIST_DIR}/patches/0001-narrow-spectra.patch"
    "${CMAKE_CURRENT_LIST_DIR}/patches/0002-port-entry-points.patch")
set(LDAC_PORT_PATCHED_FILES
    ldac.h quant_ldac.c bitalloc_ldac.c bitalloc_sub_ldac.c pack_ldac.c ldaclib_api.c)

function(ldac_port_sources dst)
    find_package(Git QUIET REQUIRED)
    file(REMOVE_RECURSE "${dst}")
    file(MAKE_DIRECTORY "${dst}")
    set(deps ${LDAC_PORT_PATCHES})
    foreach(f IN LISTS LDAC_PORT_PATCHED_FILES)
        file(COPY "${LDAC_PORT_DIR}/libldac/src/${f}" DESTINATION "${dst}")
        list(APPEND deps "${LDAC_PORT_DIR}/libldac/src/${f}")
    endforeach()
    get_filename_component(parent "${dst}" DIRECTORY)
    foreach(p IN LISTS LDAC_PORT_PATCHES)
        # GIT_CEILING_DIRECTORIES: the copy lies inside this repository's
        # work tree (a build directory); git apply must take the copy, not
        # the repository's root, as the base of the patch's paths. The line
        # endings stay as in the patch whatever the user's git converts, by
        # its configuration or by an attributes file.
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${parent}" GIT_ATTR_NOSYSTEM=1
                    "${GIT_EXECUTABLE}" -c core.autocrlf=false -c core.eol=lf -c core.attributesFile=/dev/null
                    apply --whitespace=nowarn "${p}"
            WORKING_DIRECTORY "${dst}" RESULT_VARIABLE rc ERROR_VARIABLE err)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "LDAC port patch ${p} does not apply to the vendored library: ${err}")
        endif()
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${deps})
endfunction()
