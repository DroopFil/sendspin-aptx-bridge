# Sampling profiler (diagnostic, CONFIG_SPROF_SAMPLER); compiles nothing
# when the option is off.
set(srcs)
if(CONFIG_SPROF_SAMPLER)
    set(srcs "sprof.c")
endif()
idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_gptimer esp_hw_support freertos heap console config)
