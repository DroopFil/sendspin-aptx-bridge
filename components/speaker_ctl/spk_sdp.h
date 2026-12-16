/*
 * spk_sdp: prints every SDP service record of a connected device (service
 * classes including 128-bit UUIDs, names, protocol and profile lists with
 * RFCOMM channels and versions, Device ID values), so that a speaker model
 * and its control service can be identified. Read-only: an SDP search
 * changes nothing on the device. Call from a task that may block, one
 * search at a time (the service serialises them); blocks until the search
 * ends (at most about 15 s).
 */

#pragma once

#include <stdint.h>

#include "esp_err.h"

#include "spk_driver.h"

esp_err_t spk_sdp_list(const uint8_t bda[6]);

/*
 * Runs the same search without printing and adds to out (whose name the
 * caller fills) the Device ID values (vendor 0x0201, product 0x0202, vendor
 * source 0x0205) and up to SPK_ID_UUIDS 128-bit service classes. Needs no
 * serial-port profile. Same thread and time limits as spk_sdp_list().
 */
esp_err_t spk_sdp_identify(const uint8_t bda[6], spk_identity_t *out);
