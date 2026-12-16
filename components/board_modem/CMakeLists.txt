# Board option that keeps an on-board cellular modem switched off; see
# include/board_modem.h. board_modem_seq.c (the decision sequence) is also
# built by the host tests (test/host/board_modem). Without the board option
# board_modem_start() does nothing.
idf_component_register(
    SRCS "board_modem_seq.c" "board_modem.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES
        esp_driver_gpio
        esp_driver_uart
        esp_timer
        freertos
        log)
