# Info lines of the project's own components in an image built with a
# lower log level (the recovery image: ESP-IDF and the libraries at warning,
# to keep it small). Include it, then call board_info_logs() after
# project():
#
#   include("${BOARD_ROOT}/tools/cmake/log_level.cmake")
#   ...
#   project(...)
#   board_info_logs()
#
# With a log ceiling below info (CONFIG_LOG_MAXIMUM_LEVEL, which follows
# CONFIG_LOG_DEFAULT_LEVEL) ESP-IDF and the libraries compile out their
# info lines. The components listed below keep theirs (the recovery
# image's boot line, network mode and address): they are compiled with an
# info ceiling, and the application raises the run-time level to info at
# start. With the ceiling at info or above it changes nothing.

# Components whose info lines stay when the log ceiling is lower.
set(BOARD_INFO_LOG_COMPONENTS
    main bt_source sendspin_player config speaker_ctl audio_pipe codec)

function(board_info_logs)
    if(NOT CONFIG_LOG_MAXIMUM_LEVEL LESS 3)
        return()
    endif()
    idf_build_get_property(built BUILD_COMPONENTS)
    foreach(c ${BOARD_INFO_LOG_COMPONENTS})
        if(c IN_LIST built)
            idf_component_get_property(lib ${c} COMPONENT_LIB)
            get_target_property(type ${lib} TYPE)
            if(NOT type STREQUAL "INTERFACE_LIBRARY")
                target_compile_definitions(${lib} PRIVATE LOG_LOCAL_LEVEL=3)  # ESP_LOG_INFO, as a number for #if
            endif()
        endif()
    endforeach()
endfunction()
