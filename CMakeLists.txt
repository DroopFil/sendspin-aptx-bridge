# ESP32 aptX bridge firmware (target esp32, a board with PSRAM).
#
# Configuration: sdkconfig.defaults is the product; overlays add a product
# variant or development parts (tools/cmake/board.cmake, tools/README.md):
#   idf.py -B build-wrover build                          revision 3 module
#   idf.py -B build-lilygo-wrover -DOVERLAY=lilygo build  LilyGO T-A7670
#   idf.py -B build-rev1-wrover -DOVERLAY=rev1 build      revision 1 chip
cmake_minimum_required(VERSION 3.22)

set(BOARD_ROOT "${CMAKE_CURRENT_LIST_DIR}")
include("${CMAKE_CURRENT_LIST_DIR}/tools/cmake/board.cmake")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(aptx_bridge)
board_check_config()
board_static_ram_budgets()
board_wrap_checks()
board_fragment_check()
# Images are placed by tools/flash.sh; "idf.py flash" would write a blank
# otadata (tools/cmake/board.cmake).
board_flash_guard()
