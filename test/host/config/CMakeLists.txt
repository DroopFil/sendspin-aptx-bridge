# Tests for components/config: value parsing and formatting, and the
# settings store on an in-memory replacement for NVS (config_host in the
# top-level file). The console and Wi-Fi parts are target-only.
#   bdaddr ... quote       parsing, validation and formatting of values
#                          (addresses, codec and transport names, ranges,
#                          SSID and password rules, names from the MAC,
#                          quoting for console output)
#   defaults ... the rest  the store: defaults, values surviving a simulated
#                          restart, bad stored data falling back to defaults,
#                          the console's text interface, secrets never in
#                          formatted output, change listeners, no write for
#                          an unchanged value, storage errors leaving the
#                          cache unchanged
#   stored_golden          the stored names and encodings of every setting
#                          (written by the typed setters, read back by
#                          cfg_init), the erase rules, the key list and the
#                          text interface's answer for every key
#   known_list ...         the list of known speakers (cfg_known.h): add,
#                          order, eviction, migration of the target, the
#                          stored form and its load and store
#   table_rows             each row of the settings table (cfg_table.def)
#                          against the text interface: order, default,
#                          accepted words and bounds, message

add_executable(test_config test_config.c)
target_link_libraries(test_config PRIVATE config_host)
target_compile_options(test_config PRIVATE -Wall -Wextra -Werror)

foreach(t bdaddr codec transport_values uint wifi_values names hostname quote
          defaults persist invalid_stored set_by_key secrets notify
          unchanged_no_write write_failure open_failure speaker factory_reset
          sendspin_settings bt_link_settings audio_format ldac_settings
          coex_setting rate_settings netcon_port ota_port ap_settings sbc_setting wifi_ch consoles console_plan
          stored_golden table_rows known_list known_migrate known_stored)
    add_test(NAME config.${t} COMMAND test_config ${t})
endforeach()

# The settings component does not depend on the codecs: the LDAC settings
# exist in every image, and an image without LDAC must still load them. The
# host library is the code of the firmware component, so a reference to a
# codec symbol shows up here.
add_test(NAME config.no_codec_symbols
    COMMAND "${CMAKE_COMMAND}" -DNM=${CMAKE_NM} -DLIB=$<TARGET_FILE:config_host>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/no_codec_symbols.cmake")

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
