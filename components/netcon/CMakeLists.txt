# Network console (development images only); see include/netcon.h.
# netcon_text.c (line assembler, ring, log filter) is also built by the host
# tests (test/host/netcon).
#
# Sources are compiled only with CONFIG_NETCON; requirements are listed
# unconditionally, since ESP-IDF resolves them before the configuration is
# known. Without the option the component adds nothing to the image and
# wraps nothing.

set(srcs)
if(CONFIG_NETCON)
    list(APPEND srcs "netcon_text.c" "netcon.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES
        config
        console
        freertos
        heap
        log
        lwip)

if(CONFIG_NETCON)
    # The serial console's REPL task and the network task both call
    # esp_console_run(); the wrapper serialises them (netcon.c).
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_console_run")
endif()
