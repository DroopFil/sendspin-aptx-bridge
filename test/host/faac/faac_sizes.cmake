# faac.mem_classes_32: class sizes in the target's layout. Compiles
# faac_sizes.c to assembly with the target compiler and reads the values.
#
#   cmake -DCC=<xtensa gcc> -DSRC=faac_sizes.c -DLIB=<patched tree> -DOUT=<file.s> -DDEFS=<definitions> -P faac_sizes.cmake

if(NOT CC OR NOT EXISTS "${CC}")
    message(STATUS "no target compiler: skipped")
    return()
endif()
set(defs)
foreach(d IN LISTS DEFS)
    list(APPEND defs "-D${d}")
endforeach()
execute_process(COMMAND "${CC}" -O2 -S -o "${OUT}" ${defs} -DFAAC_WHOLE_FRAMES=1
                        "-I${LIB}/include" "-I${LIB}/libfaac" "-I${LIB}/common" "${SRC}"
                RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "target compile failed: ${err}")
endif()
file(STRINGS "${OUT}" lines)
set(sym)
foreach(l IN LISTS lines)
    if(l MATCHES "^(faac_size_[a-z]+):")
        set(sym "${CMAKE_MATCH_1}")
    elseif(sym AND l MATCHES "\\.word[ \t]+([0-9]+)")
        set(${sym} ${CMAKE_MATCH_1})
        set(sym)
    endif()
endforeach()
foreach(v faac_size_handle faac_size_coderinfo faac_size_w faac_size_b faac_size_hot faac_size_spec faac_size_xform
          faac_size_code)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "${v} not found in ${OUT}")
    endif()
endforeach()
message(STATUS "target layout: handle ${faac_size_handle}, CoderInfo ${faac_size_coderinfo} per channel")
message(STATUS "target layout: W ${faac_size_w} octets, B ${faac_size_b} octets (8192 of it output scratch)")
message(STATUS "target layout: W hot set ${faac_size_hot}, spectrum ${faac_size_spec}, transform ${faac_size_xform}, "
               "codewords ${faac_size_code} octets")
