# Tests of components/fastaead (ChaCha20-Poly1305 for the Xtensa LX6). The
# Xtensa assembly kernel cannot run here; the library is built twice:
#   fastaead_host_ref     the portable C block function
#   fastaead_host_mirror  the C mirror of the kernel: the same double-round
#                         source (fa_chacha_dr.inc) with every instruction as
#                         a C statement, and the kernel's block set-up and
#                         final addition step by step
# Both are checked against RFC 8439 and against libsodium and noise-c as the
# firmware builds them (ESPHome's forks, from managed_components: configure
# the firmware once first); without them the group is skipped.

set(FA_DIR "${FIRMWARE_COMPONENTS_DIR}/fastaead")
set(FA_MC "${FIRMWARE_ROOT}/managed_components")
if(NOT EXISTS "${FA_MC}/esphome__libsodium/CMakeLists.txt" OR
   NOT EXISTS "${FA_MC}/esphome__noise-c/CMakeLists.txt")
    host_test_left_out("group fastaead"
        "no libsodium or noise-c in ${FA_MC} (configure the firmware once)")
    return()
endif()

if(NOT TARGET sodium)
    add_subdirectory("${FA_MC}/esphome__libsodium" "${CMAKE_BINARY_DIR}/fa_libsodium" EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET noise_c)
    add_subdirectory("${FA_MC}/esphome__noise-c" "${CMAKE_BINARY_DIR}/fa_noise_c" EXCLUDE_FROM_ALL)
endif()

foreach(variant ref mirror)
    add_library(fastaead_host_${variant} STATIC
        "${FA_DIR}/fa_chacha.c"
        "${FA_DIR}/fa_poly1305.c"
        "${FA_DIR}/fa_aead.c"
        "${FA_DIR}/fa_selftest.c"
        "${FA_DIR}/fa_noise.c")
    target_include_directories(fastaead_host_${variant}
        PUBLIC "${FA_DIR}/include" "${FA_DIR}"
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/shim")
    target_link_libraries(fastaead_host_${variant} PUBLIC noise_c sodium)
    target_compile_definitions(fastaead_host_${variant} PRIVATE FA_SELFTEST_SODIUM=1)
    target_compile_options(fastaead_host_${variant} PRIVATE -Wall -Wextra -Werror -O2)

    add_executable(test_fastaead_${variant} test_fastaead.c)
    target_link_libraries(test_fastaead_${variant} PRIVATE fastaead_host_${variant}
        "-Wl,--wrap=noise_handshakestate_split")
    target_compile_definitions(test_fastaead_${variant} PRIVATE FA_TEST_NOISE=1)
    target_compile_options(test_fastaead_${variant} PRIVATE -Wall -Wextra -Werror)
    foreach(t selftest mirror_vs_ref guard poly_edges poly_rfc_a3 poly_limb_max aead_separate aead_incremental
            noise_diff noise_split noise_nonce_high noise_rekey)
        add_test(NAME fastaead.${variant}.${t} COMMAND test_fastaead_${variant} ${t})
    endforeach()
endforeach()
target_compile_definitions(fastaead_host_mirror PRIVATE FA_HOST_MIRROR=1)

# The assembly kernel itself, executed on a small instruction-set simulator
# (xtensa_kernel_sim.py) when the ESP-IDF Xtensa toolchain is on PATH
# (". $IDF_PATH/export.sh" before configuring); skipped otherwise.
find_program(FA_XT_GCC xtensa-esp32-elf-gcc)
find_program(FA_XT_LD xtensa-esp32-elf-ld)
find_program(FA_XT_OBJDUMP xtensa-esp32-elf-objdump)
find_package(Python3 COMPONENTS Interpreter)
if(FA_XT_GCC AND FA_XT_LD AND FA_XT_OBJDUMP AND Python3_FOUND)
    add_test(NAME fastaead.xtensa_kernel_sim
        COMMAND ${CMAKE_COMMAND}
            -DGCC=${FA_XT_GCC} -DLD=${FA_XT_LD} -DOBJDUMP=${FA_XT_OBJDUMP}
            -DPYTHON=${Python3_EXECUTABLE} -DSRC_DIR=${FA_DIR}
            -DSIM=${CMAKE_CURRENT_SOURCE_DIR}/xtensa_kernel_sim.py
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/xtensa_sim
            -P ${CMAKE_CURRENT_SOURCE_DIR}/run_xtensa_sim.cmake)
else()
    host_test_left_out("fastaead.xtensa_kernel_sim" "no Xtensa toolchain or Python 3 on PATH")
endif()
