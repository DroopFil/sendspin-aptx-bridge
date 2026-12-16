# ldac.port_notices: every port file derived from the vendored library
# opens with the same notice: its origin in libldac, the library's licence,
# and that it is modified. The patched copies the build makes carry a line
# of their own from the patch (patches/).
#   cmake -DPORT_DIR=<components/ldac/port> -DFILES=a.h,b.h,... -P check_port_notices.cmake
string(REPLACE "," ";" FILES "${FILES}")
set(head "/*\n * Derived from libldac (components/ldac/libldac, Sony Corporation, Apache\n * License 2.0, see libldac/LICENSE and libldac/NOTICE): src/")
foreach(f IN LISTS FILES)
    file(READ "${PORT_DIR}/${f}" text LIMIT 400)
    string(FIND "${text}" "${head}" at)
    string(FIND "${text}" ".\n * Modified for this project.\n */\n" end)
    if(NOT at EQUAL 0 OR end LESS 0)
        message(FATAL_ERROR "${f}: does not open with the libldac origin notice")
    endif()
endforeach()
message(STATUS "notice in ${FILES}")
