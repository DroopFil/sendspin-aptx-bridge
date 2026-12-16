# Assembles fa_chacha_xtensa.S with the ESP-IDF toolchain, links it at a
# fixed address, and runs it on xtensa_kernel_sim.py. Variables: GCC, LD,
# OBJDUMP, PYTHON, SRC_DIR (components/fastaead), SIM, WORK.
file(MAKE_DIRECTORY "${WORK}")
file(WRITE "${WORK}/sdkconfig.h" "/* empty: no PSRAM cache workaround */\n")
foreach(step
        "${GCC};-c;-I${WORK};-I${SRC_DIR};${SRC_DIR}/fa_chacha_xtensa.S;-o;${WORK}/k.o"
        "${LD};-Ttext=0x40080000;-e;fa_chacha20_blocks_xtensa;${WORK}/k.o;-o;${WORK}/k.elf")
    execute_process(COMMAND ${step} RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "failed: ${step}")
    endif()
endforeach()
execute_process(COMMAND "${OBJDUMP}" -d "${WORK}/k.elf" OUTPUT_FILE "${WORK}/k.dis" RESULT_VARIABLE rc1)
execute_process(COMMAND "${OBJDUMP}" -s "${WORK}/k.elf" OUTPUT_FILE "${WORK}/k.dump" RESULT_VARIABLE rc2)
if(NOT rc1 EQUAL 0 OR NOT rc2 EQUAL 0)
    message(FATAL_ERROR "objdump failed")
endif()
execute_process(COMMAND "${PYTHON}" -I "${SIM}" "${WORK}/k.dis" "${WORK}/k.dump" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "the Xtensa kernel failed on the simulator")
endif()

# Where the external RAM cache workaround is on, the kernel assembles only
# with CONFIG_FASTAEAD_XTENSA_REV1 (it runs under fa_chacha_guard.h there),
# and must be the same code.
file(MAKE_DIRECTORY "${WORK}/rev1")
file(WRITE "${WORK}/rev1/sdkconfig.h"
     "#define CONFIG_SPIRAM_CACHE_WORKAROUND 1\n#define CONFIG_FASTAEAD_XTENSA_REV1 1\n")
execute_process(COMMAND "${GCC}" -c -I${WORK}/rev1 -I${SRC_DIR} ${SRC_DIR}/fa_chacha_xtensa.S -o ${WORK}/rev1/k.o
                RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "the kernel does not assemble with CONFIG_FASTAEAD_XTENSA_REV1")
endif()
execute_process(COMMAND "${OBJDUMP}" -d "${WORK}/k.o" OUTPUT_VARIABLE d0)
execute_process(COMMAND "${OBJDUMP}" -d "${WORK}/rev1/k.o" OUTPUT_VARIABLE d1)
# (without the line that names the file)
string(REGEX REPLACE "[^\n]*file format[^\n]*" "" d0 "${d0}")
string(REGEX REPLACE "[^\n]*file format[^\n]*" "" d1 "${d1}")
if(NOT d0 STREQUAL d1)
    message(FATAL_ERROR "the kernel differs with CONFIG_FASTAEAD_XTENSA_REV1")
endif()
