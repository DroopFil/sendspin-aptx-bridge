/*
 * ota_desc.c - the project descriptor (ota_image.h). The linker places
 * .rodata_custom_desc directly behind esp_app_desc_t, at image offset 288,
 * where the recovery image and tools/image_desc.py look for it. Built only
 * with CONFIG_BRIDGE_OTA: an image without the confirmation code must not
 * claim it, or the update paths would install it on probation and the
 * bootloader would roll it back at its next restart.
 */

#include "ota_image.h"

const __attribute__((section(".rodata_custom_desc"), used)) bridge_image_desc_t bridge_image_desc = {
    .magic = BRIDGE_DESC_MAGIC,
    .desc_version = BRIDGE_DESC_VERSION,
    .caps = BRIDGE_CAP_CONFIRMS,
    .reserved = { 0, 0 },
};
