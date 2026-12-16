# The last panic's cause and backtrace kept across the restart it causes
# (panic_note.c), and the lock-up watch that turns a silent hang into such
# a panic (panic_watch.c); include/panic_note.h.
idf_component_register(
    SRCS "panic_note.c" "panic_watch.c" "core/net_watch.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "core"
    PRIV_REQUIRES esp_system esp_hw_support esp_timer freertos lwip xtensa config console esp_wifi esp_netif)
# Every panic goes through esp_panic_handler(); the wrapper notes it first.
# The network watch counts the station's received frames and failed
# transmissions where the Wi-Fi glue hands them over (panic_watch.c).
# Each wrapper is also named undefined (-u): a --wrap redirects every call
# to __wrap_<name>, and an application that calls nothing else of this
# component would otherwise leave the object holding the wrapper out of
# the link and fail on the undefined wrapper.
foreach(fn esp_panic_handler esp_netif_receive esp_wifi_internal_tx esp_wifi_internal_tx_by_ref)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${fn}" "-Wl,-u,__wrap_${fn}")
endforeach()
