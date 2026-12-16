/*
 * The lowest free internal heap at one moment (heap_low.h).
 *
 * ESP-IDF's own low figure, heap_caps_get_minimum_free_size(), adds up the
 * minimum of each internal heap region, and the regions reach their minima
 * at different moments: when a block is freed in one region and the next
 * one is taken from another (a buffer given back and taken again at a
 * stream start, a small allocation that finds no hole in the usual region
 * and goes to the reserve region), both regions keep the lower figure and
 * the sum drops by the size of that block although the free heap never
 * did. The figure then shows a low point that did not exist, by up to the
 * free room of the region that is not at its minimum.
 *
 * The allocation hook reads the free internal heap after every allocation
 * from internal RAM and keeps the lowest value; free heap only falls at an
 * allocation, so that is the low point of the sum at one moment. Blocks in
 * external RAM return at the first check. While the cache is disabled (a
 * flash write) the hook cannot run the flash code that sums the regions;
 * such allocations are counted and skipped.
 */

#include <stdint.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_private/cache_utils.h"
#include "sdkconfig.h"

#include "heap_low.h"
#include "heap_low_priv.h"

#define ICAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

static DRAM_ATTR uint32_t s_low = UINT32_MAX;
static DRAM_ATTR uint32_t s_skipped;

void esp_heap_trace_alloc_hook(void *ptr, size_t size, uint32_t caps)
{
    (void)caps;
    if (ptr == NULL || esp_ptr_external_ram(ptr)) {
        return;
    }
    if (!spi_flash_cache_enabled()) {
        s_skipped++;
        return;
    }
    const uint32_t f = (uint32_t)heap_caps_get_free_size(ICAPS);
    uint32_t cur = __atomic_load_n(&s_low, __ATOMIC_RELAXED);
    while (f < cur && !__atomic_compare_exchange_n(&s_low, &cur, f, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
#if CONFIG_HEAP_WATCH
    heap_watch_on_alloc(ptr, size, f);
#else
    (void)size;
#endif
}

void esp_heap_trace_free_hook(void *ptr)
{
#if CONFIG_HEAP_WATCH
    if (ptr == NULL || esp_ptr_external_ram(ptr)) {
        return;
    }
    if (!spi_flash_cache_enabled()) {
        s_skipped++;
        return;
    }
    heap_watch_on_free(ptr);
#else
    (void)ptr;
#endif
}

size_t heap_low_get(void)
{
    const uint32_t f = (uint32_t)heap_caps_get_free_size(ICAPS);
    const uint32_t low = __atomic_load_n(&s_low, __ATOMIC_RELAXED);
    return f < low ? f : low;
}

uint32_t heap_low_skipped(void)
{
    return s_skipped;
}
