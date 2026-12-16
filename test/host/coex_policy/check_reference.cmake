# Runs coex_replay on a recorded or generated input and compares its output,
# the controller's decision per second, with the reference stored in
# reference/ (written by the code before a change that must not change a
# decision).
#   REPLAY     the coex_replay binary
#   INPUT      a recorded input (reference/<name>.in); EXPECT: its output
# or
#   PYTHON, GEN, SEED, SECONDS
#              the generated input (reference/gen_input.py SEED SECONDS);
#              EXPECT: the output of `coex_replay --changes` (the seconds
#              with a rule or an action, and every event), EXPECT_SHA: the
#              SHA-256 of the whole output
#   OUT_DIR    where the outputs of this run are written for a diff

function(run_replay input args out_var)
    execute_process(COMMAND "${REPLAY}" ${args} INPUT_FILE "${input}"
                    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "coex_replay failed (${rc}): ${err}")
    endif()
    set(${out_var} "${out}" PARENT_SCOPE)
endfunction()

function(compare name got expect_file)
    file(READ "${expect_file}" want)
    if(NOT got STREQUAL want)
        file(WRITE "${OUT_DIR}/${name}" "${got}")
        message(FATAL_ERROR "decisions differ from ${expect_file}; this run: ${OUT_DIR}/${name}\n"
                            "diff -u ${expect_file} ${OUT_DIR}/${name}")
    endif()
endfunction()

file(MAKE_DIRECTORY "${OUT_DIR}")
if(DEFINED INPUT)
    get_filename_component(name "${INPUT}" NAME_WE)
    run_replay("${INPUT}" "" out)
    compare("${name}.out" "${out}" "${EXPECT}")
else()
    set(input "${OUT_DIR}/gen${SEED}.in")
    execute_process(COMMAND "${PYTHON}" -B "${GEN}" ${SEED} ${SECONDS}
                    OUTPUT_FILE "${input}" RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "gen_input.py failed: ${rc}")
    endif()
    run_replay("${input}" "--changes" changes)
    compare("gen${SEED}.changes" "${changes}" "${EXPECT}")
    run_replay("${input}" "" full)
    string(SHA256 sha "${full}")
    file(READ "${EXPECT_SHA}" want_sha)
    string(STRIP "${want_sha}" want_sha)
    if(NOT sha STREQUAL want_sha)
        file(WRITE "${OUT_DIR}/gen${SEED}.out" "${full}")
        message(FATAL_ERROR "the per-second output differs from the reference (SHA-256 ${sha}, "
                            "stored ${want_sha}); this run: ${OUT_DIR}/gen${SEED}.out")
    endif()
endif()
