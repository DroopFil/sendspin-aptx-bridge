# Tests for the Python scripts in tools/ (plain Python 3, no ESP-IDF).
#   tools.static_ram        tools/static_ram.py: the static internal RAM of
#                           an archive from a canned link map, and the
#                           budget's exit status
#   tools.wrap_check        tools/wrap_check.py: uses of a wrapped symbol in
#                           canned disassembly, through the wrapper or not
#   tools.fragment_check    tools/fragment_check.py: linker fragment entries
#                           against a canned link map (moved function,
#                           renamed object, inlined section, conditions)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
foreach(t static_ram wrap_check fragment_check)
    add_test(NAME tools.${t}
             COMMAND Python3::Interpreter -B -m unittest -v test_${t}
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endforeach()
