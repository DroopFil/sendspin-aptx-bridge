# Tests for components/netcon: the line assembler, the ring of log lines,
# the log filter and tap (netcon_text.c). Sockets, the stdout hook and the
# task are target-only.

add_executable(test_netcon test_netcon.c
    "${FIRMWARE_COMPONENTS_DIR}/netcon/netcon_text.c")
target_include_directories(test_netcon PRIVATE "${FIRMWARE_COMPONENTS_DIR}/netcon")
target_compile_options(test_netcon PRIVATE ${HOST_COMPONENT_WARNINGS})

foreach(t line_endings line_telnet line_too_long ring_wrap ring_drops filter tap crlf)
    add_test(NAME netcon.${t} COMMAND test_netcon ${t})
endforeach()
