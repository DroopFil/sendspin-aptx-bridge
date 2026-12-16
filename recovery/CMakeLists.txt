# Recovery image: the second OTA slot (ota_1) of layout B (partitions.csv).
# The bootloader starts it when otadata selects it (the application asked
# for it), when the application did not confirm itself after an install
# (rollback), or when the application slot holds no valid image. It
# confirms itself at start, then serves its page on the stored network or
# on its own access point, with the serial console; an uploaded
# application is written with the stock update calls (main/rcv_update.c).
#
#   idf.py -B build-wrover build                 (from recovery/)
#   tools/flash.sh recovery/build-wrover         bootloader, table, recovery
#   OTA_KEY=... tools/ota.sh recovery <ip> build-wrover/aptx_recovery.bin   through the application
#   tools/flash.sh --recovery-only recovery/build-wrover
#
# Same board configuration as the firmware (tools/cmake/board.cmake) with
# recovery/sdkconfig.defaults.project on top, which keeps the image small.
# Overlays apply as in the firmware; recovery-no-ipv6 and recovery-no-wpa3
# make it smaller still (see sdkconfig.defaults.project).
cmake_minimum_required(VERSION 3.22)

set(BOARD_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
include("${BOARD_ROOT}/tools/cmake/board.cmake")
include("${BOARD_ROOT}/tools/cmake/log_level.cmake")

# Settings, console and Wi-Fi from the same sources as the firmware (with
# the heap low-point counter the console's status line reports); the shared
# OTA logic (image checks, the streaming update order, the access key).
set(EXTRA_COMPONENT_DIRS
    "${BOARD_ROOT}/components/config"
    "${BOARD_ROOT}/components/heap_low"
    "${BOARD_ROOT}/components/ota")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(aptx_recovery)
# "idf.py flash" would write recovery over the application (tools/cmake/board.cmake).
board_flash_guard()
# PSRAM is not needed: recovery must stay reachable on a board whose PSRAM
# failed.
board_check_config(PSRAM_OPTIONAL)
board_info_logs()
