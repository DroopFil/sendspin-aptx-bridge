# Tests for the Python scripts in tools/ (plain Python 3, no ESP-IDF).
#   tools.static_ram        tools/static_ram.py: the static internal RAM of
#                           an archive from a canned link map, and the
#                           budget's exit status
#   tools.coex_replay       tools/coex_replay.py: parsing and conversion of
#                           canned diag captures, and the summary of one run
#                           through the host binary coex_replay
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
foreach(t static_ram wrap_check fragment_check overlay_check)
    add_test(NAME tools.${t}
             COMMAND Python3::Interpreter -B -m unittest -v test_${t}
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endforeach()

add_test(NAME tools.coex_replay
         COMMAND Python3::Interpreter -B -m unittest -v test_coex_replay
         WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(tools.coex_replay PROPERTIES ENVIRONMENT "COEX_REPLAY=$<TARGET_FILE:coex_replay>")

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
