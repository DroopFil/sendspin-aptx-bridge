# OTA code shared by the application and the recovery image. core/ is pure
# logic without ESP-IDF (image checks, the order of the stock update calls
# around them, confirmation rules, the update port's requests), tested on the
# host by test/host/ota. ota_dev.c is the device part both images use
# (worker, SHA-256, result record); ota_app.c and the project descriptor
# belong to the bridge application and are built only with
# CONFIG_BRIDGE_OTA.
set(srcs
    "core/ota_health.c"
    "core/ota_image.c"
    "core/ota_stream.c"
    "core/ota_access.c"
    "core/ota_app_logic.c"
    "core/ota_trigger.c"
    "ota_dev.c")
set(ota_in_app OFF)
if(CONFIG_BRIDGE_OTA)
    set(ota_in_app ON)
endif()
if(ota_in_app)
    list(APPEND srcs "ota_app.c" "ota_desc.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "core" "include"
    PRIV_REQUIRES
        app_update
        bootloader_support
        config
        console
        esp_partition
        esp_system
        esp_timer
        freertos
        heap
        log
        lwip
        mbedtls
        nvs_flash)

if(ota_in_app)
    # Nothing refers to the descriptor; without this the linker drops it and
    # every release looks like an image without update support.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u bridge_image_desc")
endif()
