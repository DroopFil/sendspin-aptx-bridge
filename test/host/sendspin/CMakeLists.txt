# Tests for components/sendspin_player: the parts that build without the
# Sendspin library and ESP-IDF (the rate-change sequence of the audio
# output, ss_rate.c).

add_library(ss_rate_host STATIC "${FIRMWARE_COMPONENTS_DIR}/sendspin_player/ss_rate.c")
target_include_directories(ss_rate_host PUBLIC "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(ss_rate_host PRIVATE ${HOST_COMPONENT_WARNINGS})

add_executable(test_ss_rate test_ss_rate.c)
target_link_libraries(test_ss_rate PRIVATE ss_rate_host)
target_compile_options(test_ss_rate PRIVATE ${HOST_COMPONENT_WARNINGS})

add_test(NAME sendspin.rate_change COMMAND test_ss_rate)
