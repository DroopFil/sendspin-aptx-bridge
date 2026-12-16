# Tests for components/ota/core: image checks (ota_image) and the
# confirmation, deliberate-restart and restart-loop rules (ota_health),
# built as ota_core_host in the top-level file. sha256.c is a plain SHA-256
# that stands in for the device's implementation behind ota_sha256_ops_t.
# image_bit_flips: one flipped bit anywhere in an image is never accepted.
# By hand, not a test case: "test_ota_image file <image.bin> [project]"
# checks an image that ESP-IDF built.

add_executable(test_ota_image test_ota_image.c sha256.c)
target_link_libraries(test_ota_image PRIVATE ota_core_host)
target_compile_options(test_ota_image PRIVATE -Wall -Wextra -Werror)

foreach(t sha256_vectors image_valid image_trailing_data image_truncated
          image_bad_magic image_bad_chip image_bad_segments
          image_segment_past_end image_bad_checksum image_no_hash
          image_bad_hash image_wrong_project image_too_large image_no_desc
          image_desc_bad_magic image_desc_no_confirm image_text_fields
          image_bit_flips image_chip_rev image_err_names)
    add_test(NAME ota.${t} COMMAND test_ota_image ${t})
endforeach()

add_executable(test_ota_health test_ota_health.c)
target_link_libraries(test_ota_health PRIVATE ota_core_host)
target_compile_options(test_ota_health PRIVATE -Wall -Wextra -Werror)

foreach(t health_step_table health_step_timeline health_restart_table bootloop)
    add_test(NAME ota.${t} COMMAND test_ota_health ${t})
endforeach()

# Image builder for the tests (img_build.c), and the units: access key and
# form fields, the application's decisions, recovery's start rule.
add_library(ota_img_build STATIC img_build.c sha256.c)
target_include_directories(ota_img_build PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(ota_img_build PUBLIC ota_core_host)
target_compile_options(ota_img_build PRIVATE -Wall -Wextra -Werror)

add_executable(test_ota_units test_ota_units.c)
target_link_libraries(test_ota_units PRIVATE rcv_core_host)
target_compile_options(test_ota_units PRIVATE -Wall -Wextra -Werror)

foreach(t access app_boot app_cmd probation rcv_start rcv_requested)
    add_test(NAME ota.${t} COMMAND test_ota_units ${t})
endforeach()

# The application's update port: request parser, gate, the recovery-image
# request and the delay after wrong keys (ota_trigger).
add_executable(test_ota_trigger test_ota_trigger.c)
target_link_libraries(test_ota_trigger PRIVATE ota_core_host)
target_compile_options(test_ota_trigger PRIVATE -Wall -Wextra -Werror)

foreach(t trigger_parse trigger_gate trigger_penalty trigger_image trigger_key_match trigger_fail_answer)
    add_test(NAME ota.${t} COMMAND test_ota_trigger ${t})
endforeach()

# Streaming update in both directions against a model of the bootloader and
# its otadata, with a power cut at every flash operation (ota_stream).
add_executable(test_ota_stream test_ota_stream.c)
target_link_libraries(test_ota_stream PRIVATE ota_core_host ota_img_build)
target_compile_options(test_ota_stream PRIVATE -Wall -Wextra -Werror)

foreach(t stream_start_states stream_refusals stream_app_update_cuts stream_recovery_update_cuts)
    add_test(NAME ota.${t} COMMAND test_ota_stream ${t})
endforeach()
