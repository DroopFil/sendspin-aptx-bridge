# The debugger-aware panic setting of a resolved configuration (included by
# board.cmake; host tested through tests/ocd_check.cmake).
#
# With CONFIG_ESP_DEBUG_OCDAWARE the panic handler halts the CPU in a
# breakpoint instead of restarting when it believes a debugger is attached.
# On the ESP32 that belief comes from a register that can read as set
# without any debugger, so a module that panics stays dead until it is
# power cycled. sdkconfig.defaults switches it off; a build directory whose
# sdkconfig was seeded before that, or edited by hand, still has it on and
# would build an image that never comes back from a panic. Such a build
# fails here with the way out; a build for work with a JTAG debugger passes
# -DBOARD_ALLOW_OCDAWARE=1.
#
#   board_check_ocdaware(<CONFIG_ESP_DEBUG_OCDAWARE value> <allow> <sdkconfig path>)
function(board_check_ocdaware value allow sdkconfig)
    if(value AND NOT allow)
        message(FATAL_ERROR
            "CONFIG_ESP_DEBUG_OCDAWARE is on in ${sdkconfig}: an image built from it halts instead of "
            "restarting after a panic. Regenerate the configuration (delete that sdkconfig and build again, "
            "so sdkconfig.defaults and the overlays apply), or pass -DBOARD_ALLOW_OCDAWARE=1 for a build "
            "that is used with a JTAG debugger.")
    endif()
    if(value)
        message(WARNING "CONFIG_ESP_DEBUG_OCDAWARE is on (BOARD_ALLOW_OCDAWARE): this image halts after a panic")
    else()
        message(STATUS "CONFIG_ESP_DEBUG_OCDAWARE off: a panic restarts the module")
    endif()
endfunction()
