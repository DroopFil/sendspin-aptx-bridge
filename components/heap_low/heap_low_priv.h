/* Between the hooks (heap_low.c) and the diagnostic owner watch (heap_watch.c). */
#pragma once

#include <stddef.h>
#include <stdint.h>

void heap_watch_on_alloc(void *ptr, size_t size, uint32_t free_now);
void heap_watch_on_free(void *ptr);
