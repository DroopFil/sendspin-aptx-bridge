# AAC LC encoder: FAAC (fetched at build time at a pinned commit, LGPL-2.1
# or later, with the project's patches) and the project's frame-level
# wrapper (aac_enc.c, include/aac_enc.h). See README.md.
#
# Without CONFIG_CODEC_AAC the component is empty: nothing is fetched,
# compiled or linked. It is still a requirement of components/codec in
# every configuration, because component requirements are resolved before
# the project configuration is known (components/codec/CMakeLists.txt).
#
# With it: the pinned commit is fetched into the build directory and
# checked (commit and SHA-256 of every file used), the patches of patches/
# are applied in order to a copy (a patch that does not apply stops the
# build), and the LC-only encoder is compiled from that copy with the
# allocation macros routed to the wrapper's pools (port/faac_port.h).
# Offline: -DFETCHCONTENT_SOURCE_DIR_FAAC_UPSTREAM=<checkout of the pin>.

# FAAC_BUILD (cache variable): build without CONFIG_CODEC_AAC, for the
# benchmark app (test/bench), which does not include components/codec.
if(CMAKE_BUILD_EARLY_EXPANSION OR NOT (CONFIG_CODEC_AAC OR FAAC_BUILD))
    idf_component_register()
    return()
endif()

include("${CMAKE_CURRENT_LIST_DIR}/faac_pin.cmake")
faac_fetch(faac_upstream_dir)
set(faac_src "${CMAKE_BINARY_DIR}/faac-patched")
faac_patched_copy("${faac_upstream_dir}" "${faac_src}" ${FAAC_PATCHES})

set(faac_lib_srcs)
foreach(f IN LISTS FAAC_LC_SOURCES)
    list(APPEND faac_lib_srcs "${faac_src}/${f}")
endforeach()

idf_component_register(
    SRCS
        ${faac_lib_srcs}
        "aac_enc.c"
        "port/faac_port.c"
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "port"
        "${faac_src}/include"
        "${faac_src}/libfaac"
        "${faac_src}/common"
    PRIV_REQUIRES
        heap
        esp_hw_support)

target_compile_definitions(${COMPONENT_LIB} PRIVATE ${FAAC_LC_DEFINITIONS} FAAC_WHOLE_FRAMES=1)
# FAAC_STATS (cache variable, the benchmark only): the library's counters,
# among them the frames the ceiling made it code again
# (aac_enc_requant_frames()). Same bitstream; a little more work per frame
# and a diagnostics print at every close.
if(FAAC_STATS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE FAAC_STATS=1)
endif()
# Own optimisation level, after the build-wide one, so a size-optimised
# image does not slow the encoder by itself (as for components/ldac).
target_compile_options(${COMPONENT_LIB} PRIVATE ${FAAC_LC_OPTIONS})

# The library: allocation macros through the forced include; compiled as
# published, its warnings are not turned into errors.
set_source_files_properties(${faac_lib_srcs} PROPERTIES
    COMPILE_OPTIONS "-include;${COMPONENT_DIR}/port/faac_port.h;-Wno-error")
set_source_files_properties("port/faac_port.c" PROPERTIES
    COMPILE_OPTIONS "-include;${COMPONENT_DIR}/port/faac_port.h")

# Double-precision check of the built library (check_symbols.cmake):
#   cmake --build <build dir> --target faac_check_symbols
add_custom_target(faac_check_symbols
    COMMAND "${CMAKE_COMMAND}" "-DOBJDUMP=${CMAKE_OBJDUMP}" "-DLIB=$<TARGET_FILE:${COMPONENT_LIB}>"
            -P "${COMPONENT_DIR}/check_symbols.cmake"
    DEPENDS ${COMPONENT_LIB}
    VERBATIM)

message(STATUS "AAC encoder: FAAC ${FAAC_UPSTREAM_TAG} with ${faac_src}")
