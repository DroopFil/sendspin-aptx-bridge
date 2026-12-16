# Configuration and ESP-IDF pin check, shared by the firmware project and
# the on-device benchmark (test/bench). Include it before project.cmake.
#
#   BOARD_ROOT  directory holding sdkconfig.defaults and tools/ci/idf-version
#               (the repository root)
#
# There is one board configuration: an ESP32 with PSRAM (WROVER class),
# described by sdkconfig.defaults. Boards without PSRAM are not supported.
# Each build directory keeps its own sdkconfig, so several builds (firmware,
# overlays, benchmark variants) can live side by side without one
# overwriting the configuration of another:
#   idf.py -B build-wrover build
#   idf.py -B build-lilygo-wrover -DOVERLAY=lilygo build
#   idf.py -B build-<name>-wrover -DOVERLAY=<a>,<b> build

if(NOT BOARD_ROOT)
    message(FATAL_ERROR "board.cmake: set BOARD_ROOT before including it")
endif()

# Optional configuration overlays: -DOVERLAY=<name>[,<name>...] applies
# tools/sdkconfig.overlay.<name> after sdkconfig.defaults, in the order given,
# so a later overlay wins over an earlier one (e.g. "rev1" builds for a
# revision 1 chip; "-DOVERLAY=netcon,dev" stacks two). A comma separates
# the names because a semicolon would need quoting on its way through the
# shell and idf.py. Every named file must exist, and every line of them
# must hold in the resolved configuration (board_check_config()): a
# misspelt name, or a line that Kconfig drops because its dependencies are
# not met, would otherwise build an image without the variant that was
# asked for.
#
# The list is fixed for a build directory, since its sdkconfig was seeded
# with it; the whole list, order included, is compared on every configure.
# The list is recorded in a file in the build directory, not only in the
# CMake cache: idf.py deletes CMakeCache.txt after every failed configure,
# including the refusal below, so a record kept only in the cache would let
# the next attempt with any other list through, and the image would be
# built from a configuration that does not match the list given. When
# OVERLAY is not given at all (for example after the cache was deleted),
# the recorded list is used.
set(_overlay_record "${CMAKE_BINARY_DIR}/overlay-list.txt")
unset(_overlay_of_build_dir)
if(EXISTS "${_overlay_record}")
    file(READ "${_overlay_record}" _overlay_of_build_dir)
    string(STRIP "${_overlay_of_build_dir}" _overlay_of_build_dir)
endif()
if(NOT DEFINED OVERLAY AND DEFINED _overlay_of_build_dir)
    set(OVERLAY "${_overlay_of_build_dir}")
endif()

set(_overlay_files "")
if(OVERLAY)
    if(OVERLAY MATCHES ";")
        message(FATAL_ERROR "OVERLAY='${OVERLAY}': separate overlay names with commas, not semicolons")
    endif()
    string(REPLACE "," ";" _overlay_names "${OVERLAY}")
    set(_overlay_seen "")
    foreach(_name IN LISTS _overlay_names)
        if(NOT _name MATCHES "^[A-Za-z0-9_-]+$")
            message(FATAL_ERROR "OVERLAY='${OVERLAY}': '${_name}' is not an overlay name "
                                "(letters, digits, '-' and '_'; names separated by single commas)")
        endif()
        if(_name IN_LIST _overlay_seen)
            message(FATAL_ERROR "OVERLAY='${OVERLAY}': '${_name}' is given more than once")
        endif()
        list(APPEND _overlay_seen "${_name}")
        set(_overlay_file "${BOARD_ROOT}/tools/sdkconfig.overlay.${_name}")
        if(NOT EXISTS "${_overlay_file}")
            message(FATAL_ERROR "OVERLAY='${OVERLAY}': ${_overlay_file} does not exist")
        endif()
        list(APPEND _overlay_files "${_overlay_file}")
    endforeach()
endif()

# Without an sdkconfig nothing has been seeded yet, and any list is accepted.
if(EXISTS "${CMAKE_BINARY_DIR}/sdkconfig" AND DEFINED _overlay_of_build_dir
   AND NOT "${_overlay_of_build_dir}" STREQUAL "${OVERLAY}")
    message(FATAL_ERROR "This build directory was configured with OVERLAY='${_overlay_of_build_dir}'; "
                        "use a separate build directory for OVERLAY='${OVERLAY}'.")
endif()
if(NOT EXISTS "${_overlay_record}" OR NOT "${_overlay_of_build_dir}" STREQUAL "${OVERLAY}")
    file(WRITE "${_overlay_record}" "${OVERLAY}\n")
endif()

set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
if(NOT DEFINED SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "${BOARD_ROOT}/sdkconfig.defaults")
    # A project other than the firmware (test/bench) adds its own defaults on
    # top; applied after the repository's, so they win.
    if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL BOARD_ROOT
       AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdkconfig.defaults.project")
        list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_SOURCE_DIR}/sdkconfig.defaults.project")
    endif()
    list(APPEND SDKCONFIG_DEFAULTS ${_overlay_files})
endif()
message(STATUS "Overlay: ${OVERLAY}; sdkconfig: ${SDKCONFIG}")

# The A2DP vendor codec API exists only on ESP-IDF master, so the project is
# pinned to one master commit, recorded in tools/ci/idf-version (the CI build
# installs exactly that commit). Another commit may change that API or the
# Bluetooth stack behaviour the firmware depends on; warn loudly instead of
# failing, so a deliberate upgrade is still possible.
file(STRINGS "${BOARD_ROOT}/tools/ci/idf-version" PINNED_IDF_COMMIT LIMIT_COUNT 1 REGEX "^[0-9a-f]+$")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BOARD_ROOT}/tools/ci/idf-version")
string(LENGTH "${PINNED_IDF_COMMIT}" _pin_len)
if(NOT _pin_len EQUAL 40)
    message(FATAL_ERROR "tools/ci/idf-version must hold one full ESP-IDF commit hash")
endif()
find_package(Git QUIET)
set(_idf_head "")
if(GIT_FOUND AND EXISTS "$ENV{IDF_PATH}")
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "$ENV{IDF_PATH}" rev-parse HEAD
                    OUTPUT_VARIABLE _idf_head OUTPUT_STRIP_TRAILING_WHITESPACE
                    ERROR_QUIET RESULT_VARIABLE _git_rc)
    if(NOT _git_rc EQUAL 0)
        set(_idf_head "")
    endif()
endif()
if(_idf_head STREQUAL "")
    message(WARNING "Cannot determine the ESP-IDF commit at '$ENV{IDF_PATH}'. "
                    "This project is pinned to ESP-IDF ${PINNED_IDF_COMMIT} (tools/ci/idf-version).")
elseif(NOT _idf_head STREQUAL PINNED_IDF_COMMIT)
    message(WARNING "\n"
        "*****************************************************************\n"
        " ESP-IDF at $ENV{IDF_PATH} is at commit\n"
        "   ${_idf_head}\n"
        " but this project is pinned to\n"
        "   ${PINNED_IDF_COMMIT}\n"
        " (tools/ci/idf-version). The A2DP vendor codec API is not part of\n"
        " any ESP-IDF release and may differ between master commits.\n"
        " See docs/DECISIONS.md.\n"
        "*****************************************************************")
else()
    message(STATUS "ESP-IDF is at the pinned commit ${PINNED_IDF_COMMIT}")
endif()

# Build only main, esp_psram and what they require, not every component in
# ESP-IDF and components/. esp_psram is listed explicitly: a component that is
# not part of the build has no Kconfig, and the PSRAM settings in the
# defaults would then be dropped without an error.
if(NOT DEFINED COMPONENTS)
    set(COMPONENTS main esp_psram)
endif()

# Call after project(): stop if PSRAM support did not survive configuration
# (for example a defaults file that was not applied, or an sdkconfig edited
# by hand). The firmware does not fit in internal RAM alone. Also stops when
# the panic handler would halt instead of restarting (board_ocd.cmake), and
# when a line of the overlays does not hold (tools/overlay_check.py).
#
#   board_check_config()                 PSRAM required: the image must stop
#                                        at boot when the chip is missing
#   board_check_config(PSRAM_OPTIONAL)   PSRAM support compiled in, but the
#                                        image runs on without the chip
#                                        (CONFIG_SPIRAM_IGNORE_NOTFOUND=y);
#                                        for the recovery image, which has to
#                                        stay reachable on a board whose
#                                        PSRAM failed
include("${CMAKE_CURRENT_LIST_DIR}/board_ocd.cmake")

function(board_check_config)
    cmake_parse_arguments(_bcc "PSRAM_OPTIONAL" "" "" ${ARGN})
    if(_bcc_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "board_check_config: unknown argument(s) ${_bcc_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT CONFIG_SPIRAM)
        message(FATAL_ERROR "CONFIG_SPIRAM is off in ${SDKCONFIG}; this firmware requires PSRAM")
    endif()
    if(_bcc_PSRAM_OPTIONAL)
        if(NOT CONFIG_SPIRAM_IGNORE_NOTFOUND)
            message(FATAL_ERROR "CONFIG_SPIRAM_IGNORE_NOTFOUND is off in ${SDKCONFIG}; this image must "
                                "keep running on a board whose PSRAM is missing")
        endif()
    elseif(CONFIG_SPIRAM_IGNORE_NOTFOUND)
        message(FATAL_ERROR "CONFIG_SPIRAM_IGNORE_NOTFOUND is on in ${SDKCONFIG}; a board without "
                            "working PSRAM must stop at boot, not run on without it")
    endif()
    board_check_ocdaware("${CONFIG_ESP_DEBUG_OCDAWARE}" "${BOARD_ALLOW_OCDAWARE}" "${SDKCONFIG}")
    if(_overlay_files)
        idf_build_get_property(python PYTHON)
        execute_process(
            COMMAND ${python} "${BOARD_ROOT}/tools/overlay_check.py" "${SDKCONFIG}"
                    "${CMAKE_BINARY_DIR}/config/kconfig_menus.json" ${_overlay_files}
            RESULT_VARIABLE _rc)
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR "OVERLAY='${OVERLAY}': the lines above do not hold in ${SDKCONFIG}; "
                                "fix the overlay or the options it needs")
        endif()
    endif()
endfunction()

# Call after project(): budgets of static internal RAM, checked on the link
# map after every link. A component listed here keeps only the working
# memory of hot paths in internal RAM (hooks in the radio's contexts); its
# state and every text it shows live in external RAM, allocated at start
# or while a reader formats. The check fails the build when the component
# grows past its budget (tools/static_ram.py).
#   libcoex_policy.a   the hooks' counters and windows, the handles of the
#                      policy's task; the state is allocated from PSRAM
set(BOARD_STATIC_RAM_COEX_POLICY 512)

function(board_static_ram_budgets)
    if(NOT CONFIG_BRIDGE_COEX_POLICY)
        return()
    endif()
    idf_build_get_property(elf EXECUTABLE)
    idf_build_get_property(python PYTHON)
    set(mapfile "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.map")
    add_custom_command(TARGET ${elf} POST_BUILD
        COMMAND ${python} "${BOARD_ROOT}/tools/static_ram.py" "${mapfile}" libcoex_policy.a
                --limit ${BOARD_STATIC_RAM_COEX_POLICY}
        VERBATIM)
endfunction()

# Call after project(): wrapped symbols that must be reached only through
# their wrappers. A wrap that the linker did not apply to a call site (a
# reference from the same object file, a changed symbol name) would leave a
# path around the wrapper; the check on the linked image fails the build
# then (tools/wrap_check.py).
#   restore_lpc_32bit_asm, restore_lpc_64bit_asm
#       where the external RAM cache workaround is on, the FLAC library's
#       prediction restore assembly is reached only through the guards
#       components/flac_stream wraps around it (flac_stream_libguard.c)
#   esp_vhci_host_send_packet, esp_vhci_host_register_callback
#       the completion record of the Bluetooth send path
#       (CONFIG_BT_SOURCE_ACKWIN, development images, bt_ackwin.c): a
#       bypassed send would leave packets out of the record
function(board_wrap_checks)
    set(symbols)
    if(CONFIG_SPIRAM_CACHE_WORKAROUND)
        list(APPEND symbols restore_lpc_32bit_asm restore_lpc_64bit_asm)
    endif()
    if(CONFIG_BT_SOURCE_ACKWIN)
        list(APPEND symbols esp_vhci_host_send_packet esp_vhci_host_register_callback)
    endif()
    if(NOT symbols)
        return()
    endif()
    idf_build_get_property(elf EXECUTABLE)
    idf_build_get_property(python PYTHON)
    set(objdump "${CMAKE_OBJDUMP}")
    if(NOT objdump)
        set(objdump "xtensa-esp32-elf-objdump")
    endif()
    add_custom_command(TARGET ${elf} POST_BUILD
        COMMAND ${python} "${BOARD_ROOT}/tools/wrap_check.py" --objdump "${objdump}"
                "$<TARGET_FILE:${elf}>" ${symbols}
        VERBATIM)
endfunction()

# Call after project(): every entry of this repository's linker fragments
# (components/*/*.lf, main/) must match an archive, object, function or
# input section of the link. An entry that matches nothing places nothing
# and passes the linker silently: a function moved to another file, an
# object renamed with its source, or a function now inlined into its caller
# stays in flash and pays the cache on every call. The check on the link
# map fails the build then (tools/fragment_check.py). A component that
# leaves a fragment's object or symbol out of some configurations appends
# "archive:object[:symbol]" (shell patterns allowed) to the build property
# BOARD_FRAGMENT_ABSENT in those configurations.
function(board_fragment_check)
    idf_build_get_property(elf EXECUTABLE)
    idf_build_get_property(python PYTHON)
    idf_build_get_property(absent BOARD_FRAGMENT_ABSENT)
    set(absent_args)
    foreach(a ${absent})
        list(APPEND absent_args --absent "${a}")
    endforeach()
    add_custom_command(TARGET ${elf} POST_BUILD
        COMMAND ${python} "${BOARD_ROOT}/tools/fragment_check.py"
                --map "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.map" --sdkconfig "${SDKCONFIG}"
                --fragments-list "${CMAKE_BINARY_DIR}/ldgen_fragments"
                --under "${BOARD_ROOT}/components" --under "${BOARD_ROOT}/main" ${absent_args}
        VERBATIM)
endfunction()

# Call after project() in every project of this repository. In the update
# layout (partitions.csv: ota_0 for the application, ota_1 for recovery)
# ESP-IDF's "flash" and "app-flash" targets write any image to the first
# application slot, so the recovery image would replace the application,
# and "flash" also writes a blank otadata, which drops recovery's entry:
# an application that later fails to confirm itself would then have no
# rollback target. Both targets therefore fail before esptool runs, with a
# pointer to tools/flash.sh, which places each image by its project and
# writes otadata only on request, with both entries. A table with a single
# application partition keeps both targets.
function(board_flash_guard)
    partition_table_get_partition_info(_factory_offset "--partition-type app --partition-subtype factory" "offset")
    partition_table_get_partition_info(_ota0_offset "--partition-type app --partition-subtype ota_0" "offset")
    partition_table_get_partition_info(_ota1_offset "--partition-type app --partition-subtype ota_1" "offset")
    if(NOT _ota0_offset OR (NOT _factory_offset AND NOT _ota1_offset))
        return()
    endif()
    add_custom_target(board_flash_guard
        COMMAND ${CMAKE_COMMAND} -E echo
                "idf.py flash/app-flash would write this image to the first application slot and a blank"
                "otadata, which overwrites the application or recovery and drops the rollback target."
                "Use tools/flash.sh <build-dir> (see tools/README.md)."
        COMMAND ${CMAKE_COMMAND} -E false
        VERBATIM)
    foreach(_t flash app-flash)
        if(TARGET ${_t})
            add_dependencies(${_t} board_flash_guard)
        endif()
    endforeach()
endfunction()
