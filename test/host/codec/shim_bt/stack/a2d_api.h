/*
 * Test shim: the few Bluedroid types the stack's a2d_m24.h needs, so that
 * the pinned stack's btc_a2dp_latm_raw.c compiles on the host
 * (codec.aac_latm_stack). Only types; no behaviour is transcribed.
 */

#ifndef SHIM_A2D_API_H
#define SHIM_A2D_API_H

#include <stdbool.h>
#include <stdint.h>

typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef bool BOOLEAN;
typedef uint8_t tA2D_STATUS;

#endif
