# Tests for components/board_modem: the switch-off decision sequence
# (board_modem_seq.c), driven by a scripted modem. The GPIO and UART part is
# target-only.
#   silent                 no answer: two short probes and nothing else sent
#   switched_off           radio off before power down, then silence ends it
#   still_on, still_on_late  the checks stay bounded while the modem answers
#   error_replies          an ERROR counts as an answer; a refused radio-off
#                          does not stop the power-down
#   flaky_check            answers alternating with misses never count as off

add_executable(test_board_modem test_board_modem.c
    "${FIRMWARE_COMPONENTS_DIR}/board_modem/board_modem_seq.c")
target_include_directories(test_board_modem PRIVATE "${FIRMWARE_COMPONENTS_DIR}/board_modem/include")
target_compile_options(test_board_modem PRIVATE ${HOST_COMPONENT_WARNINGS})

foreach(t silent answers_second_probe switched_off still_on error_replies flaky_check names
        late_probe_finds_starting_modem other_rate never_answers still_on_late)
    add_test(NAME board_modem.${t} COMMAND test_board_modem ${t})
endforeach()
