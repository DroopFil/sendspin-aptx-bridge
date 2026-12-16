# Sendspin player on sendspin-cpp, behind the C façade in
# include/sendspin_player.h; see README.md. The library and mDNS come from
# the component registry (idf_component.yml); the library's roles are chosen
# in sdkconfig (SENDSPIN_ENABLE_*).

set(srcs "sendspin_player.cpp" "ss_client.cpp" "ss_console.cpp" "ss_rate.c" "ss_threads.c" "ss_decmem.c" "ss_decmem_hooks.cpp" "ss_wsrecv.c")
if(CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS)
    # Time-sync counters: the pure tracker and its log tap (ss_sync.h).
    list(APPEND srcs "ss_sync_track.c" "ss_sync.c")
endif()
if(CONFIG_SENDSPIN_PLAYER_FLAC_STREAM)
    list(APPEND srcs "ss_flacdec.cpp")
    if(CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE)
        list(APPEND srcs "ss_sync_window.cpp" "ss_sync_bridge.cpp")
    endif()
endif()
if(CONFIG_SENDSPIN_PLAYER_TCP_PACING)
    list(APPEND srcs "ss_tcp_pace.c")
endif()
if(CONFIG_SENDSPIN_PLAYER_CLOCK_GATE)
    list(APPEND srcs "ss_clock_gate.cpp")
endif()
if(CONFIG_SENDSPIN_PLAYER_LEAD)
    # Audio lead (ss_lead.h); its offset hook is in sync_override/sync_task.cpp.
    list(APPEND srcs "ss_lead.cpp")
endif()
if(CONFIG_SENDSPIN_PLAYER_TIME_WINDOW)
    list(APPEND srcs "ss_time_window.cpp")
endif()
if(CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY)
    # Late-stream recovery (ss_late.h); its hook is in sync_override/sync_task.cpp.
    list(APPEND srcs "ss_late.cpp")
endif()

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

# ss_flacdec.cpp: FLAC frames decoded by the streaming decoder
# (components/flac_stream). micro-flac's FLACDecoder::decode() is wrapped,
# and its destructor, so that the streaming decoder's scratch goes with the
# library's decoder.
if(CONFIG_SENDSPIN_PLAYER_FLAC_STREAM)
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=_ZN10micro_flac11FLACDecoder6decodeEPKhjPhjRjS4_")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=_ZN10micro_flac11FLACDecoderD1Ev")
    idf_component_get_property(flac_dir esphome__micro-flac COMPONENT_DIR)
    set_source_files_properties(ss_flacdec.cpp PROPERTIES INCLUDE_DIRECTORIES "${flac_dir}/include")
endif()

if(CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE)
    # sync_override/sync_task.cpp replaces the library's src/sync_task.cpp in
    # the library's own target (same flags and private headers). It is a
    # modified copy of one exact version of that file: the build stops when
    # the library's copy or the header it implements differs, and the copy
    # has to be redone from the new original (the changes are marked
    # "bridge: windowed hand-off").
    idf_component_get_property(sendspin_dir_so sendspin__sendspin-cpp COMPONENT_DIR)
    set(_so_expected_cpp 08da67c086b14d2865fef0543dcd34ffdab85a831d8b9b9f9dc25a065aa6c199)
    set(_so_expected_h 618bd289a466c5180a81c6feb7908785c5125a6fb32eebd2beac661770da9f54)
    file(SHA256 "${sendspin_dir_so}/src/sync_task.cpp" _so_cpp)
    file(SHA256 "${sendspin_dir_so}/src/sync_task.h" _so_h)
    if(NOT _so_cpp STREQUAL _so_expected_cpp OR NOT _so_h STREQUAL _so_expected_h)
        message(FATAL_ERROR "CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE: the library's src/sync_task.cpp or "
                            "src/sync_task.h is not the one sync_override/sync_task.cpp was made from "
                            "(sendspin-cpp 0.10.0). Redo the copy from the new original, or turn the option off.")
    endif()
    get_target_property(_so_srcs ${sendspin_lib} SOURCES)
    list(FILTER _so_srcs EXCLUDE REGEX "/src/sync_task\\.cpp$")
    list(APPEND _so_srcs "${CMAKE_CURRENT_LIST_DIR}/sync_override/sync_task.cpp")
    set_property(TARGET ${sendspin_lib} PROPERTY SOURCES ${_so_srcs})
    target_include_directories(${sendspin_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
    # the copy calls into this component
    target_link_libraries(${sendspin_lib} PRIVATE ${COMPONENT_LIB})
    set_source_files_properties(ss_sync_window.cpp PROPERTIES INCLUDE_DIRECTORIES "${sendspin_dir_so}/src")
endif()

if(CONFIG_SENDSPIN_PLAYER_TCP_PACING)
    # ss_tcp_pace.c: pacing of the bridge's own TCP transmissions on the
    # audio connection. Each wrapped call crosses object files inside lwIP
    # (ip4_input -> tcp_input, tcp_input -> tcp_output, the socket layer ->
    # tcp_recved); ss_tcp_pace.c checks the lwIP version and the fields and
    # signatures it relies on at compile time.
    foreach(f tcp_input tcp_output tcp_recved)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
    endforeach()
    if(CONFIG_SENDSPIN_PLAYER_TCP_RX_NO_CHECKSUM)
        # tcp_input -> ip_chksum_pseudo crosses object files inside lwIP.
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=ip_chksum_pseudo")
    endif()
endif()

if(CONFIG_SENDSPIN_PLAYER_CLOCK_GATE)
    # ss_clock_gate.cpp: gate between the library's clock measurements and
    # its filter (called from time_burst.cpp), and slew of the conversion
    # playback uses (called from sync_task.cpp). It reads the filter through
    # the library's private header time_filter.h.
    foreach(f _ZN8sendspin18SendspinTimeFilter6updateExxx
            _ZNK8sendspin14SendspinClient15get_client_timeEx)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
    endforeach()
    idf_component_get_property(sendspin_dir_cg sendspin__sendspin-cpp COMPONENT_DIR)
    set_source_files_properties(ss_clock_gate.cpp PROPERTIES INCLUDE_DIRECTORIES "${sendspin_dir_cg}/src")
endif()

if(CONFIG_SENDSPIN_PLAYER_TIME_WINDOW)
    # ss_time_window.cpp: the time-sync burst opens at a Wi-Fi window's
    # opening while the coexistence policy's tick-tock runs (ss_time_window.h).
    # It reads the burst through the library's private header time_burst.h.
    foreach(f _ZN8sendspin17SendspinTimeBurst4loopEPNS_18SendspinConnectionExb
            _ZNK8sendspin17SendspinTimeBurst12ms_until_dueEx
            _ZN8sendspin18SendspinConnection17send_time_messageEv
            _ZN8sendspin17SendspinTimeBurst16on_time_responseEPNS_18SendspinConnectionERKNS_12TimeResponseE
            _ZN8sendspin21compute_time_exchangeERKNS_17ServerTimeMessageExxPxS3_)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
    endforeach()
    idf_component_get_property(sendspin_dir_tw sendspin__sendspin-cpp COMPONENT_DIR)
    set_source_files_properties(ss_time_window.cpp PROPERTIES INCLUDE_DIRECTORIES "${sendspin_dir_tw}/src")
endif()

if(CONFIG_SENDSPIN_PLAYER_LEAD)
    # ss_lead.cpp: the play time of each audio chunk the protocol task hands
    # to the sync task (player_role.cpp -> inbound_ring.cpp), read through
    # the library's private header inbound_ring.h; and the start lead the
    # player announces (player_role.cpp, called from client.cpp).
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=_ZN8sendspin15InboundConsumer12hand_messageERNS_14InboundMessageENS_17InboundItemFieldsEm"
        "-Wl,--wrap=_ZNK8sendspin10PlayerRole4Impl18build_state_fieldsERNS_18ClientStateMessageE")
    idf_component_get_property(sendspin_dir_ld sendspin__sendspin-cpp COMPONENT_DIR)
    set_source_files_properties(ss_lead.cpp PROPERTIES INCLUDE_DIRECTORIES "${sendspin_dir_ld}/src")
endif()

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
