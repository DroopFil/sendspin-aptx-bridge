/*
 * The lowest free internal heap (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) at
 * one moment since start-up, read at every allocation from internal RAM by
 * the heap's allocation hook (heap_low.c). Unlike
 * heap_caps_get_minimum_free_size(), which adds up the minima of the
 * heap's regions reached at different moments, it is a free figure that
 * occurred.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Lowest free internal heap at one moment since start-up, bytes. */
size_t heap_low_get(void);

/* Allocations and frees the hooks skipped because the cache was disabled. */
uint32_t heap_low_skipped(void);

#if CONFIG_HEAP_WATCH
/* Diagnostic owner watch (heap_watch.c, console command "heapw"). */
void heap_watch_start(void);
void heap_watch_register(void);
#endif

#ifdef __cplusplus
}
#endif
