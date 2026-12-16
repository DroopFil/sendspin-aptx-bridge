# LDAC encoder: Sony's libldac (libldac/, vendored unmodified, Apache-2.0)
# and the project's frame-level wrapper (ldac_enc.c, include/ldac_enc.h).
# See README.md.
#
# Only the library layer is compiled: libldac/src/ldaclib.c is a unity file
# that includes the other library sources. The stock transport layer
# (libldac/src/ldacBT.c) and the adaptive bit rate library (libldac/abr/)
# are vendored with the tree but not compiled into the firmware; the host
# tests build ldacBT.c from the upstream checkout as the reference encoder.
#
# The firmware builds one variant: the library's float build with the
# single-precision square root, the project's port of the library layer
# (port/ldaclib.c) and the wrapper context in internal RAM. Development
# builds (the benchmark app in test/bench, measurement builds of the
# firmware) choose others through cache variables:
#
#   LDAC_ARITH=float|fixed     float build, or the library's fixed-point
#                              build (-D_32BIT_FIXED_POINT), which compiles
#                              the vendored unity file and no port
#   LDAC_SQRT=single|stock     float build only: the library's double-
#                              precision sqrt() mapped to sqrtf() through
#                              the forced include port/ldac_port.h (same
#                              output, no double-precision calls), or left
#                              as published
#   LDAC_CTX=internal|psram    where the wrapper context with its input
#                              scratch is allocated; psram only on a chip
#                              without the cache workaround
#   LDAC_PROFILE=ON            cycle counts per encoder stage
#                              (port/ldac_prof.h, float build)
#   LDAC_LIB_OPTS_EXTRA="..."  further options for the library's unity file

set(ldac_arith float)
if(LDAC_ARITH)
    set(ldac_arith "${LDAC_ARITH}")
endif()
if(NOT ldac_arith MATCHES "^(float|fixed)$")
    message(FATAL_ERROR "LDAC_ARITH='${ldac_arith}' is not one of: float fixed")
endif()

set(ldac_sqrt single)
if(LDAC_SQRT)
    set(ldac_sqrt "${LDAC_SQRT}")
endif()
if(NOT ldac_sqrt MATCHES "^(stock|single)$")
    message(FATAL_ERROR "LDAC_SQRT='${ldac_sqrt}' is not one of: stock single")
endif()
if(ldac_arith STREQUAL "fixed")
    # The fixed-point build has no floating-point square root.
    set(ldac_sqrt stock)
endif()

set(ldac_ctx internal)
if(LDAC_CTX)
    set(ldac_ctx "${LDAC_CTX}")
endif()
if(NOT ldac_ctx MATCHES "^(internal|psram)$")
    message(FATAL_ERROR "LDAC_CTX='${ldac_ctx}' is not one of: internal psram")
endif()
if(ldac_ctx STREQUAL "psram" AND CONFIG_LDAC_LIB_NO_PSRAM_FIX)
    message(FATAL_ERROR "LDAC_CTX=psram: this chip's library build keeps every address internal")
endif()

# The float build compiles the library from port/ldaclib.c: the vendored
# unity file's include list with the project's replacements (README.md,
# "The port"). The fixed-point build compiles the vendored unity file.
set(ldac_unity "libldac/src/ldaclib.c")
if(ldac_arith STREQUAL "float")
    set(ldac_unity "port/ldaclib.c")
endif()

idf_component_register(
    SRCS
        "${ldac_unity}"
        "ldac_enc.c"
        "port/ldac_state_pool.c"
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "libldac/inc"
        "libldac/src"
        "port"
    LDFRAGMENTS
        "ldac_hot.lf")

if(ldac_arith STREQUAL "fixed")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE _32BIT_FIXED_POINT)
    # The port's own tables that ldac_hot.lf places are not in this build (tools/fragment_check.py).
    idf_build_set_property(BOARD_FRAGMENT_ABSENT "libldac.a:ldaclib:ga_port_*" APPEND)
endif()
if(ldac_unity STREQUAL "port/ldaclib.c")
    # The patched library files the port includes (port_patch.cmake), found
    # before the vendored ones; ldac_state_pool.c sizes the state from the
    # same structures.
    include("${COMPONENT_DIR}/port_patch.cmake")
    ldac_port_sources("${CMAKE_CURRENT_BINARY_DIR}/port_src")
    target_include_directories(${COMPONENT_LIB} BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/port_src")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LDAC_PORT=1)
endif()
if(LDAC_PROFILE)
    if(NOT ldac_unity STREQUAL "port/ldaclib.c")
        message(FATAL_ERROR "LDAC_PROFILE needs the float build (the port)")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LDAC_PORT_PROFILE=1)
endif()
if(ldac_ctx STREQUAL "psram")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LDAC_ENC_CTX_PSRAM=1)
endif()

# The component sets its own optimisation level, so a size-optimised image
# does not slow the encoder by itself; target options come after the
# build-wide ones and GCC uses the last -O. No fused multiply-add: the host
# reference is built with the same option, so the float build computes the
# same values on both.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -ffp-contract=off)

# The vendored library is compiled as published; its warnings are not
# turned into errors.
set(ldac_lib_opts "-Wno-error")
# CONFIG_LDAC_LIB_NO_PSRAM_FIX (chips with the cache workaround): the library
# without the workaround's barriers; the wrapper keeps every address the library touches
# in internal RAM or flash (LDAC_ENC_INTERNAL_IO, ldac_enc.c) and is compiled
# with the workaround like the rest of the image.
if(CONFIG_LDAC_LIB_NO_PSRAM_FIX AND CONFIG_SPIRAM_CACHE_WORKAROUND)
    if(CONFIG_SPIRAM_RODATA)
        message(FATAL_ERROR "LDAC_LIB_NO_PSRAM_FIX: the library's tables would be read from external RAM (SPIRAM_RODATA)")
    endif()
    list(APPEND ldac_lib_opts "-mno-fix-esp32-psram-cache-issue")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LDAC_ENC_INTERNAL_IO=1)
    set(ldac_fix "off")
else()
    set(ldac_fix "as the image")
endif()
if(ldac_sqrt STREQUAL "single")
    list(APPEND ldac_lib_opts "-include" "${COMPONENT_DIR}/port/ldac_port.h")
    set_source_files_properties("${ldac_unity}" PROPERTIES COMPILE_DEFINITIONS LDAC_PORT_SQRT_SINGLE)
endif()
# Measurement builds only: further options for the library's unity file
# (idf.py -DLDAC_LIB_OPTS_EXTRA="-O3;-funroll-loops"), reported below.
if(LDAC_LIB_OPTS_EXTRA)
    list(APPEND ldac_lib_opts ${LDAC_LIB_OPTS_EXTRA})
    message(STATUS "LDAC library: extra compile options ${LDAC_LIB_OPTS_EXTRA}")
endif()
set_source_files_properties("${ldac_unity}" PROPERTIES COMPILE_OPTIONS "${ldac_lib_opts}")

# Check: no double-precision references with the single-precision
# square root (check_symbols.cmake). Run as a build target:
#   cmake --build <build dir> --target ldac_check_symbols
add_custom_target(ldac_check_symbols
    COMMAND "${CMAKE_COMMAND}" "-DNM=${CMAKE_NM}" "-DLIB=$<TARGET_FILE:${COMPONENT_LIB}>" "-DSQRT=${ldac_sqrt}"
            -P "${COMPONENT_DIR}/check_symbols.cmake"
    DEPENDS ${COMPONENT_LIB}
    VERBATIM)

message(STATUS "LDAC encoder: arithmetic ${ldac_arith}, square root ${ldac_sqrt}, context ${ldac_ctx}, library cache workaround ${ldac_fix}")
