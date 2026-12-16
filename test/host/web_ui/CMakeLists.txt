# Tests for components/web_ui/core: the JSON document of the status page
# (with truncation at every buffer size) and the parsing and checking of a
# setting change (web_json.c). The HTTP handlers and the collection of the
# figures are target-only. The settings' value names come from cfg_values.c
# (config_host).

add_executable(test_web_ui test_web_ui.c
    "${FIRMWARE_COMPONENTS_DIR}/web_ui/core/web_json.c")
target_include_directories(test_web_ui PRIVATE "${FIRMWARE_COMPONENTS_DIR}/web_ui/core"
    "${FIRMWARE_COMPONENTS_DIR}/bt_source/include")
target_link_libraries(test_web_ui PRIVATE config_host)
target_compile_options(test_web_ui PRIVATE ${HOST_COMPONENT_WARNINGS})

foreach(t state_full state_truncation str_escape parse_ok parse_bad content_type)
    add_test(NAME web_ui.${t} COMMAND test_web_ui ${t})
endforeach()

# The hand-over of a setting change to the application task (web_job.h,
# header only); the handler and the semaphore are target-only.
add_executable(test_web_job test_web_job.c)
target_include_directories(test_web_job PRIVATE "${FIRMWARE_COMPONENTS_DIR}/web_ui/core")
target_compile_options(test_web_job PRIVATE ${HOST_COMPONENT_WARNINGS})
foreach(t normal late_result finish_wrong_seq post_fails deadline_race)
    add_test(NAME web_ui.job_${t} COMMAND test_web_job ${t})
endforeach()

# The pairing and codec document, the device search document, the list of
# known speakers and the search and choose requests (web_json.c; the search
# list is bt_disc_list.h).
add_executable(test_web_speaker test_web_speaker.c
    "${FIRMWARE_COMPONENTS_DIR}/web_ui/core/web_json.c")
target_include_directories(test_web_speaker PRIVATE "${FIRMWARE_COMPONENTS_DIR}/web_ui/core"
    "${FIRMWARE_COMPONENTS_DIR}/bt_source/include")
target_link_libraries(test_web_speaker PRIVATE config_host)
target_compile_options(test_web_speaker PRIVATE ${HOST_COMPONENT_WARNINGS})
foreach(t speaker_full speaker_unknown speaker_truncation codec_why search_doc search_many parse_search parse_choose
        known_doc known_truncation)
    add_test(NAME web_ui.${t} COMMAND test_web_speaker ${t})
endforeach()

# The speaker's own settings (GET and POST /api/speaker/ctl, web_json.c):
# the document for two differently shaped descriptions, its truncation, the
# image without speaker control, and a write checked against the description.
add_executable(test_web_spkctl test_web_spkctl.c
    "${FIRMWARE_COMPONENTS_DIR}/web_ui/core/web_json.c")
target_include_directories(test_web_spkctl PRIVATE "${FIRMWARE_COMPONENTS_DIR}/web_ui/core"
    "${FIRMWARE_COMPONENTS_DIR}/bt_source/include")
target_link_libraries(test_web_spkctl PRIVATE config_host)
target_compile_options(test_web_spkctl PRIVATE ${HOST_COMPONENT_WARNINGS})
foreach(t doc_nine doc_five not_compiled truncation check parse_nine parse_five codec_mode)
    add_test(NAME web_ui.spkctl_${t} COMMAND test_web_spkctl ${t})
endforeach()

# The page's access check (the Basic password and the decision), the
# requests that carry secrets, the settings of the configuration part, and
# the configuration document, which must never hold a secret (web_json.c).
add_executable(test_web_config test_web_config.c
    "${FIRMWARE_COMPONENTS_DIR}/web_ui/core/web_json.c")
target_include_directories(test_web_config PRIVATE "${FIRMWARE_COMPONENTS_DIR}/web_ui/core"
    "${FIRMWARE_COMPONENTS_DIR}/bt_source/include")
target_link_libraries(test_web_config PRIVATE config_host)
target_compile_options(test_web_config PRIVATE ${HOST_COMPONENT_WARNINGS})
foreach(t auth basic parse_wifi parse_key parse_settings no_secrets config_doc)
    add_test(NAME web_ui.config_${t} COMMAND test_web_config ${t})
endforeach()
