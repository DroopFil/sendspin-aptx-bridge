# Tests for components/config: value parsing and formatting, and the
# settings store on an in-memory replacement for NVS (config_host in the
# top-level file). The console and Wi-Fi parts are target-only.

add_executable(test_config test_config.c)
target_link_libraries(test_config PRIVATE config_host)
target_compile_options(test_config PRIVATE -Wall -Wextra -Werror)
foreach(t bdaddr codec transport_values uint wifi_values names hostname quote
          defaults persist invalid_stored set_by_key secrets notify
          unchanged_no_write write_failure open_failure speaker factory_reset
          sendspin_settings bt_link_settings audio_format)
    add_test(NAME config.${t} COMMAND test_config ${t})
endforeach()

# The set-up access point rule (cfg_ap_rule.c, pure): when the access point
# starts, stops and returns.
add_executable(test_cfg_ap test_cfg_ap.c "${FIRMWARE_COMPONENTS_DIR}/config/cfg_ap_rule.c")
target_link_libraries(test_cfg_ap PRIVATE config_host)
target_compile_options(test_cfg_ap PRIVATE -Wall -Wextra -Werror)
foreach(t ap_new_module ap_join_fails ap_streaming ap_forced_and_names)
    add_test(NAME config.${t} COMMAND test_cfg_ap ${t})
endforeach()

# The station's channel pin (cfg_wifi_pin.c, pure): the candidate on the
# pinned channel and the fall-back to any channel.
add_executable(test_wifi_pin test_wifi_pin.c "${FIRMWARE_COMPONENTS_DIR}/config/cfg_wifi_pin.c")
target_include_directories(test_wifi_pin PRIVATE "${FIRMWARE_COMPONENTS_DIR}/config/include")
target_compile_options(test_wifi_pin PRIVATE -Wall -Wextra -Werror)
foreach(t pick fallback)
    add_test(NAME config.wifi_pin_${t} COMMAND test_wifi_pin ${t})
endforeach()

# Moving the station to another network as a trial (cfg_wifi_trial.h, pure),
# with a model of the store and of a power cut, and its interplay with the
# set-up access point rule (cfg_ap_rule.c).
add_executable(test_wifi_trial test_wifi_trial.c "${FIRMWARE_COMPONENTS_DIR}/config/cfg_ap_rule.c")
target_link_libraries(test_wifi_trial PRIVATE config_host)
target_compile_options(test_wifi_trial PRIVATE -Wall -Wextra -Werror)
foreach(t success wrong_password not_found timeout store_fails power_cut first_setup move_and_ap names)
    add_test(NAME config.wifi_trial_${t} COMMAND test_wifi_trial ${t})
endforeach()
