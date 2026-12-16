# Sendspin player on sendspin-cpp, behind the C façade in
# include/sendspin_player.h; see README.md. The library and mDNS come from
# the component registry (idf_component.yml); the library's roles are chosen
# in sdkconfig (SENDSPIN_ENABLE_*).

set(srcs "sendspin_player.cpp" "ss_client.cpp" "ss_console.cpp" "ss_rate.c" "ss_threads.c" "ss_decmem.c" "ss_decmem_hooks.cpp" "ss_wsrecv.c")

idf_component_register(
    SRCS
        ${srcs}
    INCLUDE_DIRS
        "include"
    REQUIRES
        audio_pipe
        bt_source
    PRIV_REQUIRES
        config
        fastaead
        esp_http_server
        esp_netif
        esp_wifi
        esp_timer
        flac_stream
        heap
        log
        lwip
        nvs_flash
        freertos
        pthread
        esp_system
    LDFRAGMENTS
        "mdns_extram.lf")

# sendspin-cpp 0.10.0 initialises esp_http_server's httpd_uri_t field by
# field; the ESP-IDF this project is pinned to has a newer last member
# (ws_control_handler) that it leaves out. Left out means zero, which keeps
# esp_http_server's own handling of control frames, but -Wextra turns the
# omission into an error.
idf_component_get_property(sendspin_lib sendspin__sendspin-cpp COMPONENT_LIB)
target_compile_options(${sendspin_lib} PRIVATE -Wno-error=missing-field-initializers)

# ss_threads.c: core and priority of the library's decode and protocol
# threads, applied by name when the library configures them, and the core
# of its WebSocket server task.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_pthread_set_cfg" "-Wl,--wrap=httpd_start")

# ss_decmem.c, ss_decmem_hooks.cpp: placement of the FLAC decoder's working
# memory. micro-flac allocates through FLAC_MALLOC / FLAC_FREE, redirected
# here; the library's output buffer is allocated through
# TransferBuffer::allocate() (only the player's decode buffer asks for
# PREFER_INTERNAL there), the stream's rate comes from the decoder's
# process_header(), and micro-flac's reset() (the library's reset of the
# decoder, when it goes idle and before each codec header) is where both
# buffers are given back; these three are wrapped. The
# hooks use the library's private headers (its role definitions are public,
# so the layout seen here is the library's own).
idf_component_get_property(flac_lib esphome__micro-flac COMPONENT_LIB)
target_compile_options(${flac_lib} PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/ss_decmem_alloc.h>")
target_compile_definitions(${flac_lib} PRIVATE "FLAC_MALLOC=ss_decmem_flac_malloc" "FLAC_FREE=ss_decmem_flac_free")
idf_component_get_property(sendspin_dir sendspin__sendspin-cpp COMPONENT_DIR)
idf_component_get_property(flac_dir esphome__micro-flac COMPONENT_DIR)
set_source_files_properties(ss_decmem_hooks.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${sendspin_dir}/src;${sendspin_dir}/src/esp;${flac_dir}/include")
# micro-flac's public definitions shape its decoder's layout; the hooks see the same.
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    "$<TARGET_PROPERTY:${flac_lib},INTERFACE_COMPILE_DEFINITIONS>")
foreach(f _ZN8sendspin14TransferBuffer8allocateEjNS_14MemoryLocationE
        _ZN8sendspin15SendspinDecoder14process_headerEPKhjNS_9ChunkTypeEPNS_15AudioStreamInfoE
        _ZN10micro_flac11FLACDecoder5resetEv)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
endforeach()

# ss_wsrecv.c: the WebSocket payload of binary frames is received and
# unmasked a word at a time (ss_ws_unmask.h); httpd_ws_recv_frame() is
# wrapped. It uses esp_http_server's private header.
idf_component_get_property(httpd_dir esp_http_server COMPONENT_DIR)
set_source_files_properties(ss_wsrecv.c PROPERTIES
    INCLUDE_DIRECTORIES "${httpd_dir}/src;${httpd_dir}/src/port/esp32")
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=httpd_ws_recv_frame")
