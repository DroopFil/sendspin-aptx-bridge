# tools.ocd_*: board_check_ocdaware() (tools/cmake/board_ocd.cmake) on a
# resolved configuration value.
#   cmake -DBOARD_OCD=<file> -DVALUE=<y or empty> -DALLOW=<0|1> -P ocd_check.cmake
include("${BOARD_OCD}")
board_check_ocdaware("${VALUE}" "${ALLOW}" "test-sdkconfig")
