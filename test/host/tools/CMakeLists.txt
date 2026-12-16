# Tests for the Python scripts in tools/ (plain Python 3, no ESP-IDF).
#   tools.size_report       tools/size_report.py: sdkconfig parsing, the slot
#                           ceiling, the report on build directories made of
#                           canned esp_idf_size output.
#   tools.stats_summary     tools/stats_summary.py: idle, counter increases,
#                           latemax and heap from canned console captures,
#                           warm-up cut, restarts, side-by-side output.
#   tools.static_ram        tools/static_ram.py: the static internal RAM of
#                           an archive from a canned link map, and the
#                           budget's exit status
#   tools.coex_replay       tools/coex_replay.py: parsing and conversion of
#                           canned diag captures, and the summary of one run
#                           through the host binary coex_replay
#   tools.image_desc        tools/image_desc.py on images crafted in Python
#   tools.image_desc_cross  the same script on the images test/host/ota's
#                           test_ota_image writes, so the C image checks and
#                           the script agree on the layout
#   tools.layout            tools/layout.py on partition tables of the
#                           single-factory layout, layout B and two others;
#                           partitions.csv is layout B
#   tools.flash_plan        tools/flash_plan.py and tools/flash.sh --dry-run:
#                           which images are written where in each mode, on
#                           faked build directories
#   tools.factory_image     tools/factory_image.py: the one-file image of a new
#                           module, every region where the table puts it
#   tools.wrap_check        tools/wrap_check.py: uses of a wrapped symbol in
#                           canned disassembly, through the wrapper or not
#   tools.fragment_check    tools/fragment_check.py: linker fragment entries
#                           against a canned link map (moved function,
#                           renamed object, inlined section, conditions)
#   tools.overlay_check     tools/overlay_check.py: overlay lines that do not
#                           hold in a resolved sdkconfig (overridden values,
#                           unmet dependencies), symbols of other projects
#                           skipped

find_package(Python3 REQUIRED COMPONENTS Interpreter)

foreach(t size_report stats_summary static_ram layout flash_plan factory_image wrap_check fragment_check overlay_check)
    add_test(NAME tools.${t}
             COMMAND Python3::Interpreter -B -m unittest -v test_${t}
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endforeach()

add_test(NAME tools.coex_replay
         COMMAND Python3::Interpreter -B -m unittest -v test_coex_replay
         WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(tools.coex_replay PROPERTIES ENVIRONMENT "COEX_REPLAY=$<TARGET_FILE:coex_replay>")

set(IMAGE_DESC_TEST "${CMAKE_CURRENT_SOURCE_DIR}/test_image_desc.py")
set(CRAFTED_DIR "${CMAKE_CURRENT_BINARY_DIR}/crafted")

add_test(NAME tools.image_desc
         COMMAND "${Python3_EXECUTABLE}" "${IMAGE_DESC_TEST}" -v)
set_tests_properties(tools.image_desc PROPERTIES ENVIRONMENT "OTA_CRAFTED_IMAGES=")

file(MAKE_DIRECTORY "${CRAFTED_DIR}")
add_test(NAME tools.write_crafted_images
         COMMAND test_ota_image write "${CRAFTED_DIR}")
set_tests_properties(tools.write_crafted_images PROPERTIES FIXTURES_SETUP ota_crafted_images)

add_test(NAME tools.image_desc_cross
         COMMAND "${Python3_EXECUTABLE}" "${IMAGE_DESC_TEST}" -v CrossCheckTest)
set_tests_properties(tools.image_desc_cross PROPERTIES
    FIXTURES_REQUIRED ota_crafted_images
    ENVIRONMENT "OTA_CRAFTED_IMAGES=${CRAFTED_DIR}")

# tools.ocd_*: the build stops on a configuration whose panic handler halts
# (tools/cmake/board_ocd.cmake), unless a debugger build allows it.
set(_ocd "${CMAKE_CURRENT_SOURCE_DIR}/../../../tools/cmake/board_ocd.cmake")
add_test(NAME tools.ocd_off COMMAND ${CMAKE_COMMAND} "-DBOARD_OCD=${_ocd}" -DVALUE= -DALLOW=0
         -P "${CMAKE_CURRENT_SOURCE_DIR}/ocd_check.cmake")
add_test(NAME tools.ocd_on_fails COMMAND ${CMAKE_COMMAND} "-DBOARD_OCD=${_ocd}" -DVALUE=y -DALLOW=0
         -P "${CMAKE_CURRENT_SOURCE_DIR}/ocd_check.cmake")
set_tests_properties(tools.ocd_on_fails PROPERTIES WILL_FAIL TRUE)
add_test(NAME tools.ocd_on_allowed COMMAND ${CMAKE_COMMAND} "-DBOARD_OCD=${_ocd}" -DVALUE=y -DALLOW=1
         -P "${CMAKE_CURRENT_SOURCE_DIR}/ocd_check.cmake")
