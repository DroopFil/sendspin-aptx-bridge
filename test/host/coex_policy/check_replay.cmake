# Runs coex_replay on INPUT and checks the actions of the smoke trace:
# the own table installed after settle, kept through the underruns (the
# decision holds for the stream), and removed at the stream's stop.
execute_process(COMMAND "${REPLAY}" INPUT_FILE "${INPUT}"
                OUTPUT_VARIABLE out RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "coex_replay failed: ${rc}")
endif()
foreach(want "acts=install:3/13,level:0(-)" "st=window tbl=3/13 lvl=0 wifi=failing bt=ok sat=0 lossy=0 rule=- acts=-"
             "ev=stop st=idle acts=remove")
    string(FIND "${out}" "${want}" pos)
    if(pos EQUAL -1)
        message(FATAL_ERROR "replay output lacks \"${want}\":\n${out}")
    endif()
endforeach()
