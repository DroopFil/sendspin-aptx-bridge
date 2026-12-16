/*
 * spk_diag: the development diagnostics of the control channel. Lines that
 * print raw frames, service names or the transport's steps, and the frame
 * capture behind "spk raw", exist only in images with the development
 * console commands (CONFIG_BRIDGE_DEV_COMMANDS); a released image logs the
 * channel's open, close and failures only.
 */

#pragma once

#include <stdio.h>

#include "sdkconfig.h"

#if defined(CONFIG_BRIDGE_DEV_COMMANDS) && CONFIG_BRIDGE_DEV_COMMANDS
#define SPK_DIAG 1
#else
#define SPK_DIAG 0
#endif

/* A diagnostic line; compiled out of a released image. */
#define SPK_TRACE(...)                                                                                                \
    do {                                                                                                              \
        if (SPK_DIAG) {                                                                                               \
            printf(__VA_ARGS__);                                                                                      \
        }                                                                                                             \
    } while (0)
