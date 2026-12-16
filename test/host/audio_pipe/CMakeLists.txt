# Tests for components/audio_pipe (host build with the POSIX platform layer).
#   wrap, partial, blocking, flush, underrun  ring arithmetic and blocking
#   stress, stress_flush   writer and reader threads; order and accounting
#   gain, gain24, unity    ramps and mute; no overflow at full scale, bit
#                          transparency at unity gain
#   fmt24, convert         the 24-bit pipe: conversions from 16-bit and
#                          packed 24-bit input, 24 -> 16 rounding
#   low_water              lowest fill after a read while audio flows,
#                          read-and-reset, underrun, end of stream, flush

add_executable(test_audio_pipe test_audio_pipe.c)
target_link_libraries(test_audio_pipe PRIVATE audio_pipe_host)
target_compile_options(test_audio_pipe PRIVATE -Wall -Wextra -Werror)

foreach(t wrap partial blocking flush underrun stress stress_flush gain unity fmt24 convert gain24 low_water ramp_rate retune)
    add_test(NAME audio_pipe.${t} COMMAND test_audio_pipe ${t})
    set_tests_properties(audio_pipe.${t} PROPERTIES TIMEOUT 120)
endforeach()

# Frame counters brought back every few thousand frames (AUDIO_PIPE_POS_LIMIT):
# order and accounting must hold across that step, with a concurrent reader.
add_executable(test_audio_pipe_rebase test_audio_pipe.c)
target_link_libraries(test_audio_pipe_rebase PRIVATE audio_pipe_host_rebase)
target_compile_options(test_audio_pipe_rebase PRIVATE -Wall -Wextra -Werror)

# Without the low-water mark (CONFIG_AUDIO_PIPE_LOW_WATER off): low_water
# checks that the call reports nothing.
foreach(t wrap partial flush underrun stress stress_flush fmt24 convert low_water retune)
    add_test(NAME audio_pipe.rebase_${t} COMMAND test_audio_pipe_rebase ${t})
    set_tests_properties(audio_pipe.rebase_${t} PROPERTIES TIMEOUT 120)
endforeach()

# Conversion timing of the writer (informative, never fails on time).
add_test(NAME audio_pipe.bench_convert COMMAND test_audio_pipe bench_convert)
set_tests_properties(audio_pipe.bench_convert PROPERTIES LABELS bench TIMEOUT 120)
