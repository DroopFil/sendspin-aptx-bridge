# The internal heap's low point at one moment (heap_low.c, always built) and
# the diagnostic owner watch (CONFIG_HEAP_WATCH, heap_watch.c).
set(srcs "heap_low.c")
if(CONFIG_HEAP_WATCH)
    list(APPEND srcs "heap_watch.c")
endif()
idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_hw_support esp_mspi spi_flash esp_timer freertos heap console config)
