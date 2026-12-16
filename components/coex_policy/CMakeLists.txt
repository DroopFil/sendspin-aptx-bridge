# Coexistence policy (README.md): the per-stream choice of
# the Bluetooth/Wi-Fi share (the files of coex_policy_logic.cmake, pure C,
# tested on the host in test/host/coex_policy), the radio part that installs it
# (coex_policy_radio.c, the only file that touches the closed libraries),
# the glue between events, logic and radio (coex_policy_core.c, also tested
# on the host), the text its readers make of the numbers the logic and the
# glue hand over (coex_policy_text.c, coex_policy_show.c) and the task,
# events, setting, console and status around it (coex_policy.c). The
# application's interface is include/coex_policy.h.
#
# Built only with CONFIG_BRIDGE_COEX_POLICY. Without it the component
# registers its header directory and no sources and links no wrapper, so the
# default image is unchanged.
#
# Identity of the closed libraries: the radio part relies on
# offsets and objects read in four archives of one ESP-IDF commit. Their
# SHA-256 and the coexistence library's version string are recorded in
# tools/ci/idf-libs.sha256. At configure time the archives of the ESP-IDF in
# use are hashed: all equal, coex_policy_radio.c is compiled and the
# wrappers are linked; any difference, coex_policy_radio_none.c is compiled
# instead and the build says which archive differs. Variables:
#   COEX_POLICY_LIBS_SHA256  the hash file (default: the repository's); CI
#                            gives a deliberately wrong one to check the
#                            fallback
#   COEX_POLICY_LIBS_STRICT  ON: a difference stops the build (the release
#                            build must not silently lose the own table)

# Read in every build, so that a build without the policy that is given
# the variable (the release target) does not warn about it.
set(coex_policy_strict "${COEX_POLICY_LIBS_STRICT}")

include("${CMAKE_CURRENT_LIST_DIR}/coex_policy_logic.cmake")

set(coex_policy_srcs)
set(coex_policy_whole)
set(coex_policy_radio "")

if(CONFIG_BRIDGE_COEX_POLICY AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    list(APPEND coex_policy_srcs ${COEX_POLICY_LOGIC_SRCS} "coex_policy_valve.c" "coex_policy_text.c" "coex_policy_trace.c" "coex_policy_core.c"
                                 "coex_policy_show.c" "coex_policy.c")
    set(coex_policy_radio "none")
    set(coex_policy_none_why "config")
    if(CONFIG_BRIDGE_COEX_POLICY_TABLE)
        include("${CMAKE_CURRENT_LIST_DIR}/coex_policy_libs.cmake")
        coex_policy_check_libs(coex_policy_libs_ok coex_policy_lib_version)
        if(coex_policy_libs_ok)
            set(coex_policy_radio "radio")
        else()
            set(coex_policy_none_why "libs")
        endif()
    endif()
    if(coex_policy_radio STREQUAL "radio")
        list(APPEND coex_policy_srcs "coex_policy_radio.c")
        if(CONFIG_BRIDGE_COEX_POLICY_TICKTOCK)
            list(APPEND coex_policy_srcs "coex_policy_ttl.c" "coex_policy_tt.c")
            set(coex_policy_tt ON)
        endif()
        # The wrappers are only referenced through the linker's --wrap, so
        # the whole archive is linked.
        set(coex_policy_whole WHOLE_ARCHIVE)
    else()
        list(APPEND coex_policy_srcs "coex_policy_radio_none.c")
    endif()
endif()

idf_component_register(
    SRCS ${coex_policy_srcs}
    INCLUDE_DIRS "." "include"
    PRIV_REQUIRES esp_wifi esp_coex esp_timer esp_event config log
    ${coex_policy_whole})

if(coex_policy_radio STREQUAL "radio")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        "COEX_POLICY_LIB_VERSION=\"${coex_policy_lib_version}\"")
    # Link-time wrappers (-Wl,--wrap): the callers' references go to
    # __wrap_<name>, which passes them on to __real_<name>. Only references
    # from another object file are redirected; the callers are named in
    # coex_policy_radio.c.
    foreach(f coex_schm_status_bit_set coex_schm_status_bit_clear
              coex_schm_process_restart esp_wifi_internal_reg_rxcb)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
    endforeach()
    if(coex_policy_tt)
        # coex_policy_tt.c: tick-tock, and the FreeRTOS hook of its
        # network-task core switch forced into the kernel's tasks.c.
        target_compile_definitions(${COMPONENT_LIB} PRIVATE CXP_TT=1)
        idf_component_get_property(ctt_freertos_lib freertos COMPONENT_LIB)
        target_compile_options(${ctt_freertos_lib} PRIVATE
            "$<$<COMPILE_LANGUAGE:C>:SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/coex_policy_tt_trace.h>")
    endif()
elseif(coex_policy_radio STREQUAL "none")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        "COEX_POLICY_NONE_WHY=\"${coex_policy_none_why}\"")
endif()
