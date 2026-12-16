# PCM ring between the Sendspin output callback and the A2DP stream task; see
# include/audio_pipe.h. port/audio_pipe_port_posix.c is for the host tests only.

idf_component_register(
    SRCS
        "audio_pipe.c"
        "port/audio_pipe_port_freertos.c"
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "port"
    PRIV_REQUIRES
        freertos
        heap
        esp_timer)

if(CONFIG_AUDIO_PIPE_LOW_WATER)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE AUDIO_PIPE_LOW_WATER=1)
endif()
